// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/qif_import.h"

#include "core/balances.h"
#include "core/money.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace core {
namespace {

// Cents added with Money's overflow check, which throws rather than wraps.
// The QIF reader keeps each amount under $10 trillion, so only a sum of
// millions of them could reach the limit.
std::int64_t plus(std::int64_t a, std::int64_t b)
{
    return (Money::fromCents(a) + Money::fromCents(b)).cents();
}

std::int64_t minus(std::int64_t a, std::int64_t b)
{
    return (Money::fromCents(a) - Money::fromCents(b)).cents();
}

using std::int64_t;

int dayNumber(Date date) { return static_cast<int>(std::chrono::sys_days(date).time_since_epoch().count()); }

// Account and category names are unique regardless of case, as in the schema.
std::string fold(std::string_view text)
{
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::vector<std::string> splitOn(std::string_view text, char separator)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const auto end = text.find(separator, start);
        parts.emplace_back(text.substr(start, end - start));
        if (end == std::string_view::npos)
            return parts;
        start = end + 1;
    }
}

std::optional<std::string> accountKind(std::string_view type)
{
    if (type == "Bank")
        return "bank";
    if (type == "Cash")
        return "cash";
    if (type == "CCard")
        return "credit_card";
    if (type == "Oth A")
        return "asset";
    if (type == "Oth L")
        return "liability";
    if (type == "Invst" || type == "Port" || type == "401(k)/403(b)" || type == "Mutual")
        return "investment";
    return std::nullopt;
}

// One cash line of a transaction, before it is written.
struct Line {
    std::optional<int64_t> category;
    std::optional<int64_t> transferAccount;
    std::vector<int64_t> tags;
    std::string memo;
    int64_t cents = 0;
};

constexpr int kTransferDateTolerance = 10;

// A transfer line waiting for its partner in the other account.
struct Transfer {
    int64_t split = 0;
    int64_t txn = 0;
    int64_t account = 0;
    int64_t other = 0;
    int64_t cents = 0;
    int day = 0;
    std::string payee;
    bool paired = false;
    Transfer* choice = nullptr; // Set only after the transfer vector is complete.
    bool tie = false;
    bool combinedAmbiguous = false;
};

struct Action {
    bool needsSecurity = false;
    bool needsQuantity = false;
};

class Importer {
public:
    Importer(Database& db, const qif::File& file, ImportResult& result)
        : db_(db), file_(file), result_(result),
          insertSource_(db.prepare("INSERT INTO source_line (file_id, line, text) VALUES (?1, ?2, ?3)")),
          insertTxn_(db.prepare("INSERT INTO txn (account_id, date, num, payee, memo, cleared, void, source_id) "
                                "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)")),
          insertSplit_(db.prepare("INSERT INTO split (txn_id, seq, category_id, transfer_account_id, memo, amount) "
                                  "VALUES (?1, ?2, ?3, ?4, ?5, ?6)")),
          insertSplitTag_(db.prepare("INSERT OR IGNORE INTO split_tag (split_id, tag_id) VALUES (?1, ?2)")),
          insertInvest_(db.prepare("INSERT INTO invest (txn_id, action, security_id, quantity, price, commission, "
                                   "ratio_new, ratio_old) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)")),
          insertReview_(db.prepare("INSERT INTO review (kind, txn_id, detail) VALUES (?1, ?2, ?3)"))
    {
    }

    void run(const std::string& fileName, const std::string& sha256);

private:
    void review(const std::string& kind, std::optional<int64_t> txn, std::string_view detail);
    int64_t source(const qif::Source& source);
    int64_t category(const std::string& path, bool income, bool listed);
    int64_t tag(const std::string& name);
    Line line(const qif::Target& target, int64_t cents, std::string memo, int64_t account, int64_t txnHint);

    void accounts();
    void categoriesAndTags();
    void securitiesAndPrices();
    void transactions();
    void investmentLines(const qif::Transaction& txn, int64_t account, std::vector<Line>& lines, int64_t txnId);
    void pairTransfers();
    void splitCombinedTransfers(int tolerance);
    void pairNearby();
    void transferReviews();
    void duplicates();
    void negativeHoldings();
    void closeInactive();
    void balanceAdjustments();
    void memorized();

    Database& db_;
    const qif::File& file_;
    ImportResult& result_;
    int64_t fileId_ = 0;
    Statement insertSource_, insertTxn_, insertSplit_, insertSplitTag_, insertInvest_, insertReview_;

    std::map<std::string, int64_t> accounts_;   // Folded name to id.
    std::map<std::string, int64_t> categories_; // Folded path to id.
    std::map<int64_t, bool> categoryIncome_;
    std::map<std::string, int64_t> tags_;       // Folded name to id.
    std::map<std::string, int64_t> securities_; // Folded name to id.
    std::map<std::string, Action> actions_;
    std::vector<Transfer> transfers_;
    // For possible duplicates: account, date, amount, payee.
    std::map<std::tuple<int64_t, int, int64_t, std::string>, std::vector<int64_t>> seen_;
};

void Importer::review(const std::string& kind, std::optional<int64_t> txn, std::string_view detail)
{
    insertReview_.bind(1, kind).bind(2, txn).bind(3, detail).run();
    ++result_.review[kind];
}

int64_t Importer::source(const qif::Source& source)
{
    insertSource_.bind(1, fileId_).bind(2, source.line).bind(3, source.text).run();
    ++result_.sourceLines;
    return db_.lastInsertId();
}

// Finds or creates a category from its full path, "Parent:Child". A child
// always takes its parent's kind; a listed child whose kind differs goes on
// the review list.
int64_t Importer::category(const std::string& path, bool income, bool listed)
{
    const std::string key = fold(path);
    if (const auto found = categories_.find(key); found != categories_.end())
        return found->second;

    std::optional<int64_t> parent;
    std::string parentPath;
    const auto colon = path.rfind(':');
    if (colon != std::string::npos) {
        parentPath = path.substr(0, colon);
        parent = category(parentPath, income, false);
        if (listed && categoryIncome_[*parent] != income)
            review("category_kind", std::nullopt, path);
        income = categoryIncome_[*parent];
    }
    Statement insert = db_.prepare("INSERT INTO category (parent_id, name, kind) VALUES (?1, ?2, ?3)");
    insert.bind(1, parent).bind(2, path.substr(colon == std::string::npos ? 0 : colon + 1));
    insert.bind(3, income ? "income" : "expense").run();
    const int64_t id = db_.lastInsertId();
    categories_.emplace(key, id);
    categoryIncome_[id] = income;
    ++result_.categories;
    if (!listed)
        ++result_.unlistedCategories;
    return id;
}

int64_t Importer::tag(const std::string& name)
{
    const std::string key = fold(name);
    if (const auto found = tags_.find(key); found != tags_.end())
        return found->second;
    Statement insert = db_.prepare("INSERT INTO tag (name) VALUES (?1)");
    insert.bind(1, name).run();
    ++result_.tags;
    return tags_[key] = db_.lastInsertId();
}

Line Importer::line(const qif::Target& target, int64_t cents, std::string memo, int64_t account, int64_t txnHint)
{
    Line line;
    line.cents = cents;
    line.memo = std::move(memo);
    if (target.isTransfer()) {
        const auto found = accounts_.find(fold(target.transferAccount));
        if (found != accounts_.end())
            line.transferAccount = found->second;
        else
            review("unknown_account", txnHint, target.transferAccount + " is not in the file.");
    } else if (!target.category.empty()) {
        line.category = category(target.category, false, false);
    }
    for (const std::string& name : splitOn(target.tag, ':')) {
        if (!name.empty())
            line.tags.push_back(tag(name));
    }
    (void)account;
    return line;
}

void Importer::run(const std::string& fileName, const std::string& sha256)
{
    if (db_.queryInt("SELECT count(*) FROM account") != 0)
        throw std::runtime_error("This database already has accounts. Import into a new file.");
    Statement insert = db_.prepare("INSERT INTO import_file (name, sha256) VALUES (?1, ?2)");
    insert.bind(1, fileName).bind(2, sha256).run();
    fileId_ = db_.lastInsertId();

    Statement query = db_.prepare("SELECT name, needs_security, needs_quantity FROM invest_action");
    while (query.step())
        actions_[query.text(0)] = {query.integer(1) != 0, query.integer(2) != 0};

    accounts();
    categoriesAndTags();
    securitiesAndPrices();
    transactions();
    pairTransfers();
    duplicates();
    balanceAdjustments();
    negativeHoldings();
    closeInactive();
    memorized();
    for (const qif::Problem& problem : file_.problems)
        review("unreadable", std::nullopt, problem.kind + ": " + problem.detail);
}

void Importer::accounts()
{
    // Quicken's 401(k)/403(b) type is the only one that says an account is for
    // retirement; IRAs come through as ordinary investment accounts.
    Statement insert = db_.prepare("INSERT INTO account (name, kind, description, tax_treatment) VALUES (?1, ?2, ?3, ?4)");
    for (const qif::Account& account : file_.accounts) {
        source(account.source);
        auto kind = accountKind(account.type);
        if (!kind) {
            review("unknown_account_type", std::nullopt, account.name + ": " + account.type);
            kind = "bank";
        }
        insert.bind(1, account.name).bind(2, *kind).bind(3, account.description);
        insert.bind(4, account.type == "401(k)/403(b)" ? "tax_deferred" : "taxable").run();
        accounts_[fold(account.name)] = db_.lastInsertId();
        ++result_.accounts;
    }
}

void Importer::categoriesAndTags()
{
    Statement describe = db_.prepare("UPDATE category SET description = ?2, tax_line = ?3 WHERE id = ?1");
    for (const qif::Category& listed : file_.categories) {
        source(listed.source);
        const bool known = categories_.contains(fold(listed.name));
        const int64_t id = category(listed.name, listed.income, true);
        if (known) {
            // Created earlier as a parent; it is listed after all.
            --result_.unlistedCategories;
            if (categoryIncome_[id] != listed.income)
                review("category_kind", std::nullopt, listed.name);
        }
        describe.bind(1, id).bind(2, listed.description).bind(3, listed.taxLine).run();
    }
    Statement describeTag = db_.prepare("UPDATE tag SET description = ?2 WHERE id = ?1");
    for (const qif::Tag& listed : file_.tags) {
        source(listed.source);
        describeTag.bind(1, tag(listed.name)).bind(2, listed.description).run();
    }
}

void Importer::securitiesAndPrices()
{
    Statement insert = db_.prepare("INSERT INTO security (name, symbol, kind, goal) VALUES (?1, ?2, ?3, ?4)");
    // Every security with a symbol, even one whose symbol had to be dropped
    // because another security has it too: QIF writes their prices under the
    // shared symbol, and each gets them.
    std::map<std::string, std::vector<int64_t>> bySymbol;
    for (const qif::Security& security : file_.securities) {
        source(security.source);
        if (securities_.contains(fold(security.name))) {
            review("duplicate_security", std::nullopt, security.name);
            continue;
        }
        std::string symbol = security.symbol;
        if (!symbol.empty() && bySymbol.contains(fold(symbol))) {
            // The schema keeps symbols unique, so the second keeps none.
            review("duplicate_symbol", std::nullopt, security.name + ": " + symbol);
            symbol.clear();
        }
        insert.bind(1, security.name).bind(2, symbol).bind(3, security.type).bind(4, security.goal).run();
        const int64_t id = db_.lastInsertId();
        securities_[fold(security.name)] = id;
        if (!security.symbol.empty())
            bySymbol[fold(security.symbol)].push_back(id);
        ++result_.securities;
    }

    Statement insertPrice = db_.prepare(
        "INSERT INTO price (security_id, date, price, source) VALUES (?1, ?2, ?3, 'import') "
        "ON CONFLICT (security_id, date) DO UPDATE SET price = excluded.price");
    std::set<std::pair<int64_t, int>> seen;
    for (const qif::Price& price : file_.prices) {
        source(price.source);
        // A price names its security by symbol, or by name if it has none.
        std::vector<int64_t> targets;
        if (const auto found = bySymbol.find(fold(price.symbol)); found != bySymbol.end())
            targets = found->second;
        else if (const auto named = securities_.find(fold(price.symbol)); named != securities_.end())
            targets.push_back(named->second);
        if (targets.empty()) {
            review("unknown_price_symbol", std::nullopt, price.symbol + " " + isoDate(price.date));
            continue;
        }
        if (!price.price) {
            review("blank_price", std::nullopt, price.symbol + " " + isoDate(price.date));
            continue;
        }
        if (!price.exact)
            review("rounded_price", std::nullopt, price.source.text);
        for (const int64_t security : targets) {
            if (!seen.insert({security, dayNumber(price.date)}).second)
                ++result_.duplicatePrices;
            else
                ++result_.prices;
            insertPrice.bind(1, security).bind(2, isoDate(price.date)).bind(3, *price.price).run();
        }
    }
}

void Importer::transactions()
{
    for (const qif::Transaction& txn : file_.transactions) {
        const int64_t account = accounts_.at(fold(txn.account));
        const int64_t sourceId = source(txn.source);

        std::string payee = txn.payee;
        const bool isVoid = payee.starts_with("**VOID**");
        if (isVoid)
            payee.erase(0, 8);
        const int cleared = txn.cleared == '*' || txn.cleared == 'c' ? 1
                            : txn.cleared == 'X' || txn.cleared == 'R' ? 2
                                                                       : 0;
        const bool investment = txn.accountType == "Invst";
        insertTxn_.bind(1, account).bind(2, isoDate(txn.date)).bind(3, investment ? "" : txn.number).bind(4, payee);
        insertTxn_.bind(5, txn.memo).bind(6, cleared).bind(7, isVoid ? 1 : 0).bind(8, sourceId).run();
        const int64_t txnId = db_.lastInsertId();
        ++result_.transactions;

        std::vector<Line> lines;
        if (investment) {
            investmentLines(txn, account, lines, txnId);
        } else if (!txn.splits.empty()) {
            int64_t total = 0;
            for (const qif::Split& split : txn.splits) {
                if (!split.cents)
                    review("split_without_amount", txnId, "");
                lines.push_back(line(split.target, split.cents.value_or(0), split.memo, account, txnId));
                total = plus(total, lines.back().cents);
            }
            if (txn.cents && *txn.cents != total) {
                review("split_total", txnId, "");
                Line rest;
                rest.cents = minus(*txn.cents, total);
                rest.memo = "Difference between the split lines and the total in the QIF file";
                lines.push_back(rest);
            }
        } else {
            if (!txn.cents)
                review("no_amount", txnId, "");
            lines.push_back(line(txn.target, txn.cents.value_or(0), "", account, txnId));
        }

        int seq = 0;
        for (const Line& cash : lines) {
            insertSplit_.bind(1, txnId).bind(2, ++seq).bind(3, cash.category).bind(4, cash.transferAccount);
            insertSplit_.bind(5, cash.memo).bind(6, cash.cents).run();
            const int64_t splitId = db_.lastInsertId();
            ++result_.lines;
            for (const int64_t tagId : cash.tags)
                insertSplitTag_.bind(1, splitId).bind(2, tagId).run();
            if (cash.transferAccount == account)
                ++result_.selfTransfers;
            else if (cash.transferAccount)
                transfers_.push_back({splitId, txnId, account, *cash.transferAccount, cash.cents,
                                      dayNumber(txn.date), fold(payee), false});
        }
        if (!investment && !isVoid) {
            int64_t total = 0;
            for (const Line& cash : lines)
                total = plus(total, cash.cents);
            seen_[{account, dayNumber(txn.date), total, fold(payee)}].push_back(txnId);
        }
    }
}

// The cash side of an investment transaction as split lines, and its
// security side as an invest row (docs/DATABASE.md, "Investments").
void Importer::investmentLines(const qif::Transaction& txn, int64_t account, std::vector<Line>& lines, int64_t txnId)
{
    const std::string& action = txn.action;
    const int64_t total = txn.cents.value_or(0);
    // The amount moved to or from another account. Quicken writes it in $
    // and usually again in T; the sign comes from the action.
    const int64_t moved = std::llabs(txn.transferCents.value_or(total));
    if (txn.transferCents && txn.cents && std::llabs(*txn.cents) != moved)
        review("amount_mismatch", txnId, action);

    const auto add = [&](int64_t cents, const qif::Target& target, std::string memo = {}) {
        lines.push_back(line(target, cents, std::move(memo), account, txnId));
    };
    const qif::Target none;
    const auto is = [&](std::initializer_list<const char*> names) {
        return std::any_of(names.begin(), names.end(), [&](const char* name) { return action == name; });
    };

    if (action == "Buy") {
        add(-total, none);
    } else if (is({"Sell", "Exercise"})) {
        add(total, none);
    } else if (action == "BuyX") {
        add(-total, none);
        add(moved, txn.target);
    } else if (action == "SellX") {
        add(total, none);
        add(-moved, txn.target);
    } else if (is({"Div", "IntInc", "CGLong", "CGMid", "CGShort", "RtrnCap", "MiscInc"})) {
        add(total, txn.target);
    } else if (is({"DivX", "IntIncX", "CGLongX", "CGMidX", "CGShortX", "RtrnCapX", "MiscIncX"})) {
        add(total, none);
        add(-moved, txn.target);
    } else if (is({"MiscExp", "MargInt"})) {
        add(-total, txn.target);
    } else if (is({"MiscExpX", "MargIntX"})) {
        add(-total, none);
        add(moved, txn.target);
    } else if (is({"ReinvDiv", "ReinvInt", "ReinvLg", "ReinvMd", "ReinvSh"})) {
        add(total, none, "Income");
        add(-total, none, "Reinvested");
    } else if (is({"XIn", "ContribX"})) {
        add(moved, txn.target);
    } else if (is({"XOut", "WithdrwX"})) {
        add(-moved, txn.target);
    } else if (action == "Cash") {
        add(total, txn.target);
    } else if (!is({"ShrsIn", "ShrsOut", "StkSplit", "Grant", "Vest", "Expire"})) {
        review("unknown_action", txnId, action);
        return;
    }

    const auto actionInfo = actions_.find(action);
    if (actionInfo == actions_.end()) {
        review("unknown_action", txnId, action);
        return;
    }

    std::optional<int64_t> security;
    if (!txn.security.empty()) {
        const auto found = securities_.find(fold(txn.security));
        if (found != securities_.end())
            security = found->second;
        else
            review("unknown_security", txnId, txn.security);
    }
    if (actionInfo->second.needsSecurity && !security)
        review("missing_security", txnId, action);

    std::optional<int64_t> quantity, ratioNew, ratioOld;
    if (action == "StkSplit") {
        // QIF writes the ratio times ten: a 2-for-1 split is 20.
        if (txn.quantity && *txn.quantity > 0) {
            const int64_t divisor = std::gcd(*txn.quantity, int64_t{10'000'000});
            ratioNew = *txn.quantity / divisor;
            ratioOld = 10'000'000 / divisor;
        } else {
            review("missing_ratio", txnId, action);
        }
    } else if (txn.quantity) {
        quantity = txn.quantity;
        if (*txn.quantity < 0)
            review("negative_quantity", txnId, action);
    }
    if (actionInfo->second.needsQuantity && !quantity)
        review("missing_quantity", txnId, action);

    std::optional<int64_t> price;
    if (txn.price && *txn.price >= 0)
        price = txn.price;
    insertInvest_.bind(1, txnId).bind(2, action).bind(3, security).bind(4, quantity).bind(5, price);
    insertInvest_.bind(6, txn.commissionCents.value_or(0)).bind(7, ratioNew).bind(8, ratioOld).run();
}

// QIF writes each transfer twice, once in each account. Two lines are
// exact partners when they are in opposite directions between the same
// accounts on the same date, for opposite amounts. When several fit, one
// with the same payee is preferred, then the earliest in the file; such
// candidates differ only in text, never in amounts or dates.
void Importer::pairTransfers()
{
    std::map<std::tuple<int64_t, int64_t, int, int64_t>, std::vector<std::size_t>> waiting;
    for (std::size_t i = 0; i < transfers_.size(); ++i) {
        const Transfer& t = transfers_[i];
        waiting[{t.account, t.other, t.day, t.cents}].push_back(i);
    }
    Statement link = db_.prepare("UPDATE split SET partner_id = ?2 WHERE id = ?1");
    for (Transfer& t : transfers_) {
        if (t.paired)
            continue;
        const auto found = waiting.find({t.other, t.account, t.day, -t.cents});
        if (found == waiting.end())
            continue;
        Transfer* best = nullptr;
        for (const std::size_t index : found->second) {
            Transfer& candidate = transfers_[index];
            if (candidate.paired || candidate.txn == t.txn)
                continue;
            if (!best)
                best = &candidate;
            if (candidate.payee == t.payee) {
                best = &candidate;
                break;
            }
        }
        if (!best)
            continue;
        t.paired = best->paired = true;
        link.bind(1, t.split).bind(2, best->split).run();
        link.bind(1, best->split).bind(2, t.split).run();
        ++result_.transferPairs;
    }

    splitCombinedTransfers(0);
    pairNearby();
    splitCombinedTransfers(kTransferDateTolerance);
    transferReviews();
}

using Lines = std::vector<Transfer*>;

// A path ends at a pair of positions in the two sorted lists. Maximize
// the number of pairs first, then minimize the sum of their date gaps.
// Keep only improvements to the best path for each prefix of the right
// list. This avoids a dense matrix for recurring transfers.
void orderedPairs(const Lines& left, const Lines& right)
{
    struct Path {
        Transfer* a;
        Transfer* b;
        std::size_t previous;
        int count;
        int64_t cost;
        bool better(const Path& other) const
        {
            return count != other.count ? count > other.count : cost < other.cost;
        }
    };
    std::vector<Path> paths{{nullptr, nullptr, 0, 0, 0}};
    std::map<std::size_t, std::size_t> best{{0, 0}}; // right prefix length -> path index
    for (Transfer* a : left) {
        // Descending positions prevent using this same left line twice.
        auto end = std::upper_bound(right.begin(), right.end(), a->day + kTransferDateTolerance,
                                    [](int day, const Transfer* b) { return day < b->day; });
        while (end != right.begin()) {
            Transfer* b = *--end;
            if (b->day < a->day - kTransferDateTolerance)
                break;
            const auto pos = static_cast<std::size_t>(end - right.begin()) + 1;
            auto at = best.lower_bound(pos);
            const auto prior = std::prev(at)->second;
            const Path next{a, b, prior, paths[prior].count + 1, paths[prior].cost + std::abs(a->day - b->day)};
            if (at != best.end() && at->first == pos && !next.better(paths[at->second]))
                continue;
            while (at != best.end() && !paths[at->second].better(next))
                at = best.erase(at);
            best.emplace_hint(at, pos, paths.size());
            paths.push_back(next);
        }
    }
    for (auto i = best.rbegin()->second; i; i = paths[i].previous) {
        const auto& path = paths[i];
        path.a->choice = path.b;
        path.b->choice = path.a;
    }
}

// An equal alternative is ambiguous even when file order broke the tie.
// A closer alternative matters if it remains available. Rejecting one
// pair can free an alternative to another, so check until stable.
bool rejectAmbiguous(const Lines& from, const Lines& to)
{
    bool changed = false;
    for (Transfer* a : from) {
        if (!a->choice)
            continue;
        const int gap = std::abs(a->day - a->choice->day);
        auto it = std::lower_bound(to.begin(), to.end(), a->day - gap,
                                   [](const Transfer* b, int day) { return b->day < day; });
        for (; it != to.end() && (*it)->day <= a->day + gap; ++it) {
            Transfer* b = *it;
            if (b == a->choice)
                continue;
            if (std::abs(a->day - b->day) == gap)
                a->tie = b->tie = a->choice->tie = true;
            else if (b->choice)
                continue;
            a->choice->choice = nullptr;
            a->choice = nullptr;
            changed = true;
            break;
        }
    }
    return changed;
}

void Importer::pairNearby()
{
    // Normalize the sign to the lower account ID, including zero amounts.
    std::map<std::tuple<int64_t, int64_t, int64_t>, std::pair<Lines, Lines>> groups;
    for (auto& t : transfers_) {
        if (t.paired)
            continue;
        if (t.account < t.other)
            groups[{t.account, t.other, t.cents}].first.push_back(&t);
        else
            groups[{t.other, t.account, -t.cents}].second.push_back(&t);
    }
    auto link = db_.prepare("UPDATE split SET partner_id = ?2 WHERE id = ?1");
    const auto byDay = [](const Transfer* a, const Transfer* b) { return a->day < b->day; };
    for (auto& [key, sides] : groups) {
        auto& [left, right] = sides;
        if (left.empty() || right.empty())
            continue;
        std::stable_sort(left.begin(), left.end(), byDay);
        std::stable_sort(right.begin(), right.end(), byDay);
        orderedPairs(left, right);
        while (rejectAmbiguous(left, right) || rejectAmbiguous(right, left)) {
            // Each change removes at least one choice.
        }
        for (Transfer* a : left) {
            if (Transfer* b = a->choice) {
                link.bind(1, a->split).bind(2, b->split).run();
                link.bind(1, b->split).bind(2, a->split).run();
                a->paired = b->paired = true;
                ++result_.transferPairs;
            }
        }
    }
}

void Importer::transferReviews()
{
    // Count actual split pairs, including every piece of a combined line.
    auto pairs = db_.prepare(R"(
        SELECT t.id, a.name, t.date, b.name, u.date, abs(julianday(t.date)-julianday(u.date)), s.seq, p.seq
        FROM split s JOIN split p ON p.id=s.partner_id
        JOIN txn t ON t.id=s.txn_id JOIN txn u ON u.id=p.txn_id
        JOIN account a ON a.id=t.account_id JOIN account b ON b.id=u.account_id
        WHERE s.id<p.id AND t.date<>u.date ORDER BY s.id)");
    while (pairs.step()) {
        const auto gap = pairs.integer(5);
        review("transfer_date_differs", pairs.integer(0),
               pairs.text(1) + " " + pairs.text(2) + " line " + pairs.text(6) + " and " +
               pairs.text(3) + " " + pairs.text(4) + " line " + pairs.text(7) + " are " +
               std::to_string(gap) + (gap == 1 ? " day apart." : " days apart."));
    }

    // Include already paired lines in the explanation, but never reuse
    // them as partners. Compare the amounts as they appeared in the file.
    std::map<std::pair<int64_t, int64_t>, std::vector<const Transfer*>> directions;
    for (const auto& t : transfers_)
        directions[{t.account, t.other}].push_back(&t);
    auto list = db_.prepare(
        "INSERT INTO review (kind,txn_id,split_id,state,detail) "
        "SELECT 'unpaired_transfer',txn_id,id,transfer_account_id || ' ' || amount, "
        "'Line ' || seq || ' to ' || (SELECT name FROM account WHERE id=transfer_account_id) || ': ' || ?2 "
        "FROM split WHERE id=?1");
    for (const auto& t : transfers_) {
        if (t.paired)
            continue;
        const Transfer* nearest = nullptr;
        const Transfer* opposite = nullptr;
        const auto gap = [&](const Transfer* line) { return std::abs(t.day - line->day); };
        for (const Transfer* other : directions[{t.other, t.account}]) {
            if (!nearest || gap(other) < gap(nearest))
                nearest = other;
            if (other->cents == -t.cents && (!opposite || gap(other) < gap(opposite)))
                opposite = other;
        }
        const auto date = [](const Transfer* line) {
            return isoDate(Date{std::chrono::sys_days{std::chrono::days{line->day}}});
        };
        std::string reason;
        if (t.tie)
            reason = "Two or more candidates are equally close. ";
        else if (t.combinedAmbiguous)
            reason = "More than one combined transfer fits. ";
        else if (opposite && gap(opposite) <= kTransferDateTolerance)
            reason = opposite->paired ? "The opposite amount is already paired. " : "Another line is closer. ";
        if (opposite && gap(opposite) > kTransferDateTolerance)
            reason += "The nearest opposite amount is on " + date(opposite) + ", " + std::to_string(gap(opposite)) + " days away.";
        else if (nearest)
            reason += "The nearest transfer back is on " + date(nearest) + " for " + Money::fromCents(nearest->cents).toString() + ".";
        else
            reason += "There is no transfer back from that account.";
        list.bind(1, t.split).bind(2, reason).run();
        ++result_.review["unpaired_transfer"];
    }
}

// When one transaction sends several lines to the same account, as a
// paycheck with an employee contribution and an employer match both going to
// a 401(k), Quicken writes the other side as one combined line. Partners are
// line to line here, so that line is split to match, keeping its total, and
// each piece is paired. Try exact dates before considering nearby ones.
void Importer::splitCombinedTransfers(int tolerance)
{
    struct Group {
        std::vector<std::size_t> lines;
        int64_t total = 0;
        std::vector<std::size_t> candidates;
    };
    std::map<std::pair<int64_t, int64_t>, Group> groups; // (txn, other account)
    for (std::size_t i = 0; i < transfers_.size(); ++i) {
        const Transfer& t = transfers_[i];
        if (t.paired)
            continue;
        Group& group = groups[{t.txn, t.other}];
        group.lines.push_back(i);
        group.total = plus(group.total, t.cents);
    }
    // Single unpaired lines, by where they go, when, and how much.
    std::map<std::tuple<int64_t, int64_t, int, int64_t>, std::vector<std::size_t>> singles;
    for (const auto& [key, group] : groups) {
        if (group.lines.size() == 1) {
            const Transfer& t = transfers_[group.lines.front()];
            singles[{t.account, t.other, t.day, t.cents}].push_back(group.lines.front());
        }
    }

    Statement link = db_.prepare("UPDATE split SET partner_id = ?2 WHERE id = ?1");
    Statement setAmount = db_.prepare("UPDATE split SET amount = ?2 WHERE id = ?1");
    Statement copy = db_.prepare(
        "INSERT INTO split (txn_id, seq, transfer_account_id, memo, amount) "
        "SELECT txn_id, (SELECT max(seq) + 1 FROM split WHERE txn_id = ?1), transfer_account_id, memo, ?3 "
        "FROM split WHERE id = ?2");
    Statement copyTags = db_.prepare("INSERT INTO split_tag (split_id, tag_id) SELECT ?1, tag_id FROM split_tag WHERE split_id = ?2");
    // In the tolerant pass a single receipt cannot be claimed by two
    // paychecks. Count claims before splitting anything.
    std::map<std::size_t, int> claims;
    for (auto& [key, group] : groups) {
        if (group.lines.size() < 2)
            continue;
        const Transfer& first = transfers_[group.lines.front()];
        const auto amount = minus(0, group.total);
        for (int day = first.day - tolerance; day <= first.day + tolerance; ++day) {
            const auto found = singles.find({first.other, first.account, day, amount});
            if (found == singles.end())
                continue;
            for (auto index : found->second) {
                group.candidates.push_back(index);
                ++claims[index];
            }
        }
    }
    for (const auto& [key, group] : groups) {
        if (group.candidates.empty())
            continue;
        const auto index = group.candidates.front();
        if (group.candidates.size() != 1 || (tolerance && claims[index] != 1)) {
            if (tolerance) {
                for (auto line : group.lines)
                    transfers_[line].combinedAmbiguous = true;
                for (auto line : group.candidates)
                    transfers_[line].combinedAmbiguous = true;
            }
            continue;
        }
        Transfer& combined = transfers_[index];
        if (combined.paired)
            continue;
        for (std::size_t i = 0; i < group.lines.size(); ++i) {
            Transfer& piece = transfers_[group.lines[i]];
            int64_t partner = combined.split;
            if (i == 0) {
                setAmount.bind(1, combined.split).bind(2, -piece.cents).run();
            } else {
                copy.bind(1, combined.txn).bind(2, combined.split).bind(3, -piece.cents).run();
                partner = db_.lastInsertId();
                copyTags.bind(1, partner).bind(2, combined.split).run();
                ++result_.lines;
            }
            link.bind(1, piece.split).bind(2, partner).run();
            link.bind(1, partner).bind(2, piece.split).run();
            piece.paired = true;
            ++result_.transferPairs;
        }
        combined.paired = true;
        ++result_.combinedTransfers;
    }
}

// Transactions in one account with the same date, payee and amount are
// common and usually genuine: several airline tickets, or two purchases at
// one shop on one day. They are listed only when nothing tells them apart:
// the same check number, memo and lines, no transfer partner of their own,
// and not every copy reconciled. A reconciled copy was ticked off against a
// statement, so the bank recorded it too.
void Importer::duplicates()
{
    Statement fields = db_.prepare("SELECT num, memo, cleared FROM txn WHERE id = ?1");
    Statement lines = db_.prepare(
        "SELECT ifnull(category_id, 0), ifnull(transfer_account_id, 0), memo, amount, partner_id IS NOT NULL, "
        "       (SELECT ifnull(group_concat(tag_id, ','), '') FROM (SELECT tag_id FROM split_tag "
        "                                          WHERE split_id = s.id ORDER BY tag_id)) "
        "FROM split s WHERE txn_id = ?1 ORDER BY seq");
    // Text with its length in front, so no memo can imitate a field boundary.
    const auto text = [](const std::string& value) { return std::to_string(value.size()) + ':' + value; };
    for (const auto& [key, txns] : seen_) {
        if (txns.size() < 2)
            continue;
        // Members that look the same, by everything that could tell them apart.
        std::map<std::string, std::vector<std::pair<int64_t, bool>>> alike; // Signature to (txn, reconciled).
        for (const int64_t txn : txns) {
            fields.bind(1, txn);
            fields.step();
            std::string signature = text(fields.text(0)) + text(fields.text(1));
            const bool reconciled = fields.integer(2) == 2;
            fields.reset();
            bool ownPartner = false;
            lines.bind(1, txn);
            while (lines.step()) {
                signature += '|' + std::to_string(lines.integer(0)) + ',' + std::to_string(lines.integer(1)) + ','
                             + text(lines.text(2)) + std::to_string(lines.integer(3)) + ',' + text(lines.text(5));
                ownPartner = ownPartner || lines.integer(4) != 0;
            }
            lines.reset();
            if (ownPartner)
                signature += '#' + std::to_string(txn); // Its partner makes it distinct.
            alike[signature].emplace_back(txn, reconciled);
        }
        for (const auto& [signature, members] : alike) {
            if (members.size() < 2)
                continue;
            const bool allReconciled =
                std::all_of(members.begin(), members.end(), [](const auto& member) { return member.second; });
            if (allReconciled)
                continue;
            for (std::size_t i = 1; i < members.size(); ++i)
                review("possible_duplicate", members[i].first, "");
        }
    }
}

// Amounts that force a balance rather than record money moving: Quicken's
// "Balance Adjustment" when a reconciliation doesn't balance, "Update Cash
// Balance" in an investment account, or any transfer of an account to
// itself other than its opening balance. In an asset account that is how a
// value estimate, such as a home's, is updated; anywhere else it means money
// with no source, so each one is listed.
void Importer::balanceAdjustments()
{
    // Each account's first transaction is found once, and the + keeps SQLite
    // from reading every transfer into the account to test one transaction's
    // lines; either mistake made this the slowest step of the import.
    Statement query = db_.prepare(
        "WITH first AS (SELECT min(id) AS id FROM txn GROUP BY account_id) "
        "SELECT t.id, a.kind = 'asset', "
        "lower(t.payee) LIKE '%balance adjustment%' OR lower(t.memo) LIKE '%balance adjustment%' "
        "FROM txn t JOIN account a ON a.id = t.account_id "
        "WHERE lower(t.payee) LIKE '%balance adjustment%' OR lower(t.memo) LIKE '%balance adjustment%' "
        "OR (EXISTS (SELECT 1 FROM split s WHERE s.txn_id = t.id AND +s.transfer_account_id = t.account_id) "
        "    AND lower(t.payee) NOT LIKE '%opening balance%' "
        "    AND t.id NOT IN (SELECT id FROM first)) "
        "ORDER BY t.id");
    std::vector<std::tuple<int64_t, bool, bool>> found;
    while (query.step())
        found.emplace_back(query.integer(0), query.integer(1) != 0, query.integer(2) != 0);
    for (const auto& [txn, asset, labeled] : found) {
        review(asset ? "asset_value_update" : "balance_adjustment", txn,
               labeled ? "Labeled as a balance adjustment" : "A transfer of the account to itself");
    }
}

// A holding that ends below zero, such as shares removed from a cash-sweep
// fund that only ever paid dividends. Quicken values it at nothing.
void Importer::negativeHoldings()
{
    const Date last = std::chrono::year{9999} / 12 / 31;
    Statement query = db_.prepare("SELECT id, name FROM account WHERE kind = 'investment'");
    Statement name = db_.prepare("SELECT name FROM security WHERE id = ?1");
    while (query.step()) {
        for (const auto& [security, shares] : holdings(db_, query.integer(0), last)) {
            if (shares >= 0)
                continue;
            name.bind(1, security);
            name.step();
            review("negative_holding", std::nullopt, query.text(1) + ": " + name.text(0));
            name.reset();
        }
    }
}

// QIF doesn't say which accounts are closed. An account is marked closed
// when it has nothing in it and has been quiet for a year before the file's
// newest transaction, measured from the file so a re-import gives the same
// result.
void Importer::closeInactive()
{
    Statement newest = db_.prepare("SELECT max(date) FROM txn");
    if (!newest.step() || newest.isNull(0))
        return;
    const std::string last = newest.text(0); // YYYY-MM-DD, checked by the schema.
    const Date asOf{std::chrono::year{std::stoi(last.substr(0, 4))},
                    std::chrono::month{static_cast<unsigned>(std::stoi(last.substr(5, 2)))},
                    std::chrono::day{static_cast<unsigned>(std::stoi(last.substr(8, 2)))}};
    const auto balances = accountBalances(db_, asOf);
    Statement active = db_.prepare(
        "SELECT EXISTS (SELECT 1 FROM txn WHERE account_id = ?1 AND date > date(?2, '-1 year'))");
    Statement close = db_.prepare("UPDATE account SET closed = 1 WHERE id = ?1");
    for (const auto& [account, balance] : balances) {
        if (balance != 0 || !holdings(db_, account, asOf).empty())
            continue;
        active.bind(1, account).bind(2, last);
        active.step();
        const bool recent = active.integer(0) != 0;
        active.reset();
        if (!recent) {
            close.bind(1, account).run();
            ++result_.closedAccounts;
        }
    }
}

// Memorized payees keep what autofill needs: the payee's memo and lines,
// linked by id to categories, accounts and tags. Amounts aren't kept, since
// they change from one time to the next. A link to something that no
// longer exists is left empty and listed, rather than recreating it.
void Importer::memorized()
{
    Statement insertPayee = db_.prepare("INSERT INTO memorized_payee (payee, memo) VALUES (?1, ?2)");
    Statement insertLine = db_.prepare(
        "INSERT INTO memorized_line (memorized_id, seq, category_id, transfer_account_id, memo) VALUES (?1, ?2, ?3, ?4, ?5)");
    Statement insertTag = db_.prepare("INSERT OR IGNORE INTO memorized_line_tag (line_id, tag_id) VALUES (?1, ?2)");
    std::set<std::string> seen;
    for (const qif::Memorized& memorized : file_.memorized) {
        source(memorized.transaction.source);
        const qif::Transaction& txn = memorized.transaction;
        if (txn.payee.empty() || !seen.insert(fold(txn.payee)).second) {
            review("memorized_payee_skipped", std::nullopt, txn.payee.empty() ? "(no payee)" : txn.payee);
            continue;
        }
        insertPayee.bind(1, txn.payee).bind(2, txn.memo).run();
        const int64_t payeeId = db_.lastInsertId();
        ++result_.memorized;

        std::vector<std::pair<const qif::Target*, const std::string*>> lines;
        static const std::string none;
        if (txn.splits.empty())
            lines.emplace_back(&txn.target, &none);
        for (const qif::Split& split : txn.splits)
            lines.emplace_back(&split.target, &split.memo);
        const auto missing = [&](const char* what, const std::string& name) {
            review("memorized_link_missing", std::nullopt, txn.payee + ": " + what + " " + name);
        };
        int seq = 0;
        for (const auto& [target, memo] : lines) {
            if (target->empty() && memo->empty())
                continue;
            std::optional<int64_t> category, transfer;
            if (target->isTransfer()) {
                if (const auto found = accounts_.find(fold(target->transferAccount)); found != accounts_.end())
                    transfer = found->second;
                else
                    missing("account", target->transferAccount);
            } else if (!target->category.empty()) {
                if (const auto found = categories_.find(fold(target->category)); found != categories_.end())
                    category = found->second;
                else
                    missing("category", target->category);
            }
            insertLine.bind(1, payeeId).bind(2, ++seq).bind(3, category).bind(4, transfer).bind(5, *memo).run();
            const int64_t lineId = db_.lastInsertId();
            for (const std::string& name : splitOn(target->tag, ':')) {
                if (name.empty())
                    continue;
                if (const auto found = tags_.find(fold(name)); found != tags_.end())
                    insertTag.bind(1, lineId).bind(2, found->second).run();
                else
                    missing("tag", name);
            }
        }
    }
}

} // namespace

ImportResult importQif(Ledger& ledger, const qif::File& file, const std::string& fileName, const std::string& sha256)
{
    ImportResult result;
    // A cache that holds the whole new file, so this one large write never
    // spills to disk half way. The connection's own size comes back after,
    // whether the import succeeds or throws.
    Database& db = ledger.database();
    const std::int64_t before = db.queryInt("PRAGMA cache_size");
    db.exec("PRAGMA cache_size = -1048576");
    struct Restore {
        Database& db;
        std::int64_t size;
        ~Restore()
        {
            try {
                db.exec("PRAGMA cache_size = " + std::to_string(size));
            } catch (...) { // A destructor must not throw; the size only affects speed.
            }
        }
    } restore{db, before};
    ledger.write(
        [&](Database& file_) {
            result = {};
            Importer(file_, file, result).run(fileName, sha256);
        },
        Ledger::Mode::Bulk);
    return result;
}

} // namespace core

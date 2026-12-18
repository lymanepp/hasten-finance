// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/validate.h"
#include "core/reconcile.h"

#include "core/balances.h"
#include "core/money.h"
#include "core/qif_import.h"
#include "core/sha256.h"

#include <algorithm>
#include <map>
#include <numeric>
#include <regex>
#include <set>
#include <stdexcept>

namespace core::validate {
namespace {

using std::int64_t;

std::string fold(std::string_view text)
{
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string count(const char* what, std::int64_t value)
{
    return std::string(what) + " " + std::to_string(value);
}

std::string money(int64_t cents) { return Money::fromCents(cents).toString(); }

} // namespace

namespace {

Date reportDate(const std::string& title, const char* report)
{
    const std::regex asOf(R"(As of (\d{1,2})/(\d{1,2})/(\d{4}))");
    std::smatch match;
    if (!std::regex_search(title, match, asOf))
        throw std::runtime_error(std::string("Not a ") + report + " report: no \"As of\" date in the first row");
    const Date date = std::chrono::year{std::stoi(match[3])} / std::chrono::month{static_cast<unsigned>(std::stoi(match[1]))}
           / std::chrono::day{static_cast<unsigned>(std::stoi(match[2]))};
    if (!date.ok())
        throw std::runtime_error(std::string(report) + " report has an invalid date");
    return date;
}

std::string_view stripMark(std::string_view text)
{
    while (!text.empty() && (text.back() == '*' || text.back() == ' '))
        text.remove_suffix(1);
    return text;
}

// To 4 decimals, as the report shows shares and prices.
int64_t toFourPlaces(int64_t millionths)
{
    return millionths >= 0 ? (millionths + 50) / 100 : -((-millionths + 50) / 100);
}

// Holdings as the report shows them: to 4 decimals, so a remainder such as
// 0.000005 of a share after an uneven split is none, and without holdings
// below zero, which are worth nothing (each is on the review list).
std::map<int64_t, int64_t> shown(std::map<int64_t, int64_t> held)
{
    std::erase_if(held, [](const auto& entry) { return toFourPlaces(entry.second) <= 0; });
    return held;
}

// The one account outside investments whose balance is `cents`, if exactly one.
std::optional<std::string> linkedCash(Database& db, int64_t cents, Date asOf)
{
    Statement query = db.prepare("SELECT id, name FROM account WHERE kind <> 'investment'");
    std::optional<std::string> found;
    int count = 0;
    while (query.step()) {
        if (cashBalance(db, query.integer(0), asOf) == cents) {
            found = query.text(1);
            ++count;
        }
    }
    return count == 1 && cents != 0 ? found : std::nullopt;
}

} // namespace

std::vector<std::vector<std::string>> readCsv(std::string_view text)
{
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);
    std::vector<std::vector<std::string>> rows(1, std::vector<std::string>(1));
    bool quoted = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') {
                rows.back().back() += '"';
                ++i;
            } else if (c == '"') {
                quoted = false;
            } else {
                rows.back().back() += c;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            rows.back().emplace_back();
        } else if (c == '\n') {
            rows.emplace_back(1);
        } else if (c != '\r') {
            rows.back().back() += c;
        }
    }
    if (rows.back().size() == 1 && rows.back().front().empty())
        rows.pop_back();
    return rows;
}

BalanceReport readBalanceReport(std::string_view csv)
{
    const auto rows = readCsv(csv);
    if (rows.empty())
        throw std::runtime_error("The Account Balances report is empty");
    BalanceReport report;
    report.asOf = reportDate(rows[0][0], "Account Balances");
    for (std::size_t i = 1; i < rows.size(); ++i) {
        const auto& row = rows[i];
        if (row.size() < 2 || row[1].empty()) {
            // An amount with no account name would be left out of the check.
            for (std::size_t c = 2; c < row.size(); ++c)
                if (!row[c].empty())
                    throw std::runtime_error("Account Balances report: an amount with no account name on row "
                                             + std::to_string(i + 1));
            continue;
        }
        if (row[1].starts_with("TOTAL") || row[1].starts_with("OVERALL TOTAL"))
            continue;
        const auto value = row.size() < 3 ? std::string_view{} : std::string_view(row[2]);
        if (value.empty() && (row[1].ends_with(" Accounts") || row[1] == "Assets" || row[1] == "Liabilities"))
            continue;
        const auto amount = Money::parse(value);
        if (!amount) {
            // The column heading starts with the report's date, then "Balance"
            // on a second line. Anything else unreadable would leave an account
            // out of the check, so it stops the check.
            if (row[1] == "Account" && value.ends_with("\nBalance")
                && qif::parseDate(value.substr(0, value.find_first_of("\r\n"))))
                continue;
            throw std::runtime_error("Account Balances report: unreadable amount on row " + std::to_string(i + 1));
        }
        report.accounts.emplace_back(row[1], amount->cents());
    }
    if (report.accounts.empty())
        throw std::runtime_error("No accounts found in the Account Balances report");
    return report;
}

PortfolioReport readPortfolioReport(std::string_view text)
{
    const std::string utf8 = text.starts_with("\xEF\xBB\xBF") ? std::string(text.substr(3)) : qif::fromWindows1252(text);
    std::vector<std::vector<std::string>> rows;
    std::size_t start = 0;
    while (start < utf8.size()) {
        std::size_t end = utf8.find('\n', start);
        if (end == std::string::npos)
            end = utf8.size();
        std::string line = utf8.substr(start, end - start);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::vector<std::string> cells(1);
        for (const char c : line) {
            if (c == '\t')
                cells.emplace_back();
            else
                cells.back() += c;
        }
        rows.push_back(std::move(cells));
        start = end + 1;
    }
    if (rows.empty())
        throw std::runtime_error("The Portfolio Value report is empty");

    PortfolioReport report;
    report.asOf = reportDate(rows[0][0], "Portfolio Value");
    const auto cell = [](const std::vector<std::string>& row, std::size_t i) {
        return i < row.size() ? std::string(stripMark(row[i])) : std::string();
    };
    for (std::size_t i = 1; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const std::string name = cell(row, 1);
        if (name.empty() || name.starts_with("TOTAL") || name.starts_with("*") || name == "Security")
            continue;
        const std::string shares = cell(row, 3), balance = cell(row, 8);
        if (name == "-Cash-") {
            if (report.accounts.empty())
                throw std::runtime_error("Portfolio Value report: cash before any account");
            const auto cash = Money::parse(balance);
            if (!cash)
                throw std::runtime_error("Portfolio Value report: unreadable cash on row " + std::to_string(i + 1));
            report.accounts.back().cashCents = cash->cents();
        } else if (!shares.empty()) {
            if (report.accounts.empty())
                throw std::runtime_error("Portfolio Value report: a holding before any account");
            const auto quantity = qif::parseMillionths(shares);
            const auto price = qif::parseMillionths(cell(row, 4));
            if (!quantity || !price)
                throw std::runtime_error("Portfolio Value report: unreadable shares or price on row " + std::to_string(i + 1));
            report.accounts.back().holdings.push_back({name, *quantity, *price});
        } else if (balance.empty()) {
            report.accounts.push_back({name, std::nullopt, {}});
        } else {
            // A value with no shares would be left out of the check.
            throw std::runtime_error("Portfolio Value report: a value with no shares on row " + std::to_string(i + 1));
        }
    }
    if (report.accounts.empty())
        throw std::runtime_error("No accounts found in the Portfolio Value report");
    return report;
}

Check holdingsMatch(Database& db, const PortfolioReport& report)
{
    Check check{"Shares and cash match Quicken's Portfolio Value report as of " + isoDate(report.asOf), true, {}, {}};
    std::map<std::string, std::pair<int64_t, std::string>> accounts;
    {
        Statement q = db.prepare("SELECT id, name FROM account WHERE kind = 'investment'");
        while (q.step())
            accounts[fold(q.text(1))] = {q.integer(0), q.text(1)};
    }
    std::map<int64_t, std::string> securityName;
    {
        Statement q = db.prepare("SELECT id, name FROM security");
        while (q.step())
            securityName[q.integer(0)] = q.text(1);
    }

    int sharesMatch = 0, sharesDiffer = 0, cashMatch = 0, cashLinked = 0, cashDiffer = 0, pricesMatch = 0,
        pricesDiffer = 0;
    std::set<int64_t> reported;
    for (const auto& account : report.accounts) {
        const auto found = accounts.find(fold(account.name));
        if (found == accounts.end()) {
            check.passed = false;
            check.details.push_back("In the report but not an investment account here: " + account.name);
            continue;
        }
        const int64_t id = found->second.first;
        reported.insert(id);
        auto held = shown(holdings(db, id, report.asOf));
        for (const auto& holding : account.holdings) {
            int64_t security = 0;
            for (const auto& [sid, name] : securityName) {
                if (fold(name) == fold(holding.security))
                    security = sid;
            }
            const auto mine = held.find(security);
            const int64_t shares = mine == held.end() ? 0 : mine->second;
            if (mine != held.end())
                held.erase(mine);
            if (toFourPlaces(shares) == toFourPlaces(holding.shares)) {
                ++sharesMatch;
            } else {
                ++sharesDiffer;
                check.passed = false;
                check.details.push_back(account.name + ", " + holding.security + ": Quicken "
                                        + std::to_string(holding.shares) + " millionths of a share, here "
                                        + std::to_string(shares));
            }
            const auto price = security ? priceOn(db, security, report.asOf) : std::nullopt;
            if (price && toFourPlaces(*price) == toFourPlaces(holding.price)) {
                ++pricesMatch;
            } else {
                ++pricesDiffer;
                check.details.push_back(account.name + ", " + holding.security + ": price in Quicken "
                                        + std::to_string(holding.price) + " millionths, here "
                                        + (price ? std::to_string(*price) : std::string("none")) + " from "
                                        + (security ? priceDate(db, security, report.asOf).value_or("nowhere")
                                                    : std::string("an unknown security")));
            }
        }
        for (const auto& [security, shares] : held) {
            ++sharesDiffer;
            check.passed = false;
            check.details.push_back(account.name + ", " + securityName[security] + ": not in the report, here "
                                    + std::to_string(shares) + " millionths of a share");
        }
        const int64_t cash = cashBalance(db, id, report.asOf);
        const int64_t quickenCash = account.cashCents.value_or(0);
        if (cash == quickenCash) {
            ++cashMatch;
        } else if (const auto linked = cash == 0 ? linkedCash(db, quickenCash, report.asOf) : std::nullopt) {
            // Older Quicken versions keep an investment account's cash in a
            // linked bank account and report its balance as the cash. QIF
            // doesn't record the link, so it's recognized by a unique balance.
            ++cashLinked;
            check.details.push_back(account.name + ": cash is the balance of linked account " + *linked);
        } else {
            ++cashDiffer;
            check.passed = false;
            check.details.push_back(account.name + ": cash in Quicken " + money(account.cashCents.value_or(0))
                                    + ", here " + money(cash));
        }
    }
    int empty = 0, notEmpty = 0;
    for (const auto& [key, account] : accounts) {
        if (reported.contains(account.first))
            continue;
        if (shown(holdings(db, account.first, report.asOf)).empty() && cashBalance(db, account.first, report.asOf) == 0) {
            ++empty;
        } else {
            ++notEmpty;
            check.passed = false;
            check.details.push_back(account.second + ": not in the report, but holds shares or cash here");
        }
    }
    check.summary.push_back("Accounts in the report " + std::to_string(report.accounts.size()));
    check.summary.push_back("Holdings: shares match " + std::to_string(sharesMatch) + ", differ "
                            + std::to_string(sharesDiffer));
    check.summary.push_back("Cash: matches " + std::to_string(cashMatch) + ", is a linked account's balance "
                            + std::to_string(cashLinked) + ", differs " + std::to_string(cashDiffer));
    check.summary.push_back("Prices (not part of the import): match " + std::to_string(pricesMatch) + ", differ "
                            + std::to_string(pricesDiffer));
    check.summary.push_back("Other investment accounts: empty " + std::to_string(empty) + ", not empty "
                            + std::to_string(notEmpty));
    return check;
}

Check sourceIdentity(Database& db, std::string_view bytes)
{
    Statement query = db.prepare("SELECT 1 FROM import_file WHERE sha256 = ?1");
    query.bind(1, sha256Hex(bytes));
    Check check{"The QIF matches the imported file", query.step(), {}, {}};
    if (!check.passed)
        check.summary.push_back("Different export or missing import digest. Comparing records anyway.");
    return check;
}

// Compare normalized lines against a clean replay. This includes conversion
// rules such as splitting a combined 401(k) transfer and reinvestment cash
// legs. The independent QIF and statement checks remain necessary because
// replay alone cannot detect a deterministic bug in the importer.
static Statement normalizedLines(Database& db)
{
    return db.prepare(R"sql(
        WITH RECURSIVE path(id, name) AS (
            SELECT id, name FROM category WHERE parent_id IS NULL
            UNION ALL SELECT c.id, p.name || ':' || c.name
            FROM category c JOIN path p ON c.parent_id = p.id
        )
        SELECT l.line, json_array(s.seq, s.amount, s.memo, path.name, a.name, pl.line, partner.seq,
            (SELECT json_group_array(tag.name ORDER BY tag.name)
             FROM split_tag st JOIN tag ON tag.id = st.tag_id WHERE st.split_id = s.id))
        FROM split s JOIN txn t ON t.id = s.txn_id
        JOIN source_line l ON l.id = t.source_id
        LEFT JOIN path ON path.id = s.category_id
        LEFT JOIN account a ON a.id = s.transfer_account_id
        LEFT JOIN split partner ON partner.id = s.partner_id
        LEFT JOIN txn pt ON pt.id = partner.txn_id
        LEFT JOIN source_line pl ON pl.id = pt.source_id
        ORDER BY l.line, s.seq
    )sql");
}

Check everyRecord(Database& db, const qif::File& file)
{
    Check check{"Every QIF record is in the database or on the review list", true, {}, {}};
    const auto fail = [&](std::string detail) {
        check.passed = false;
        check.details.push_back(std::move(detail));
    };

    // The original text of every record is kept.
    const int64_t records = static_cast<int64_t>(file.accounts.size() + file.categories.size() + file.tags.size()
                                                 + file.securities.size() + file.prices.size()
                                                 + file.transactions.size() + file.memorized.size());
    const int64_t kept = db.queryInt("SELECT count(*) FROM source_line");
    check.summary.push_back(count("QIF records", records) + ", source records kept " + std::to_string(kept));
    if (kept != records)
        fail("Source records kept " + std::to_string(kept) + ", expected " + std::to_string(records));
    {
        // And each is the file's own text, at its own line.
        std::vector<std::pair<int64_t, std::string>> expected, stored;
        const auto add = [&](const auto& list) {
            for (const auto& record : list)
                expected.emplace_back(record.source.line, record.source.text);
        };
        add(file.accounts), add(file.categories), add(file.tags), add(file.securities), add(file.prices);
        add(file.transactions);
        for (const qif::Memorized& each : file.memorized)
            expected.emplace_back(each.transaction.source.line, each.transaction.source.text);
        for (Statement q = db.prepare("SELECT line, text FROM source_line"); q.step();)
            stored.emplace_back(q.integer(0), q.text(1));
        std::sort(expected.begin(), expected.end());
        std::sort(stored.begin(), stored.end());
        if (expected != stored) {
            const auto [mine, theirs] = std::mismatch(expected.begin(), expected.end(), stored.begin(), stored.end());
            const int64_t line = mine != expected.end() ? mine->first : theirs != stored.end() ? theirs->first : 0;
            fail("A source record differs from the QIF, near line " + std::to_string(line));
        }
    }

    // Every transaction, by its line in the file: right account, right amount.
    std::map<int64_t, std::tuple<std::string, int64_t, std::string, std::optional<int64_t>, std::string>> stored;
    Statement query = db.prepare(
        "SELECT sl.line, a.name, (SELECT ifnull(sum(amount), 0) FROM split WHERE txn_id = t.id), "
        "i.action, i.quantity, s.name, t.date, t.payee, t.memo, t.void, t.num, t.cleared, "
        "i.price, i.commission, i.ratio_new, i.ratio_old "
        "FROM txn t JOIN source_line sl ON sl.id = t.source_id JOIN account a ON a.id = t.account_id "
        "LEFT JOIN invest i ON i.txn_id = t.id LEFT JOIN security s ON s.id = i.security_id");
    if (db.queryInt("SELECT count(*) FROM txn") != static_cast<int64_t>(file.transactions.size()))
        fail("Unexpected transaction count");
    // Date, payee, memo, void, number, cleared status; for investments the
    // price, commission and split ratio (new, old).
    using Header = std::tuple<std::string, std::string, std::string, bool, std::string, int64_t>;
    using Invest = std::tuple<std::optional<int64_t>, int64_t, std::optional<int64_t>, std::optional<int64_t>>;
    std::map<int64_t, Header> headers;
    std::map<int64_t, Invest> invest;
    while (query.step()) {
        if (stored.contains(query.integer(0)))
            fail("Duplicate transaction for QIF line " + std::to_string(query.integer(0)));
        headers[query.integer(0)] = {query.text(6), query.text(7), query.text(8), query.integer(9) != 0,
                                     query.text(10), query.integer(11)};
        if (!query.isNull(3)) {
            invest[query.integer(0)] = {query.optionalInteger(12), query.integer(13), query.optionalInteger(14),
                                        query.optionalInteger(15)};
        }
        stored[query.integer(0)] = {fold(query.text(1)), query.integer(2), query.isNull(3) ? "" : query.text(3),
                                    query.optionalInteger(4), query.isNull(5) ? "" : fold(query.text(5))};
    }
    int matched = 0;
    for (const qif::Transaction& txn : file.transactions) {
        const auto found = stored.find(txn.source.line);
        const std::string where = "QIF line " + std::to_string(txn.source.line);
        if (found == stored.end()) {
            fail(where + ": transaction not imported");
            continue;
        }
        const auto& [account, total, action, quantity, security] = found->second;
        const bool isVoid = txn.payee.starts_with("**VOID**");
        const bool investment = txn.accountType == "Invst";
        const int64_t cleared = txn.cleared == '*' || txn.cleared == 'c' ? 1
                                : txn.cleared == 'X' || txn.cleared == 'R' ? 2
                                                                           : 0;
        bool ok = account == fold(txn.account)
                  && headers.at(txn.source.line)
                         == Header{isoDate(txn.date), txn.payee.substr(isVoid ? 8 : 0), txn.memo, isVoid,
                                   investment ? "" : txn.number, cleared};
        if (investment) {
            ok = ok && action == txn.action && security == fold(txn.security);
            if (txn.action != "StkSplit" && txn.quantity)
                ok = ok && quantity == txn.quantity;
            if (const auto details = invest.find(txn.source.line); details != invest.end()) {
                const auto& [price, commission, ratioNew, ratioOld] = details->second;
                // A negative price in the file is left out.
                const int64_t expectedPrice = txn.price.value_or(-1);
                ok = ok && price.value_or(-1) == (expectedPrice >= 0 ? expectedPrice : -1)
                     && commission == txn.commissionCents.value_or(0);
                // QIF writes a split's ratio times ten: 2 for 1 is 20.
                if (txn.action == "StkSplit" && txn.quantity && *txn.quantity > 0) {
                    // Compare reduced ratios without overflowing either cross product.
                    const auto divisor = std::gcd(*txn.quantity, int64_t{10'000'000});
                    const auto storedDivisor = std::gcd(ratioNew.value_or(0), ratioOld.value_or(0));
                    ok = ok && ratioNew && ratioOld && *ratioNew / storedDivisor == *txn.quantity / divisor
                         && *ratioOld / storedDivisor == 10'000'000 / divisor;
                }
            }
        } else {
            ok = ok && total == txn.cents.value_or(0);
        }
        if (ok)
            ++matched;
        else
            fail(where + ": imported differently (" + txn.account + ")");
    }
    check.summary.push_back(count("QIF transactions", static_cast<int64_t>(file.transactions.size()))
                            + ", imported with the same account, date, payee, memo, number, cleared status, amount, "
                              "action, security, shares, price, commission and split ratio "
                            + std::to_string(matched));

    try {
        Database replay(":memory:");
        Ledger ledger(replay);
        importQif(ledger, file, "validation.qif", "replay");
        Statement expected = normalizedLines(replay);
        Statement actual = normalizedLines(db);
        while (true) {
            const bool left = expected.step(), right = actual.step();
            if (!left && !right)
                break;
            if (!left || !right || expected.integer(0) != actual.integer(0) || expected.text(1) != actual.text(1)) {
                fail("First differing split or investment cash line near QIF line "
                     + std::to_string(left ? expected.integer(0) : actual.integer(0)));
                break;
            }
        }
    } catch (const RefusedChange&) {
        fail("The supplied export failed ledger checks during comparison");
    } catch (const DatabaseError& error) {
        fail(std::string("Cannot compare normalized lines: ") + error.what());
    }

    // Every price, by date, on each security it names: by symbol, every
    // security in the file with that symbol, even one whose symbol had to be
    // dropped because another has it too; else the security of that name.
    // A day's price is the last one given for it; one for a symbol no
    // security has is on the review list instead.
    std::map<std::string, int64_t> securityId;
    for (Statement q = db.prepare("SELECT id, name FROM security"); q.step();)
        securityId.emplace(fold(q.text(1)), q.integer(0));
    std::map<std::string, std::vector<int64_t>> bySymbol;
    for (const qif::Security& each : file.securities) {
        const auto id = securityId.find(fold(each.name));
        if (!each.symbol.empty() && id != securityId.end()) {
            auto& list = bySymbol[fold(each.symbol)];
            if (std::find(list.begin(), list.end(), id->second) == list.end())
                list.push_back(id->second);
        }
    }
    const auto targetsOf = [&](const qif::Price& each) {
        if (const auto found = bySymbol.find(fold(each.symbol)); found != bySymbol.end())
            return found->second;
        if (const auto named = securityId.find(fold(each.symbol)); named != securityId.end())
            return std::vector<int64_t>{named->second};
        return std::vector<int64_t>{};
    };
    std::map<std::pair<int64_t, std::string>, int64_t> latest;
    for (const qif::Price& each : file.prices) {
        if (each.price)
            for (const int64_t id : targetsOf(each))
                latest[{id, isoDate(each.date)}] = *each.price;
    }
    Statement price = db.prepare("SELECT price FROM price WHERE security_id = ?1 AND date = ?2");
    Statement listed = db.prepare("SELECT 1 FROM review WHERE kind = 'unknown_price_symbol' AND detail = ?1");
    int prices = 0, blank = 0, unknown = 0;
    for (const qif::Price& qifPrice : file.prices) {
        const auto targets = targetsOf(qifPrice);
        const std::string date = isoDate(qifPrice.date);
        if (targets.empty()) {
            ++unknown;
            listed.bind(1, qifPrice.symbol + " " + date);
            if (!listed.step())
                fail("QIF line " + std::to_string(qifPrice.source.line) + ": price for an unknown symbol not on the review list");
            listed.reset();
            continue;
        }
        if (!qifPrice.price) {
            ++blank;
            continue;
        }
        bool ok = true;
        for (const int64_t id : targets) {
            price.bind(1, id).bind(2, date);
            ok = ok && price.step() && price.integer(0) == latest[{id, date}];
            price.reset();
        }
        if (ok)
            ++prices;
        else
            fail("QIF line " + std::to_string(qifPrice.source.line) + ": price not imported");
    }
    const int64_t blankListed = db.queryInt("SELECT count(*) FROM review WHERE kind = 'blank_price'");
    const int64_t unknownListed = db.queryInt("SELECT count(*) FROM review WHERE kind = 'unknown_price_symbol'");
    check.summary.push_back(count("QIF prices", static_cast<int64_t>(file.prices.size())) + ", imported "
                            + std::to_string(prices) + ", blank and on the review list "
                            + std::to_string(blankListed) + " of " + std::to_string(blank)
                            + ", for an unknown symbol and on the review list " + std::to_string(unknownListed)
                            + " of " + std::to_string(unknown));
    if (blankListed != blank)
        fail("Blank prices on the review list " + std::to_string(blankListed) + ", expected " + std::to_string(blank));
    if (unknownListed != unknown)
        fail("Prices for unknown symbols on the review list " + std::to_string(unknownListed) + ", expected "
             + std::to_string(unknown));

    // Accounts, securities, categories and tags by name.
    const auto names = [&](const char* sql) {
        std::set<std::string> out;
        Statement q = db.prepare(sql);
        while (q.step())
            out.insert(fold(q.text(0)));
        return out;
    };
    const auto accounts = names("SELECT name FROM account");
    const auto securities = names("SELECT name FROM security");
    const auto tags = names("SELECT name FROM tag");
    const auto categories = names(
        "WITH RECURSIVE path (id, name) AS (SELECT id, name FROM category WHERE parent_id IS NULL "
        "UNION ALL SELECT c.id, p.name || ':' || c.name FROM category c JOIN path p ON c.parent_id = p.id) "
        "SELECT name FROM path");
    int missing = 0;
    const auto need = [&](const std::set<std::string>& have, const std::string& name, const char* what) {
        if (!have.contains(fold(name))) {
            ++missing;
            fail(std::string(what) + " not imported: " + name);
        }
    };
    for (const auto& a : file.accounts)
        need(accounts, a.name, "Account");
    for (const auto& s : file.securities)
        need(securities, s.name, "Security");
    for (const auto& t : file.tags)
        need(tags, t.name, "Tag");
    for (const auto& c : file.categories)
        need(categories, c.name, "Category");
    check.summary.push_back("Accounts, securities, tags and categories missing " + std::to_string(missing));

    const int64_t unreadable = db.queryInt("SELECT count(*) FROM review WHERE kind = 'unreadable'");
    check.summary.push_back(count("Problems reading the file", static_cast<int64_t>(file.problems.size()))
                            + ", on the review list " + std::to_string(unreadable));
    if (unreadable != static_cast<int64_t>(file.problems.size()))
        fail("Not every reading problem is on the review list");
    return check;
}

Check rulesHold(Ledger& ledger)
{
    Check check{"The database's own rules hold", true, {}, {}};
    const auto broken = ledger.violations();
    check.passed = broken.empty();
    check.summary.push_back(count("Broken rules", static_cast<int64_t>(broken.size())));
    for (const Violation& v : broken)
        check.details.push_back("Transaction " + std::to_string(v.txnId) + ": " + v.kind + " " + v.detail);

    auto statements = ledger.database().prepare("SELECT DISTINCT a.id,a.name FROM account a JOIN reconciliation r ON r.account_id=a.id");
    int unbalanced = 0;
    while (statements.step()) {
        if (auto warning = unbalancedStatement(ledger.database(), statements.integer(0), false)) {
            ++unbalanced;
            check.details.push_back(statements.text(1) + ": statement no longer balances, difference "
                                    + Money::fromCents(warning->difference).toString());
        }
    }
    check.passed = check.passed && unbalanced == 0;
    check.summary.push_back(count("Unbalanced statements", unbalanced));
    check.summary.push_back(count("Transfer pairs", ledger.database().queryInt(
        "SELECT count(*) FROM split WHERE id<partner_id")));
    check.summary.push_back(count("Transfer pairs with different dates", ledger.database().queryInt(kDifferentDatePairs)));
    Statement query = ledger.database().prepare("SELECT kind, count(*) FROM review WHERE resolved = 0 GROUP BY kind");
    while (query.step())
        check.summary.push_back("Open review items, " + query.text(0) + " " + std::to_string(query.integer(1)));
    // Names and amounts belong only in the detailed output.
    auto notes = ledger.database().prepare(
        "SELECT r.kind,a.name,t.date,r.detail FROM review r JOIN txn t ON t.id=r.txn_id "
        "JOIN account a ON a.id=t.account_id WHERE r.resolved=0 "
        "AND r.kind IN ('transfer_date_differs','unpaired_transfer','unknown_account') ORDER BY t.date,r.id");
    while (notes.step())
        check.details.push_back(notes.text(0) + " " + notes.text(1) + " " + notes.text(2) + " — " + notes.text(3));
    return check;
}

Check balancesMatch(Database& db, const BalanceReport& report)
{
    Check check{"Balances match Quicken's Account Balances report as of " + isoDate(report.asOf), true, {}, {}};
    std::map<std::string, std::pair<int64_t, std::string>> accounts; // Folded name to id and name.
    Statement query = db.prepare("SELECT id, name FROM account");
    while (query.step())
        accounts[fold(query.text(1))] = {query.integer(0), query.text(1)};

    int matched = 0, differ = 0, unknown = 0, stalePrice = 0;
    std::set<int64_t> reported;
    for (const auto& [name, expected] : report.accounts) {
        const auto found = accounts.find(fold(name));
        if (found == accounts.end()) {
            ++unknown;
            check.passed = false;
            check.details.push_back("In the report but not in the database: " + name);
            continue;
        }
        reported.insert(found->second.first);
        const int64_t actual = accountBalance(db, found->second.first, report.asOf);
        if (actual == expected) {
            ++matched;
        } else {
            ++differ;
            check.passed = false;
            std::string why;
            for (const auto& [security, shares] : holdings(db, found->second.first, report.asOf)) {
                const auto date = priceDate(db, security, report.asOf);
                if (shares > 0 && (!date || *date < isoDate(Date(std::chrono::sys_days(report.asOf) - std::chrono::days{7})))) {
                    ++stalePrice;
                    why = "; the QIF has no price for a holding after " + date.value_or("(never)");
                    break;
                }
            }
            check.details.push_back(name + ": Quicken " + money(expected) + ", here " + money(actual) + ", difference "
                                    + (Money::fromCents(actual) - Money::fromCents(expected)).toString() + why);
        }
    }
    int zero = 0, notZero = 0;
    for (const auto& [key, account] : accounts) {
        if (reported.contains(account.first))
            continue;
        const int64_t actual = accountBalance(db, account.first, report.asOf);
        if (actual == 0) {
            ++zero;
        } else {
            ++notZero;
            check.passed = false;
            check.details.push_back(account.second + ": not in the report, so zero in Quicken; here " + money(actual));
        }
    }
    check.summary.push_back("Accounts in the report " + std::to_string(report.accounts.size()) + ": match "
                            + std::to_string(matched) + ", differ " + std::to_string(differ) + " ("
                            + std::to_string(stalePrice) + " lacking a recent price in the QIF), not found "
                            + std::to_string(unknown));
    check.summary.push_back("Other accounts: zero " + std::to_string(zero) + ", not zero " + std::to_string(notZero));
    return check;
}

} // namespace core::validate

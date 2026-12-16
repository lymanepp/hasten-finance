// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/validate.h"

#include "core/balances.h"
#include "core/money.h"

#include <map>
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
    BalanceReport report;
    const std::regex asOf(R"(As of (\d{1,2})/(\d{1,2})/(\d{4}))");
    std::smatch match;
    if (rows.empty() || !std::regex_search(rows[0][0], match, asOf))
        throw std::runtime_error("Not an Account Balances report: no \"As of\" date in the first row");
    report.asOf = std::chrono::year{std::stoi(match[3])} / std::chrono::month{static_cast<unsigned>(std::stoi(match[1]))}
                  / std::chrono::day{static_cast<unsigned>(std::stoi(match[2]))};
    for (std::size_t i = 1; i < rows.size(); ++i) {
        const auto& row = rows[i];
        if (row.size() < 3 || row[1].empty() || row[2].empty())
            continue;
        if (row[1].starts_with("TOTAL") || row[1].starts_with("OVERALL TOTAL"))
            continue;
        const auto amount = Money::parse(row[2]);
        if (!amount)
            continue; // A heading such as the date column.
        report.accounts.emplace_back(row[1], amount->cents());
    }
    if (report.accounts.empty())
        throw std::runtime_error("No accounts found in the Account Balances report");
    return report;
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

    // Every transaction, by its line in the file: right account, right amount.
    std::map<int64_t, std::tuple<std::string, int64_t, std::string, std::optional<int64_t>, std::string>> stored;
    Statement query = db.prepare(
        "SELECT sl.line, a.name, (SELECT ifnull(sum(amount), 0) FROM split WHERE txn_id = t.id), "
        "i.action, i.quantity, s.name "
        "FROM txn t JOIN source_line sl ON sl.id = t.source_id JOIN account a ON a.id = t.account_id "
        "LEFT JOIN invest i ON i.txn_id = t.id LEFT JOIN security s ON s.id = i.security_id");
    while (query.step()) {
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
        bool ok = account == fold(txn.account);
        if (txn.accountType == "Invst") {
            ok = ok && action == txn.action && security == fold(txn.security);
            if (txn.action != "StkSplit" && txn.quantity)
                ok = ok && quantity == txn.quantity;
        } else {
            ok = ok && total == txn.cents.value_or(0);
        }
        if (ok)
            ++matched;
        else
            fail(where + ": imported differently (" + txn.account + ")");
    }
    check.summary.push_back(count("QIF transactions", static_cast<int64_t>(file.transactions.size()))
                            + ", imported with the same account and amount, action, security and shares "
                            + std::to_string(matched));

    // Every price, by symbol (or name) and date, with the same value. The
    // security is looked up first so each price is one primary-key read.
    std::map<std::string, int64_t> security;
    {
        Statement q = db.prepare("SELECT id, name, symbol FROM security");
        while (q.step()) {
            if (!q.text(2).empty())
                security[fold(q.text(2))] = q.integer(0);
            security.emplace(fold(q.text(1)), q.integer(0));
        }
    }
    Statement price = db.prepare("SELECT price FROM price WHERE security_id = ?1 AND date = ?2");
    int prices = 0, blank = 0;
    for (const qif::Price& qifPrice : file.prices) {
        if (!qifPrice.price) {
            ++blank;
            continue;
        }
        bool ok = false;
        if (const auto found = security.find(fold(qifPrice.symbol)); found != security.end()) {
            price.bind(1, found->second).bind(2, isoDate(qifPrice.date));
            ok = price.step() && price.integer(0) == *qifPrice.price;
            price.reset();
        }
        if (ok)
            ++prices;
        else
            fail("QIF line " + std::to_string(qifPrice.source.line) + ": price not imported");
    }
    const int64_t blankListed = db.queryInt("SELECT count(*) FROM review WHERE kind = 'blank_price'");
    check.summary.push_back(count("QIF prices", static_cast<int64_t>(file.prices.size())) + ", imported "
                            + std::to_string(prices) + ", blank and on the review list "
                            + std::to_string(blankListed) + " of " + std::to_string(blank));
    if (blankListed != blank)
        fail("Blank prices on the review list " + std::to_string(blankListed) + ", expected " + std::to_string(blank));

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

    std::map<std::string, int> open;
    Statement query = ledger.database().prepare("SELECT kind, count(*) FROM review WHERE resolved = 0 GROUP BY kind");
    while (query.step())
        check.summary.push_back("Open review items, " + query.text(0) + " " + std::to_string(query.integer(1)));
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
                                    + money(actual - expected) + why);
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

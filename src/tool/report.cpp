// SPDX-License-Identifier: GPL-3.0-or-later
#include "report.h"

#include "files.h"

#include "core/balances.h"
#include "core/database.h"
#include "core/ledger.h"
#include "core/money.h"
#include "core/qif.h"
#include "core/validate.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace {

using std::int64_t;
namespace validate = core::validate;

std::string html(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += c;
        }
    }
    return out;
}

std::string money(int64_t cents) { return core::Money::fromCents(cents).toString(); }

std::string shares(int64_t millionths)
{
    const bool negative = millionths < 0;
    const int64_t value = negative ? -millionths : millionths;
    char text[48];
    std::snprintf(text, sizeof text, "%s%lld.%06lld", negative ? "-" : "", static_cast<long long>(value / 1'000'000),
                  static_cast<long long>(value % 1'000'000));
    std::string out = text;
    while (out.back() == '0')
        out.pop_back();
    if (out.back() == '.')
        out.pop_back();
    return out;
}

std::string amountCell(int64_t cents)
{
    return std::string("<td class=\"num") + (cents < 0 ? " neg" : "") + "\">" + html(money(cents)) + "</td>";
}

struct Kind {
    const char* title;
    const char* meaning;
};

// What each review item means and what to do about it.
const std::map<std::string, Kind> kKinds = {
    {"unpaired_transfer",
     {"Transfers without a partner",
      "No unambiguous partner was found within 10 days. The amount still counts in its own account. "
      "Additional transactions within 15 days are shown for comparison."}},
    {"transfer_date_differs",
     {"Transfer pairs with different dates", "These lines were paired across dates. Both original dates were kept for review."}},
    {"possible_duplicate",
     {"Possible duplicates",
      "Transactions in one account with the same date, payee and amount, and nothing else to tell them apart: the "
      "same check number, memo and lines, no transfer partner of their own, and not all reconciled. Same-day "
      "repeats that differ in any of those, or that were all reconciled against a statement, aren't listed."}},
    {"missing_quantity",
     {"Shares moved without a quantity",
      "An investment action that adds or removes shares, with no share count in the file. It changes no holding, so "
      "if the holdings match Quicken it was empty in Quicken too."}},
    {"missing_security",
     {"Investment actions without a security",
      "An action that needs a security, such as a dividend, but names none. Its cash still counts."}},
    {"negative_quantity",
     {"Negative share quantities",
      "A share count written as negative, which moves shares the opposite way: a ShrsOut of -10 adds 10 shares. "
      "Quicken's balances confirm this reading."}},
    {"negative_holding",
     {"Holdings below zero",
      "A holding that ends with fewer than zero shares, such as shares removed from a cash-sweep fund that only "
      "ever paid dividends. Quicken values it at nothing, and so does Hasten."}},
    {"balance_adjustment",
     {"Balance adjustments",
      "Amounts that force a balance rather than record money moving: Quicken's Balance Adjustment when a "
      "reconciliation didn't balance, Update Cash Balance in an investment account, or a transfer of an account to "
      "itself other than its opening balance. The money in them has no source. Compare with the statement for that "
      "period."}},
    {"asset_value_update",
     {"Asset value updates",
      "Balance adjustments in asset accounts, which is how Quicken records a new estimate of a value such as a "
      "home's or a car's. They are grouped by account: check that each account is one where estimates belong."}},
    {"blank_price",
     {"Blank prices", "Price lines with a date but no price. They were left out; nothing else depends on them."}},
    {"duplicate_symbol",
     {"Securities sharing a symbol",
      "Two securities with the same ticker symbol. Symbols must be unique, so the second keeps none; both get the "
      "prices written under the symbol."}},
    {"memorized_payee_skipped",
     {"Repeated memorized payees",
      "Quicken can memorize a payee more than once, for example once as a payment and once as a deposit. The first "
      "one was kept."}},
    {"memorized_link_missing",
     {"Memorized payees that name something missing",
      "A memorized payee names a category, account or tag that no longer exists in the file. The payee was kept "
      "with that part left empty; fill it in or delete the memorized payee."}},
    {"unreadable", {"Unreadable records", "Parts of the file the reader couldn't understand."}},
    {"unknown_account", {"Transfers to unknown accounts", "A transfer names an account that isn't in the file."}},
    {"unknown_security", {"Unknown securities", "An investment action names a security that isn't in the file."}},
    {"unknown_action", {"Unknown investment actions", "An investment action Hasten doesn't know."}},
    {"amount_mismatch",
     {"Transfer amounts that differ", "An investment transfer whose two amount fields in the file disagree."}},
    {"split_total",
     {"Split lines that don't add up",
      "The split lines don't add up to the total; a line for the difference was added."}},
    {"category_kind",
     {"Subcategories of the other kind",
      "A subcategory listed as income under an expense category, or the other way round. It takes its parent's "
      "kind."}},
};

class Report {
public:
    Report(core::Database& db, std::ostream& out) : db_(db), out_(out) {}

    void transactionTable(const std::vector<int64_t>& ids, const std::string& note = {});
    void unpaired(int64_t txnId);
    std::vector<int64_t> duplicates(int64_t txnId); // Shows the group; returns its members.

private:
    core::Database& db_;
    std::ostream& out_;
};

void Report::transactionTable(const std::vector<int64_t>& ids, const std::string& note)
{
    core::Statement query = db_.prepare(
        "SELECT t.date, a.name, t.num, t.payee, t.memo, t.void, "
        "(SELECT ifnull(sum(amount), 0) FROM split WHERE txn_id = t.id), i.action, s.name, i.quantity, sl.line, "
        "sl.text FROM txn t JOIN account a ON a.id = t.account_id LEFT JOIN invest i ON i.txn_id = t.id "
        "LEFT JOIN security s ON s.id = i.security_id LEFT JOIN source_line sl ON sl.id = t.source_id "
        "WHERE t.id = ?1");
    out_ << "<table class=\"txns\"><thead><tr><th>Date</th><th>Account</th><th>Num or action</th><th>Payee</th>"
            "<th>Memo</th><th class=\"num\">Amount</th><th>QIF line</th></tr></thead><tbody>";
    for (const int64_t id : ids) {
        query.bind(1, id);
        if (!query.step()) {
            query.reset();
            continue;
        }
        std::string action = query.text(2);
        if (!query.isNull(7)) {
            action = query.text(7);
            if (!query.isNull(8))
                action += " " + query.text(8);
            if (!query.isNull(9))
                action += ", " + shares(query.integer(9)) + " shares";
        }
        out_ << "<tr><td>" << html(query.text(0)) << "</td><td>" << html(query.text(1)) << "</td><td>"
             << html(action) << "</td><td>" << (query.integer(5) ? "<span class=\"tag\">void</span> " : "")
             << html(query.text(3)) << "</td><td>" << html(query.text(4)) << "</td>" << amountCell(query.integer(6))
             << "<td>";
        if (!query.isNull(10)) {
            out_ << "<details><summary>" << query.integer(10) << "</summary><pre>" << html(query.text(11))
                 << "</pre></details>";
        }
        out_ << "</td></tr>";
        query.reset();
    }
    out_ << "</tbody></table>";
    if (!note.empty())
        out_ << "<p class=\"note\">" << note << "</p>";
}

void Report::unpaired(int64_t txnId)
{
    transactionTable({txnId});
    core::Statement lines = db_.prepare(
        "SELECT s.seq, o.id, o.name, s.amount, t.date, t.account_id FROM split s JOIN txn t ON t.id = s.txn_id "
        "JOIN account o ON o.id = s.transfer_account_id "
        "WHERE s.txn_id = ?1 AND s.partner_id IS NULL AND s.transfer_account_id <> t.account_id");
    core::Statement candidates = db_.prepare(
        "SELECT t.id, abs(julianday(t.date) - julianday(?2)) AS gap FROM txn t "
        "WHERE t.account_id = ?1 AND abs(julianday(t.date) - julianday(?2)) <= 15 AND ("
        "  EXISTS (SELECT 1 FROM split s WHERE s.txn_id = t.id AND s.amount = ?3) OR"
        "  (SELECT sum(amount) FROM split WHERE txn_id = t.id) = ?3) "
        "ORDER BY gap, t.date LIMIT 5");
    lines.bind(1, txnId);
    while (lines.step()) {
        out_ << "<p class=\"line\">Line " << lines.integer(0) << ": " << html(money(lines.integer(3)))
             << " to <b>" << html(lines.text(2)) << "</b>, with no partner there.</p>";
        candidates.bind(1, lines.integer(1)).bind(2, lines.text(4)).bind(3, -lines.integer(3));
        std::vector<int64_t> found;
        while (candidates.step())
            found.push_back(candidates.integer(0));
        candidates.reset();
        if (found.empty()) {
            out_ << "<p class=\"note\">No transaction in " << html(lines.text(2))
                 << " has the opposite amount within 15 days.</p>";
        } else {
            out_ << "<p class=\"note\">Possible matches in " << html(lines.text(2)) << ":</p>";
            transactionTable(found);
        }
    }
}

std::vector<int64_t> Report::duplicates(int64_t txnId)
{
    core::Statement group = db_.prepare(
        "WITH me AS (SELECT account_id, date, payee, (SELECT sum(amount) FROM split WHERE txn_id = ?1) AS total "
        "FROM txn WHERE id = ?1) "
        "SELECT t.id FROM txn t, me WHERE t.account_id = me.account_id AND t.date = me.date "
        "AND t.payee = me.payee COLLATE NOCASE AND t.void = 0 "
        "AND (SELECT sum(amount) FROM split WHERE txn_id = t.id) = me.total ORDER BY t.id");
    // The whole group is shown, including members that differ, for context.
    group.bind(1, txnId);
    std::vector<int64_t> ids;
    while (group.step())
        ids.push_back(group.integer(0));
    transactionTable(ids);
    return ids;
}

const char* kStyle = R"(
:root { color-scheme: light dark; --line: #8884; --muted: #888; --bad: #c0392b; --good: #2e7d32; --band: #8881; }
body { font: 14px/1.45 system-ui, sans-serif; margin: 0 auto; max-width: 1200px; padding: 0 24px 48px; }
header { position: sticky; top: 0; background: Canvas; padding: 12px 0; border-bottom: 1px solid var(--line); z-index: 1; }
h1 { font-size: 20px; margin: 0 0 8px; } h2 { font-size: 17px; margin: 28px 0 8px; }
input[type=search] { width: 100%; max-width: 420px; padding: 6px 10px; font: inherit; }
table { border-collapse: collapse; width: 100%; margin: 6px 0 10px; }
th, td { text-align: left; padding: 4px 8px; border-bottom: 1px solid var(--line); vertical-align: top; }
th { font-weight: 600; color: var(--muted); } tbody tr:nth-child(even) { background: var(--band); }
.num { text-align: right; font-variant-numeric: tabular-nums; white-space: nowrap; } .neg { color: var(--bad); }
.pass { color: var(--good); font-weight: 600; } .fail { color: var(--bad); font-weight: 600; }
.note, .meaning { color: var(--muted); margin: 4px 0; } .line { margin: 10px 0 2px; }
.item { border-left: 3px solid var(--line); padding: 2px 0 2px 12px; margin: 14px 0; }
details > summary { cursor: pointer; } h2 + details, section > details { margin: 6px 0; }
section > details > summary { font-weight: 600; font-size: 15px; padding: 6px 0; }
pre { background: var(--band); padding: 8px; white-space: pre-wrap; margin: 4px 0; }
.tag { font-size: 11px; border: 1px solid var(--line); border-radius: 4px; padding: 0 4px; color: var(--muted); }
.diff { color: var(--bad); font-weight: 600; } ul { margin: 4px 0; padding-left: 20px; }
)";

// Hides every item and table row that doesn't contain the filter text.
const char* kScript = R"(
const box = document.getElementById('filter');
box.addEventListener('input', () => {
  const text = box.value.trim().toLowerCase();
  for (const el of document.querySelectorAll('.item, #accounts tbody tr, .plain tbody tr')) {
    el.style.display = !text || el.textContent.toLowerCase().includes(text) ? '' : 'none';
  }
  if (text) for (const d of document.querySelectorAll('section > details')) d.open = true;
});
)";

core::Date today()
{
    return core::Date(std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now()));
}

} // namespace

int reportCommand(const std::string& dbPath, const std::string& outPath, const std::string& qifPath,
                  const std::string& balancesPath, const std::string& portfolioPath)
{
    if (!std::filesystem::exists(dbPath)) {
        std::cerr << "Error: " << dbPath << " doesn't exist\n";
        return 1;
    }
    checkReportPath(outPath, dbPath, qifPath, balancesPath, portfolioPath);
    core::Database db(dbPath, core::Database::Mode::Inspect);
    core::Ledger ledger(db);

    std::optional<validate::BalanceReport> balances;
    if (!balancesPath.empty())
        balances = validate::readBalanceReport(readBytes(balancesPath));
    std::optional<validate::PortfolioReport> portfolio;
    if (!portfolioPath.empty())
        portfolio = validate::readPortfolioReport(readBytes(portfolioPath));
    const core::Date asOf = balances ? balances->asOf : today();

    std::vector<validate::Check> checks;
    if (!qifPath.empty()) {
        const auto bytes = readBytes(qifPath);
        checks.push_back(validate::sourceIdentity(db, bytes));
        checks.push_back(validate::everyRecord(db, core::qif::parse(bytes)));
    }
    checks.push_back(validate::rulesHold(ledger));
    if (balances)
        checks.push_back(validate::balancesMatch(db, *balances));
    if (portfolio)
        checks.push_back(validate::holdingsMatch(db, *portfolio));

    StagedFile staged(outPath);
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(staged.path(), std::ios::binary);
    Report report(db, out);

    std::string fileName = "(unknown file)", importedAt;
    {
        core::Statement q = db.prepare("SELECT name, imported_at FROM import_file ORDER BY id DESC LIMIT 1");
        if (q.step()) {
            fileName = q.text(0);
            importedAt = q.text(1);
        }
    }
    out << "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
           "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
           "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; style-src 'unsafe-inline'; "
           "script-src 'unsafe-inline'\">"
           "<title>Import review: "
        << html(fileName) << "</title><style>" << kStyle << "</style></head><body>";
    out << "<header><h1>Import review: " << html(fileName) << "</h1><p class=\"note\">Imported " << html(importedAt)
        << ". Balances as of " << core::isoDate(asOf)
        << ". This page holds financial details: keep it private.</p>"
           "<input id=\"filter\" type=\"search\" placeholder=\"Filter by account, payee, amount, date, security...\">"
           "</header>";

    // What came in.
    out << "<h2>What was imported</h2><table class=\"plain\"><tbody>";
    const std::pair<const char*, const char*> counts[] = {
        {"Accounts", "SELECT count(*) FROM account"},
        {"Categories", "SELECT count(*) FROM category"},
        {"Tags", "SELECT count(*) FROM tag"},
        {"Securities", "SELECT count(*) FROM security"},
        {"Prices", "SELECT count(*) FROM price"},
        {"Transactions", "SELECT count(*) FROM txn"},
        {"Lines", "SELECT count(*) FROM split"},
        {"Transfer pairs", "SELECT count(*) / 2 FROM split WHERE partner_id IS NOT NULL"},
        {"Transfer pairs with different dates", validate::kDifferentDatePairs},
        {"Memorized payees", "SELECT count(*) FROM memorized_payee"},
        {"Original QIF records kept", "SELECT count(*) FROM source_line"},
        {"Open review items", "SELECT count(*) FROM review WHERE resolved = 0"},
    };
    for (const auto& [label, sql] : counts)
        out << "<tr><td>" << label << "</td><td class=\"num\">" << db.queryInt(sql) << "</td></tr>";
    out << "</tbody></table>";

    // The validator.
    out << "<h2>Checks</h2>";
    for (std::size_t i = 0; i < checks.size(); ++i) {
        const validate::Check& check = checks[i];
        out << "<details" << (check.passed ? "" : " open") << "><summary>" << html(check.name) << ": "
            << (check.passed ? "<span class=\"pass\">passed</span>" : "<span class=\"fail\">failed</span>")
            << "</summary><ul>";
        for (const std::string& line : check.summary)
            out << "<li>" << html(line) << "</li>";
        out << "</ul>";
        if (!check.details.empty()) {
            out << "<p class=\"note\">" << (check.passed ? "Notes:" : "Failures and notes:") << "</p><ul>";
            for (const std::string& line : check.details)
                out << "<li>" << html(line) << "</li>";
            out << "</ul>";
        }
        out << "</details>";
    }
    if (qifPath.empty())
        out << "<p class=\"note\">Give --qif to check that every record in the file was imported.</p>";
    if (!balances)
        out << "<p class=\"note\">Give --balances with Quicken's Account Balances report to compare balances.</p>";
    if (!portfolio)
        out << "<p class=\"note\">Give --portfolio with Quicken's Portfolio Value report to compare shares.</p>";

    // Accounts.
    std::map<std::string, int64_t> quicken;
    if (balances) {
        for (const auto& [name, cents] : balances->accounts) {
            std::string key = name;
            for (char& c : key)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            quicken[key] = cents;
        }
    }
    out << "<h2>Accounts</h2><table id=\"accounts\"><thead><tr><th>Account</th><th>Kind</th>"
           "<th class=\"num\">Transactions</th><th>First</th><th>Last</th><th class=\"num\">Balance</th>"
        << (balances ? "<th class=\"num\">Quicken</th><th class=\"num\">Difference</th>" : "")
        << "<th class=\"num\">Open items</th></tr></thead><tbody>";
    core::Statement accounts = db.prepare(
        "SELECT a.id, a.name, a.kind, a.tax_treatment, count(t.id), min(t.date), max(t.date), "
        "(SELECT count(*) FROM review r JOIN txn x ON x.id = r.txn_id WHERE x.account_id = a.id AND r.resolved = 0) "
        "FROM account a LEFT JOIN txn t ON t.account_id = a.id GROUP BY a.id ORDER BY a.kind, a.name");
    while (accounts.step()) {
        const int64_t balance = core::accountBalance(db, accounts.integer(0), asOf);
        std::string kind = accounts.text(2);
        if (kind == "investment" && accounts.text(3) != "taxable")
            kind += " (" + accounts.text(3) + ")";
        out << "<tr><td>" << html(accounts.text(1)) << "</td><td>" << html(kind) << "</td><td class=\"num\">"
            << accounts.integer(4) << "</td><td>" << (accounts.isNull(5) ? "" : html(accounts.text(5))) << "</td><td>"
            << (accounts.isNull(6) ? "" : html(accounts.text(6))) << "</td>" << amountCell(balance);
        if (balances) {
            std::string key = accounts.text(1);
            for (char& c : key)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            const auto found = quicken.find(key);
            const int64_t theirs = found == quicken.end() ? 0 : found->second;
            out << (found == quicken.end() ? "<td class=\"num note\">not listed</td>" : amountCell(theirs))
                << (balance == theirs ? "<td></td>"
                                      : "<td class=\"num diff\">" + html(money(balance - theirs)) + "</td>");
        }
        out << "<td class=\"num\">" << (accounts.integer(7) ? std::to_string(accounts.integer(7)) : "") << "</td></tr>";
    }
    out << "</tbody></table>";

    // The review list.
    out << "<h2>Review list</h2><p class=\"meaning\">Import exceptions and informational notices. Nothing "
           "here was changed or guessed; each item shows the original QIF text under its line number.</p>";
    core::Statement kinds = db.prepare(
        "SELECT kind, count(*) FROM review WHERE resolved = 0 GROUP BY kind ORDER BY count(*) DESC");
    core::Statement items = db.prepare(
        "SELECT r.id, r.txn_id, r.detail FROM review r LEFT JOIN txn t ON t.id = r.txn_id "
        "WHERE r.kind = ?1 AND r.resolved = 0 ORDER BY t.date, r.id");
    while (kinds.step()) {
        const std::string kind = kinds.text(0);
        const auto known = kKinds.find(kind);
        out << "<section><details><summary>"
            << html(known == kKinds.end() ? kind : std::string(known->second.title)) << " (" << kinds.integer(1)
            << ")</summary>";
        if (known != kKinds.end())
            out << "<p class=\"meaning\">" << html(known->second.meaning) << "</p>";

        items.bind(1, kind);
        if (kind == "asset_value_update") {
            // Grouped by account: an estimate updated every month adds up.
            core::Statement byAccount = db.prepare(
                "SELECT a.name, count(*), min(t.date), max(t.date), "
                "sum((SELECT sum(amount) FROM split WHERE txn_id = t.id)) "
                "FROM review r JOIN txn t ON t.id = r.txn_id JOIN account a ON a.id = t.account_id "
                "WHERE " + core::kContributes + " AND r.kind = 'asset_value_update' AND r.resolved = 0 GROUP BY a.id ORDER BY a.name");
            out << "<table class=\"plain\"><thead><tr><th>Account</th><th class=\"num\">Updates</th><th>From</th>"
                   "<th>To</th><th class=\"num\">Total change</th></tr></thead><tbody>";
            while (byAccount.step()) {
                out << "<tr><td>" << html(byAccount.text(0)) << "</td><td class=\"num\">" << byAccount.integer(1)
                    << "</td><td>" << html(byAccount.text(2)) << "</td><td>" << html(byAccount.text(3)) << "</td>"
                    << amountCell(byAccount.integer(4)) << "</tr>";
            }
            out << "</tbody></table>";
        } else if (kind == "blank_price") {
            // Grouped by symbol, since there can be hundreds.
            std::map<std::string, std::vector<std::string>> bySymbol;
            while (items.step()) {
                const std::string detail = items.text(2);
                const auto space = detail.rfind(' ');
                bySymbol[detail.substr(0, space)].push_back(space == std::string::npos ? "" : detail.substr(space + 1));
            }
            out << "<table class=\"plain\"><thead><tr><th>Symbol</th><th class=\"num\">Blank prices</th><th>From</th>"
                   "<th>To</th></tr></thead><tbody>";
            for (auto& [symbol, dates] : bySymbol) {
                std::sort(dates.begin(), dates.end());
                out << "<tr><td>" << html(symbol) << "</td><td class=\"num\">" << dates.size() << "</td><td>"
                    << html(dates.front()) << "</td><td>" << html(dates.back()) << "</td></tr>";
            }
            out << "</tbody></table>";
        } else {
            std::set<int64_t> shownDuplicates;
            while (items.step()) {
                if (items.isNull(1)) {
                    out << "<div class=\"item\">" << html(items.text(2)) << "</div>";
                    continue;
                }
                const int64_t txn = items.integer(1);
                if (kind == "possible_duplicate" && shownDuplicates.contains(txn))
                    continue;
                out << "<div class=\"item\">";
                if (kind == "unpaired_transfer") {
                    out << "<p>" << html(items.text(2)) << "</p>";
                    report.unpaired(txn);
                } else if (kind == "possible_duplicate") {
                    for (const int64_t member : report.duplicates(txn))
                        shownDuplicates.insert(member);
                }
                else
                    report.transactionTable({txn}, items.text(2).empty() ? "" : html(items.text(2)));
                out << "</div>";
            }
        }
        items.reset();
        out << "</details></section>";
    }

    out << "<script>" << kScript << "</script></body></html>\n";
    out.close();
    staged.publishReport();
    std::printf("Wrote %s\n", outPath.c_str());
    return 0;
}

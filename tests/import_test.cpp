// SPDX-License-Identifier: GPL-3.0-or-later
// The QIF importer and the import validator, on a small made-up file that
// has each case found in a real 30-year Quicken export.
#include "core/balances.h"
#include "core/database.h"
#include "core/entry.h"
#include "core/ledger.h"
#include "core/qif.h"
#include "core/qif_import.h"
#include "core/sha256.h"
#include "core/validate.h"

#include <algorithm>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace std::chrono;
namespace qif = core::qif;
namespace validate = core::validate;

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    if (!ok) {
        ++failures;
        std::cerr << "FAILED: " << what << '\n';
    }
}

std::string crlf(std::initializer_list<const char*> lines)
{
    std::string out;
    for (const char* line : lines)
        out += std::string(line) + "\r\n";
    return out;
}

const std::string kFile = crlf({
    "!Type:Tag", "NVacation", "^",
    "!Type:Cat", "NGroceries", "E", "^", "NSalary", "I", "^", "NShopping", "E", "^",
    "!Option:AutoSwitch",
    "!Account", "NChecking", "TBank", "^", "NCard", "TCCard", "^", "NBrokerage", "TPort", "^",
    "N401k", "T401(k)/403(b)", "^", "NOld Savings", "TBank", "^",
    "!Clear:AutoSwitch",
    "!Type:Security", "NIndex Fund", "SIDX", "TMutual Fund", "^", "NIndex Fund Twin", "SIDX", "^",
    "NSweep", "SSWP", "^", "NOptions", "^",
    "!Option:AutoSwitch",
    "!Account", "NChecking", "TBank", "^",
    "!Type:Bank",
    "D1/ 1'24", "T1,000.00", "CX", "POpening Balance", "L[Checking]", "^",
    // A paycheck with two lines to the 401(k); the 401(k) has one combined line.
    "D1/ 5'24", "T2,000.00", "PEmployer", "L--Split--", "SSalary", "$2,500.00",
    "S[401k]", "EEmployee", "$-300.00", "S[401k]", "EMatch", "$-200.00", "^",
    "D1/10'24", "T-500.00", "PCard payment", "L[Card]", "^",
    "D1/12'24", "T-50.00", "PCorner Grocery", "LGroceries/Vacation", "^",
    "D1/12'24", "T-50.00", "PCorner Grocery", "LGroceries/Vacation", "^",
    // The other side of this one is missing.
    "D3/ 1'24", "T-25.00", "POld transfer", "L[Card]", "^",
    "!Account", "NCard", "TCCard", "^",
    "!Type:CCard",
    "D1/ 3'24", "T-80.00", "PStore", "LShopping", "^",
    "D1/10'24", "T500.00", "PPayment", "L[Checking]", "^",
    // Same day, payee and amount, but genuine: both reconciled, or different memos.
    "D1/20'24", "T-20.00", "CR", "PAirline", "LTravel", "^", "D1/20'24", "T-20.00", "CR", "PAirline", "LTravel", "^",
    "D1/21'24", "T-15.00", "PCafe", "MAlex", "LDining", "^", "D1/21'24", "T-15.00", "PCafe", "MSam", "LDining", "^",
    // A reconciliation that didn't balance.
    "D1/31'24", "T-0.50", "CR", "PBalance Adjustment", "^",
    "!Account", "NOld Savings", "TBank", "^",
    "!Type:Bank",
    "D3/ 1'22", "T100.00", "PDeposit", "LSalary", "^", "D4/ 1'22", "T-100.00", "PWithdrawal", "LShopping", "^",
    "!Account", "NBrokerage", "TInvst", "^",
    "!Type:Invst",
    "D2/ 1'24", "NCash", "T1,000.00", "L[Brokerage]", "^",
    "D2/ 2'24", "NBuy", "YIndex Fund", "I20 1/4", "Q40", "T815.00", "O5.00", "^",
    "D2/ 3'24", "NReinvDiv", "YIndex Fund", "I20", "Q.5", "T10.00", "^",
    "D2/ 4'24", "NStkSplit", "YIndex Fund", "Q20", "^",
    "D2/ 5'24", "NDiv", "YSweep", "T3.00", "^",
    "D2/ 6'24", "NShrsOut", "YSweep", "Q10", "^",
    "D2/ 7'24", "NExercise", "YOptions", "Q1", "T100.00", "^",
    "!Account", "N401k", "TInvst", "^",
    "!Type:Invst",
    "D1/ 5'24", "NXIn", "PEmployer", "L[Checking]", "T500.00", "$500.00", "^",
    "D1/ 6'24", "NShrsIn", "YIndex Fund", "^",
    "D1/ 7'24", "NShrsOut", "YIndex Fund", "Q-2", "^",
    "!Type:Prices", "\"IDX\",10.5,\" 2/ 4'24\"", "^", "\"IDX\",,\" 2/ 5'24\"", "^",
    "!Type:Memorized", "KP", "PCorner Grocery", "T-50.00", "LGroceries/Vacation", "^",
    // A split memorized payee, and one naming a category and tag deleted from Quicken.
    "KP", "PPaycheck", "T2,000.00", "SSalary", "EGross", "$2,500.00", "S[401k]", "$-500.00", "^",
    "KP", "POld Store", "T-10.00", "LRetired/Gone", "^",
});

// Checking 1,000 + 2,000 - 500 - 50 - 50 - 25. Card -80 + 500 - 40 - 30 - 0.50. Brokerage
// cash 1,000 - 815 + 3 + 100 plus 81 shares at 10.50 (40 bought, 0.5
// reinvested, split 2 for 1); the sweep fund is below zero, so worth
// nothing. The 401(k): 500 cash and 2 shares, since a ShrsOut of -2 adds.
const char* kReport = "Account Balances - As of 12/16/2026,,\n,,\n,Account,\"12/16/2026\nBalance\"\n,,\n"
                      ",Bank Accounts,\n,Checking,\"2,375.00\"\n,TOTAL Bank Accounts,\"2,375.00\"\n"
                      ",Credit Card Accounts,\n,Card,349.50\n"
                      ",Investment Accounts,\n,Brokerage,\"1,138.50\"\n,401k,521.00\n,OVERALL TOTAL,\"4,454.50\"\n";

// Tab-separated, as Quicken saves it. The sweep fund (below zero) and the
// option (no shares) aren't shown; cash is 1,000 - 815 + 3 + 100.
const char* kPortfolio =
    "Portfolio Value - As of 12/16/2026\r\n\r\n"
    "\tSecurity\tSymbol\tShares\tQuote/Price\test\tCost\xA0" "Basis\tGain/Loss\tBalance\t\r\n"
    "\tBrokerage\t\t\t\t\t\t\t\t\r\n"
    "\tIndex Fund\tIDX\t81.0000\t10.5000\t*\t815.00\t35.50\t850.50\t\r\n"
    "\t-Cash-\t\t\t\t\t288.00\t0.00\t288.00\t\r\n"
    "\tTOTAL Brokerage\t\t\t\t\t1,103.00*\t*\t1,138.50\t\r\n"
    "\t401k\t\t\t\t\t\t\t\t\r\n"
    "\tIndex Fund\tIDX\t2.0000\t10.5000\t*\t0.00\t21.00\t21.00\t\r\n"
    "\t-Cash-\t\t\t\t\t500.00\t0.00\t500.00\t\r\n"
    "\tTOTAL 401k\t\t\t\t\t500.00\t21.00\t521.00\t\r\n"
    "\t*Placeholder Entries for missing data are used in these calculations. Show me.\t\t\t\t\t\t\t\t\r\n";

void testSha256()
{
    check(core::sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 empty");
    check(core::sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc");
    check(core::sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")
              == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
          "sha256 two blocks");
    check(core::sha256Hex(std::string(1000, 'a')).starts_with("41edece42d63e8d9bf515a9ba6932e1c"), "sha256 1000 bytes");
}

void testCsv()
{
    const auto rows = validate::readCsv("a,\"b,\"\"c\"\"\nd\"\r\ne,f\n");
    check(rows.size() == 2 && rows[0].size() == 2 && rows[0][1] == "b,\"c\"\nd" && rows[1][1] == "f",
          "CSV with quotes, commas and a line break in a cell");
    const auto report = validate::readBalanceReport(kReport);
    check(report.asOf == 2026y / December / 16, "report date");
    check(report.accounts.size() == 4 && report.accounts[0].first == "Checking" && report.accounts[0].second == 237500,
          "report accounts, without headings or totals");
    for (const std::string value : {"12..50", "", "12/16/2026"}) {
        try {
            (void)validate::readBalanceReport(std::string(kReport) + ",Damaged," + value + "\n");
            check(false, "invalid account amount accepted: " + value);
        } catch (const std::runtime_error& e) {
            check(std::string(e.what()).find("unreadable amount") != std::string::npos,
                  "invalid account amount identified");
        }
    }
}

void testImport()
{
    const qif::File file = qif::parse(kFile);
    check(file.problems.empty(), "the made-up file reads cleanly");

    core::Database db(":memory:");
    core::Ledger ledger(db);
    const core::ImportResult result = core::importQif(ledger, file, "test.qif", core::sha256Hex(kFile));
    check(db.queryInt("SELECT logging FROM session_state") == 1, "edit history is on after an import");
    check(db.queryInt("SELECT count(*) FROM change_log") == 0, "the import itself isn't in the edit history");

    check(result.accounts == 5 && result.securities == 4 && result.transactions == 25, "records imported");
    check(result.closedAccounts == 1 && db.queryInt("SELECT closed FROM account WHERE name = 'Old Savings'") == 1,
          "an account empty and quiet for a year before the newest transaction is marked closed");
    check(db.queryInt("SELECT count(*) FROM account WHERE closed = 1") == 1,
          "accounts with money in them or recent activity stay open");
    check(db.queryInt("SELECT count(*) FROM account WHERE tax_treatment = 'tax_deferred'") == 1
              && db.queryInt("SELECT tax_treatment = 'tax_deferred' FROM account WHERE name = '401k'") == 1,
          "Quicken's 401(k)/403(b) type is a retirement account");
    check(result.transferPairs == 3 && result.combinedTransfers == 1, "transfers paired, one combined line split");
    check(result.selfTransfers == 2, "opening balance and investment cash are transfers within one account");
    const auto review = [&](const char* kind) {
        const auto found = result.review.find(kind);
        return found == result.review.end() ? 0 : found->second;
    };
    check(review("unpaired_transfer") == 1, "the transfer without a partner is listed");
    check(review("possible_duplicate") == 1,
          "only the repeated grocery purchase is listed, not reconciled repeats or ones with different memos");
    check(review("blank_price") == 1, "the blank price is listed");
    check(review("balance_adjustment") == 1,
          "the balance adjustment is listed, but not opening balances or the brokerage's first cash");
    check(review("duplicate_symbol") == 1, "the shared symbol is listed");
    check(review("missing_quantity") == 1, "the ShrsIn without shares is listed");
    check(review("negative_holding") == 1, "the sweep fund below zero is listed");
    check(review("negative_quantity") == 1, "the negative share quantity is listed");

    // Memorized payees link to categories, accounts and tags by id, without amounts.
    check(db.queryInt("SELECT count(*) FROM memorized_payee") == 3, "the memorized payees are imported");
    check(db.queryInt("SELECT count(*) FROM memorized_line l JOIN memorized_payee p ON p.id = l.memorized_id "
                      "JOIN category c ON c.id = l.category_id JOIN memorized_line_tag t ON t.line_id = l.id "
                      "JOIN tag g ON g.id = t.tag_id WHERE p.payee = 'Corner Grocery' AND c.name = 'Groceries' "
                      "AND g.name = 'Vacation'") == 1,
          "a memorized payee's category and tag are linked by id");
    check(db.queryInt("SELECT count(*) FROM memorized_line l JOIN memorized_payee p ON p.id = l.memorized_id "
                      "WHERE p.payee = 'Paycheck' AND ((l.seq = 1 AND l.memo = 'Gross' AND l.category_id IS NOT NULL) "
                      "OR (l.seq = 2 AND l.transfer_account_id = (SELECT id FROM account WHERE name = '401k')))") == 2,
          "a split memorized payee keeps each line, with transfers linked to the account");
    // Autofill recalls an imported memorized payee that has no transactions:
    // its lines without amounts, and nothing for a category deleted from
    // Quicken. One with transactions recalls the latest of them.
    const auto checking = db.queryInt("SELECT id FROM account WHERE name = 'Checking'");
    const auto paycheck = core::recallPayee(db, checking, "paycheck");
    check(paycheck && paycheck->lines.size() == 2 && paycheck->lines[0].memo == "Gross" && paycheck->lines[0].category
              && paycheck->lines[1].transfer == db.queryInt("SELECT id FROM account WHERE name = '401k'"),
          "an imported split memorized payee is recalled, line by line");
    const auto oldStore = core::recallPayee(db, checking, "Old Store");
    check(oldStore && oldStore->lines.size() == 1 && !oldStore->lines[0].category && !oldStore->lines[0].transfer,
          "a memorized payee's deleted category is recalled as none");
    const auto corner = core::recallPayee(db, checking, "Corner Grocery");
    check(corner && corner->lines.size() == 1
              && corner->lines[0].category == db.queryInt("SELECT id FROM category WHERE name = 'Groceries'"),
          "a payee with transactions recalls the latest");
    check(review("memorized_link_missing") == 2, "a memorized category and tag that no longer exist are listed");
    check(db.queryInt("SELECT count(*) FROM category WHERE name IN ('Retired', 'Gone')")
              + db.queryInt("SELECT count(*) FROM tag WHERE name = 'Gone'") == 0,
          "they aren't recreated");
    check(db.queryInt("SELECT count(*) FROM memorized_line l JOIN memorized_payee p ON p.id = l.memorized_id "
                      "WHERE p.payee = 'Old Store' AND l.category_id IS NULL") == 1,
          "the payee is kept with that part empty");
    check(db.queryInt("SELECT count(*) FROM price p JOIN security s ON s.id = p.security_id "
                      "WHERE s.name = 'Index Fund Twin'") == 1,
          "a security whose symbol is shared still gets its prices");
    check(db.queryInt("SELECT count(*) FROM split_tag") == 2, "tags on lines");
    check(db.queryInt("SELECT count(*) FROM txn WHERE void = 0 AND cleared = 2") == 4, "cleared status");
    check(db.queryInt("SELECT ratio_new * 10 / ratio_old FROM invest WHERE action = 'StkSplit'") == 20,
          "stock split ratio 2 for 1");
    check(db.queryInt("SELECT count(*) FROM split WHERE txn_id = (SELECT txn_id FROM invest i JOIN txn t "
                      "ON t.id = i.txn_id WHERE action = 'XIn')") == 2,
          "the combined 401(k) line became two");
    check(db.queryInt("SELECT count(*) FROM change_log") == 0, "no edit history for the import");
    check(db.queryInt("SELECT logging FROM session_state") == 1, "edit history back on afterwards");

    const core::Date asOf = 2026y / December / 16;
    check(core::accountBalance(db, 1, asOf) == 237500, "checking balance");
    check(core::accountBalance(db, 3, asOf) == 113850, "brokerage balance: cash plus market value");
    {
        bool same = true;
        for (const auto& [account, balance] : core::accountBalances(db, asOf))
            same = same && balance == core::accountBalance(db, account, asOf);
        check(same, "every account's balance in one pass equals each one alone");
    }

    check(validate::sourceIdentity(db, kFile).passed, "same QIF bytes");
    check(!validate::sourceIdentity(db, "different").passed, "different export");
    for (const auto* mutation : {
             "UPDATE txn SET payee = 'Other', date = '2000-01-01' WHERE id = 1",
             "UPDATE split SET category_id = NULL WHERE category_id IS NOT NULL",
             "DELETE FROM split_tag",
             "UPDATE txn SET source_id = (SELECT source_id FROM txn WHERE id = 1) WHERE id = 2",
             "UPDATE split SET amount = amount + 1 WHERE txn_id IN (SELECT txn_id FROM invest)",
             "UPDATE txn SET num = '999' WHERE id = 1",
             "UPDATE txn SET cleared = (cleared + 1) % 3 WHERE id = 1",
             "UPDATE invest SET commission = commission + 1 WHERE action = 'Buy'",
             "UPDATE invest SET price = price + 1 WHERE price IS NOT NULL",
             "UPDATE invest SET ratio_new = 3, ratio_old = 1 WHERE action = 'StkSplit'"}) {
        db.exec("SAVEPOINT altered");
        db.exec(mutation);
        check(!validate::everyRecord(db, file).passed, mutation);
        db.exec("ROLLBACK TO altered; RELEASE altered");
    }

    // The validator's three checks pass...
    check(validate::everyRecord(db, file).passed, "every record accounted for");
    check(validate::rulesHold(ledger).passed, "rules hold");
    const auto balances = validate::balancesMatch(db, validate::readBalanceReport(kReport));
    check(balances.passed, "balances match the report");
    for (const std::string& detail : balances.details)
        std::cerr << "  " << detail << '\n';

    // ...and fail when something is off.
    std::string wrong = kReport;
    wrong.replace(wrong.find("349.50"), 6, "351.00");
    const auto off = validate::balancesMatch(db, validate::readBalanceReport(wrong));
    check(!off.passed && off.details.size() == 1 && off.details[0].starts_with("Card:"), "a wrong balance is caught");
    // The Portfolio Value report: shares and cash per account.
    const auto portfolio = validate::readPortfolioReport(kPortfolio);
    check(portfolio.asOf == 2026y / December / 16 && portfolio.accounts.size() == 2
              && portfolio.accounts[0].holdings.size() == 1 && portfolio.accounts[0].holdings[0].shares == 81000000
              && portfolio.accounts[0].cashCents == 28800,
          "Portfolio Value report read");
    const auto holdings = validate::holdingsMatch(db, portfolio);
    check(holdings.passed, "shares and cash match the Portfolio Value report");
    for (const std::string& detail : holdings.details)
        std::cerr << "  " << detail << '\n';
    std::string fewer = kPortfolio;
    fewer.replace(fewer.find("81.0000"), 7, "80.0000");
    check(!validate::holdingsMatch(db, validate::readPortfolioReport(fewer)).passed, "a wrong share count is caught");

    // Repeat the import in a fresh ledger. The original reports and review
    // counts must still agree, regardless of the export filename.
    core::Database fresh(":memory:");
    core::Ledger second(fresh);
    const auto repeated = core::importQif(second, qif::parse(kFile), "fresh.qif", core::sha256Hex(kFile));
    check(repeated.review == result.review && repeated.transactions == result.transactions
          && repeated.transferPairs == result.transferPairs, "repeatable review and transfer counts");
    check(validate::everyRecord(fresh, file).passed && validate::rulesHold(second).passed
          && validate::balancesMatch(fresh, validate::readBalanceReport(kReport)).passed
          && validate::holdingsMatch(fresh, portfolio).passed, "fresh import passes both original reports");

    db.exec("DELETE FROM price WHERE security_id = 1");
    check(!validate::everyRecord(db, file).passed, "a missing price is caught");

    // Importing again into a database with accounts is refused.
    bool refused = false;
    try {
        core::importQif(ledger, file, "test.qif", "x");
    } catch (const std::runtime_error&) {
        refused = true;
    }
    check(refused, "a second import into the same database is refused");

    // Renaming and deleting, after the checks that need the import untouched.
    const auto groceries = db.queryInt("SELECT id FROM category WHERE name = 'Groceries'");
    ledger.write([&](core::Database& d) { d.prepare("UPDATE category SET name = 'Food' WHERE id = ?1").bind(1, groceries).run(); });
    check(db.queryInt("SELECT count(*) FROM memorized_line l JOIN category c ON c.id = l.category_id WHERE c.name = 'Food'") == 1,
          "renaming a category carries to the memorized payee that uses it");
    try {
        ledger.write([&](core::Database& d) {
            d.exec("DELETE FROM split_tag WHERE tag_id = (SELECT id FROM tag WHERE name = 'Vacation');"
                   "DELETE FROM tag WHERE name = 'Vacation'");
        });
        check(false, "deleting a tag a memorized payee uses is refused");
    } catch (const core::DatabaseError&) {
    }
}

} // namespace

// Market value with several securities, in two accounts sharing one:
// a security with no price at all comes first, one is priced from the
// price table, one from an older price (a newer one comes after the date),
// and one only from the price on its own transaction.
void testInvestmentValues()
{
    core::Database db(":memory:");
    core::Ledger ledger(db);
    ledger.write([](core::Database& file) {
        file.exec("INSERT INTO account(id,name,kind) VALUES (1,'A','investment'),(2,'B','investment');"
                  "INSERT INTO security(id,name) VALUES (1,'Unpriced'),(2,'Ten'),(3,'Twenty'),(4,'Five');"
                  "INSERT INTO price VALUES (2,'2024-01-01',10000000,'manual'),(3,'2023-06-01',20000000,'manual'),"
                  "                         (3,'2024-06-01',99000000,'manual');"
                  "INSERT INTO txn(id,account_id,date) VALUES (1,1,'2023-01-01'),(2,1,'2023-01-01'),(3,1,'2023-01-01'),"
                  "                                          (4,2,'2023-01-01'),(5,2,'2023-01-01');"
                  "INSERT INTO invest(txn_id,action,security_id,quantity,price) VALUES"
                  " (1,'ShrsIn',1,1000000,NULL),(2,'ShrsIn',2,1000000,NULL),(3,'ShrsIn',3,2000000,NULL),"
                  " (4,'ShrsIn',2,3000000,NULL),(5,'ShrsIn',4,1000000,5000000);");
    });
    const core::Date asOf = 2024y / January / 1;
    check(core::accountBalance(db, 1, asOf) == 5000, "A: $0 + $10 + 2 x $20");
    check(core::accountBalance(db, 2, asOf) == 3500, "B: 3 x $10 + $5");
    const auto all = core::accountBalances(db, asOf);
    check(all.at(1) == 5000 && all.at(2) == 3500, "every account's balance in one pass");
}

// Splits round to the nearest millionth of a share with halves away from
// zero, the same for negative holdings, and refuse to overflow.
void testShareArithmetic()
{
    core::Database db(":memory:");
    core::Ledger ledger(db);
    ledger.write([](core::Database& file) {
        file.exec("INSERT INTO account(id,name,kind) VALUES (1,'A','investment');"
                  "INSERT INTO security(id,name) VALUES (1,'Up'),(2,'Down'),(3,'Huge');"
                  "INSERT INTO txn(id,account_id,date) VALUES (1,1,'2023-01-01'),(2,1,'2023-01-01'),(3,1,'2023-01-01'),"
                  "  (4,1,'2023-02-01'),(5,1,'2023-02-01');"
                  "INSERT INTO invest(txn_id,action,security_id,quantity) VALUES (1,'ShrsIn',1,3),(2,'ShrsIn',2,-3),"
                  "  (3,'ShrsIn',3,9000000000000000000);"
                  "INSERT INTO invest(txn_id,action,security_id,ratio_new,ratio_old) VALUES"
                  "  (4,'StkSplit',1,1,2),(5,'StkSplit',2,1,2);");
    });
    const auto held = core::holdings(db, 1, 2024y / January / 1);
    check(held.at(1) == 2, "3 millionths after a 1-for-2 split: 1.5 rounds to 2");
    check(held.at(2) == -2, "-3 millionths after a 1-for-2 split: -1.5 rounds to -2");
    ledger.write([](core::Database& file) {
        file.exec("INSERT INTO txn(id,account_id,date) VALUES (6,1,'2023-03-01');"
                  "INSERT INTO invest(txn_id,action,security_id,ratio_new,ratio_old) VALUES (6,'StkSplit',3,2,1);");
    });
    bool refused = false;
    try {
        (void)core::holdings(db, 1, 2024y / January / 1);
    } catch (const std::overflow_error&) {
        refused = true;
    }
    check(refused, "a split past the largest share count is refused, not wrapped");
}

// An import, successful or not, leaves the connection's cache size as it was.
void testCacheRestored()
{
    const qif::File file = qif::parse(kFile);
    core::Database db(":memory:");
    core::Ledger ledger(db);
    db.exec("PRAGMA cache_size = -12345");
    core::importQif(ledger, file, "test.qif", core::sha256Hex(kFile));
    check(db.queryInt("PRAGMA cache_size") == -12345, "cache size restored after an import");
    bool threw = false;
    try {
        core::importQif(ledger, file, "test.qif", core::sha256Hex(kFile)); // The same accounts again.
    } catch (const std::exception&) {
        threw = true;
    }
    check(threw, "importing into a file that already holds the accounts fails");
    check(db.queryInt("PRAGMA cache_size") == -12345, "cache size restored after a failed import");
}

// Purchases alike in all but their tag are different purchases; the same
// with the same tag are listed as possible duplicates.
void testDuplicatesByTag()
{
    const std::string bytes = crlf({
        "!Type:Tag", "NAlpha", "^", "NBeta", "^",
        "!Type:Cat", "NHome", "E", "^",
        "!Account", "NChecking", "TBank", "^",
        "!Type:Bank",
        "D1/ 2'24", "T-30.00", "PHardware", "LHome/Alpha", "^",
        "D1/ 2'24", "T-30.00", "PHardware", "LHome/Beta", "^",
        "D1/ 3'24", "T-40.00", "PHardware", "LHome/Alpha", "^",
        "D1/ 3'24", "T-40.00", "PHardware", "LHome/Alpha", "^",
    });
    core::Database db(":memory:");
    core::Ledger ledger(db);
    const auto result = core::importQif(ledger, qif::parse(bytes), "tags.qif", core::sha256Hex(bytes));
    const auto found = result.review.find("possible_duplicate");
    check(found != result.review.end() && found->second == 1, "a different tag makes a purchase distinct");
}

void testImportBoundaries()
{
    // A valid six-place quantity whose ratio overflows a 64-bit cross product.
    const auto bytes = crlf({"!Type:Security", "NFund", "SFND", "^", "!Account", "NBroker", "TInvst",
                             "^", "!Type:Invst", "D2/4'24", "NStkSplit", "YFund", "Q1000000.000001", "^"});
    const auto file = qif::parse(bytes);
    core::Database db(":memory:");
    core::Ledger ledger(db);
    core::importQif(ledger, file, "split.qif", core::sha256Hex(bytes));
    check(validate::everyRecord(db, file).passed, "large valid split ratio");
    ledger.write([](core::Database& d) { d.exec("UPDATE invest SET ratio_new=ratio_new+1"); });
    check(!validate::everyRecord(db, file).passed, "one-unit error in large split ratio");

    // Individual lines are legal, but the combined transfer is INT64_MIN.
    // Its partner cannot be represented, even though the overall total is zero.
    std::string transfers = crlf({"!Option:AutoSwitch", "!Account", "NA", "TBank", "^", "NB", "TBank", "^",
                                  "!Clear:AutoSwitch", "!Account", "NA", "TBank", "^", "!Type:Bank", "D1/1'24", "T0"});
    for (int i = 0; i < 9223; ++i)
        transfers += "S[B]\r\n$-10000000000000.00\r\n";
    transfers += "S[B]\r\n$-3720368547758.08\r\n";
    for (int i = 0; i < 9223; ++i)
        transfers += "SOther\r\n$10000000000000.00\r\n";
    transfers += "SOther\r\n$3720368547758.08\r\n^\r\n";
    core::Database other(":memory:");
    core::Ledger second(other);
    try {
        core::importQif(second, qif::parse(transfers), "extreme.qif", core::sha256Hex(transfers));
        check(false, "unrepresentable combined transfer accepted");
    } catch (const std::overflow_error&) {
        check(other.queryInt("SELECT count(*) FROM account") == 0, "failed combined transfer rolls back");
    }
}

// Every row of every table, as text: the whole ledger, for comparing two
// imports. The import's own time and file name are left out.
std::string ledgerContents(core::Database& db)
{
    std::string out;
    std::vector<std::string> tables;
    for (core::Statement t = db.prepare("SELECT name FROM sqlite_schema WHERE type = 'table' "
                                        "AND name NOT LIKE 'sqlite_%' ORDER BY name");
         t.step();)
        tables.push_back(t.text(0));
    for (const auto& table : tables) {
        std::string columns;
        int count = 0;
        core::Statement c = db.prepare("SELECT name FROM pragma_table_info(?1) ORDER BY cid");
        c.bind(1, table);
        while (c.step()) {
            if (table == "import_file" && (c.text(0) == "imported_at" || c.text(0) == "name"))
                continue;
            if (table == "ledger_identity" && c.text(0) == "uuid")
                continue; // Every ledger gets its own.
            columns += (count++ ? ", " : "") + ("quote(\"" + c.text(0) + "\")");
        }
        if (count == 0)
            continue;
        out += "## " + table + "\n";
        std::string order; // Every column, so rows come out in one fixed order.
        for (int i = 1; i <= count; ++i)
            order += (i > 1 ? ", " : "") + std::to_string(i);
        for (core::Statement r = db.prepare("SELECT " + columns + " FROM \"" + table + "\" ORDER BY " + order);
             r.step();) {
            for (int i = 0; i < count; ++i)
                out += r.text(i) + '|';
            out += '\n';
        }
    }
    return out;
}

// Phase 2's "same result": importing the same export again, under another
// file name, gives the same ledger, row for row, in every table.
void testRepeatable()
{
    const qif::File file = qif::parse(kFile);
    core::Database first(":memory:"), second(":memory:");
    core::Ledger one(first), two(second);
    core::importQif(one, file, "first.qif", core::sha256Hex(kFile));
    core::importQif(two, qif::parse(kFile), "renamed export.qif", core::sha256Hex(kFile));
    const auto a = ledgerContents(first), b = ledgerContents(second);
    check(a.size() > 1000 && a == b, "a repeat import gives the same ledger, row for row");
    check(a.find("## txn\n") != std::string::npos && a.find("## split\n") != std::string::npos
              && a.find("## review\n") != std::string::npos,
          "the comparison covers transactions, lines and the review list");
    two.write([](core::Database& db) { db.exec("UPDATE split SET memo = 'changed' WHERE id = (SELECT max(id) FROM split)"); });
    check(ledgerContents(second) != a, "the comparison notices a single changed memo");
}

// The phase 3b steps 1-3 review, phase 2: six cases where the import
// checks passed what was wrong, or failed what was right. A false failure
// matters as much as a missed one: the import dialog won't save a ledger
// whose checks fail.
void testValidationFindings()
{
    const auto imported = [](const std::string& bytes, core::Database& db) {
        core::Ledger ledger(db);
        core::importQif(ledger, qif::parse(bytes), "case.qif", core::sha256Hex(bytes));
    };

    // Two securities share a ticker, so QIF gives each the prices under it;
    // the second one's missing price is caught.
    {
        const auto bytes = crlf({"!Type:Security", "NFund", "SFND", "^", "NFund Twin", "SFND", "^",
                                 "!Type:Prices", "\"FND\",10.5,\" 2/ 4'24\"", "^"});
        core::Database db(":memory:");
        imported(bytes, db);
        check(validate::everyRecord(db, qif::parse(bytes)).passed, "a shared ticker's price, on both securities");
        db.exec("DELETE FROM price WHERE security_id = (SELECT id FROM security WHERE name = 'Fund Twin')");
        check(!validate::everyRecord(db, qif::parse(bytes)).passed,
              "a missing price for the second security sharing a ticker is caught");
    }
    // A quote revised later the same day: the last one is the price.
    {
        const auto bytes = crlf({"!Type:Security", "NFund", "SFND", "^", "!Type:Prices",
                                 "\"FND\",10.5,\" 2/ 4'24\"", "^", "\"FND\",10.75,\" 2/ 4'24\"", "^"});
        core::Database db(":memory:");
        imported(bytes, db);
        check(db.queryInt("SELECT price FROM price") == 10750000, "a revised quote keeps the latest price");
        check(validate::everyRecord(db, qif::parse(bytes)).passed, "and the check accepts it");
        db.exec("UPDATE price SET price = 10500000");
        check(!validate::everyRecord(db, qif::parse(bytes)).passed, "but not the earlier one in its place");
    }
    // A quote for a symbol no security has goes on the review list, and the
    // import passes; one quietly dropped doesn't.
    {
        const auto bytes = crlf({"!Type:Security", "NFund", "SFND", "^", "!Type:Prices",
                                 "\"FND\",10.5,\" 2/ 4'24\"", "^", "\"GONE\",3.25,\" 2/ 4'24\"", "^"});
        core::Database db(":memory:");
        imported(bytes, db);
        check(db.queryInt("SELECT count(*) FROM review WHERE kind = 'unknown_price_symbol'") == 1,
              "a quote for an unknown symbol is on the review list");
        check(validate::everyRecord(db, qif::parse(bytes)).passed, "and the import passes");
        db.exec("DELETE FROM review WHERE kind = 'unknown_price_symbol'");
        check(!validate::everyRecord(db, qif::parse(bytes)).passed, "but not without the review item");
    }
    // A balance with no account name, or a holding's value with no shares,
    // would leave something out of the check: the report is refused.
    const auto rejected = [](const std::function<void()>& read) {
        try {
            read();
        } catch (const std::runtime_error&) {
            return true;
        }
        return false;
    };
    check(rejected([] { (void)validate::readBalanceReport(std::string(kReport) + ",,500.00\n"); }),
          "a balance report row with an amount and no account name is refused");
    std::string noShares = kPortfolio;
    noShares.insert(noShares.find("\t-Cash-\t"), "\tOther Fund\tOTH\t\t10.0000\t*\t500.00\t0.00\t500.00\t\r\n");
    check(rejected([&] { (void)validate::readPortfolioReport(noShares); }),
          "a portfolio row with a value and no shares is refused");
    // The original text of a record, changed after the import, is caught.
    {
        const qif::File file = qif::parse(kFile);
        core::Database db(":memory:");
        imported(kFile, db);
        check(validate::everyRecord(db, file).passed, "the source records as imported");
        db.exec("UPDATE source_line SET text = text || 'x' WHERE id = (SELECT max(id) FROM source_line)");
        check(!validate::everyRecord(db, file).passed, "a source record changed after the import is caught");
        db.exec("UPDATE source_line SET text = substr(text, 1, length(text) - 1) WHERE id = (SELECT max(id) FROM source_line)");
        db.exec("UPDATE source_line SET line = line + 1 WHERE id = (SELECT max(id) FROM source_line)");
        check(!validate::everyRecord(db, file).passed, "and so is one moved to another line");
    }
}

// Dates in each list are in file order, which need not be chronological.
std::string payments(std::initializer_list<int> sends, std::initializer_list<int> receipts)
{
    std::string bytes = crlf({"!Option:AutoSwitch", "!Account", "NChecking", "TBank", "^", "NVisa", "TCCard", "^",
                              "!Clear:AutoSwitch", "!Account", "NChecking", "TBank", "^", "!Type:Bank"});
    const auto add = [&](int day, const char* fields) {
        const year_month_day date{sys_days{2024y/January/1} + days{day - 1}};
        bytes += "D" + std::to_string(unsigned(date.month())) + "/" + std::to_string(unsigned(date.day())) + "'24\r\n" + fields;
    };
    for (int day : sends)
        add(day, "T-500.00\r\nCR\r\nPCard Co\r\nL[Visa]\r\n^\r\n");
    bytes += crlf({"!Account", "NVisa", "TCCard", "^", "!Type:CCard"});
    for (int day : receipts)
        add(day, "T500.00\r\nCR\r\nPThank you\r\nL[Checking]\r\n^\r\n");
    return bytes;
}

void testTransferDates()
{
    const auto verify = [](const std::string& bytes, int pairs, int different, int left, const std::string& label,
                           auto inspect) {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        const auto file = qif::parse(bytes);
        const auto result = core::importQif(ledger, file, "dates.qif", core::sha256Hex(bytes));
        check(file.problems.empty() && validate::everyRecord(db, file).passed, label + " source");
        const auto rules = validate::rulesHold(ledger);
        check(rules.passed, label + " rules");
        check(result.transferPairs == pairs, label + " pairs");
        check(db.queryInt("SELECT count(*) FROM review WHERE kind='transfer_date_differs'") == different, label + " notices");
        check(db.queryInt("SELECT count(*) FROM review WHERE kind='unpaired_transfer'") == left, label + " leftovers");
        const auto expected = "Transfer pairs with different dates " + std::to_string(different);
        check(std::find(rules.summary.begin(), rules.summary.end(), expected) != rules.summary.end(), label + " validator");
        const auto notes = std::count_if(rules.details.begin(), rules.details.end(), [](const std::string& line) {
            return line.starts_with("transfer_date_differs") || line.starts_with("unpaired_transfer");
        });
        check(notes == different + left, label + " validator details list each pair and leftover");
        inspect(db);
    };
    const auto reconciled = [](core::Database& db) {
        check(!db.queryInt("SELECT count(*) FROM txn WHERE cleared<>2"), "both reconciled flags kept");
    };
    for (int gap : {1, 4, 5, 10}) {
        verify(payments({31 + gap}, {31}), 1, 1, 0, "gap " + std::to_string(gap), [&](core::Database& db) {
            reconciled(db);
            check(db.queryInt("SELECT count(*) FROM review WHERE kind='transfer_date_differs' AND detail LIKE '%Visa%' "
                              "AND detail LIKE '%Checking%' AND detail LIKE '%" + std::to_string(gap) + " day%'") == 1,
                  "notice gives accounts and gap");
        });
    }
    verify(payments({1}, {12}), 0, 0, 2, "outside", [](core::Database& db) {
        check(db.queryInt("SELECT count(*) FROM review WHERE detail LIKE '%2024-01-12%' AND detail LIKE '%11 days%'") == 1,
              "too far gives date and distance");
    });
    verify(payments({4}, {3,5}), 0, 0, 3, "tie", [](core::Database& db) {
        check(db.queryInt("SELECT count(*) FROM review WHERE detail LIKE '%equally close%'") == 3, "tie explained on both sides");
    });
    verify(payments({2,1}, {2,3}), 2, 1, 0, "exact first", [](core::Database& db) {
        check(db.queryInt("SELECT count(*) FROM split s JOIN split p ON s.partner_id=p.id JOIN txn t ON t.id=s.txn_id "
                          "JOIN txn u ON u.id=p.txn_id WHERE t.date=u.date AND t.date='2024-01-02'") == 2, "exact wins");
    });
    verify(payments({15,2,9}, {10,3}), 2, 2, 1, "odd", [](core::Database& db) {
        check(db.queryInt("SELECT count(*) FROM split s JOIN txn t ON s.txn_id=t.id WHERE partner_id IS NULL "
                          "AND t.date='2024-01-15'") == 1, "leave the farthest send");
    });
    verify(payments({22,1,8,15}, {10,3,24,17}), 4, 4, 0, "weekly", reconciled);
    // A four-day lag is closer to the following week's debit. A local
    // nearest-neighbor choice would shift every payment by one week.
    verify(payments({22,1,8,15}, {12,26,5,19}), 4, 4, 0, "weekly overlap", [](core::Database& db) {
        check(db.queryInt("SELECT count(*) FROM split s JOIN split p ON s.partner_id=p.id JOIN txn t ON t.id=s.txn_id "
                          "JOIN txn u ON u.id=p.txn_id WHERE julianday(u.date)-julianday(t.date)=4") == 4,
              "weekly payments stay in order");
    });
    verify(payments({1,1}, {2,2}), 0, 0, 4, "repeated dates ambiguous", reconciled);
    const auto monthly = payments({1,32,61,92,122,153,183,214,245,275,306,336},
                                  {4,35,64,95,125,156,186,217,248,278,309,339});
    std::string first;
    for (int run : {1,2}) {
        verify(monthly, 12, 12, 0, "monthly", [&](core::Database& db) {
            check(db.queryInt("SELECT count(*) FROM split s JOIN split p ON s.partner_id=p.id JOIN txn t ON t.id=s.txn_id "
                              "JOIN txn u ON u.id=p.txn_id WHERE julianday(u.date)-julianday(t.date)=3") == 12, "monthly gaps");
            if (run == 1)
                first = ledgerContents(db);
            else
                check(first == ledgerContents(db), "dated pairs and reviews repeat row for row");
        });
    }
    auto odd = payments({1}, {3});
    odd.replace(odd.find("T500.00"), 7, "T125.00");
    verify(odd, 0, 0, 2, "wrong amount", [](core::Database& db) {
        check(db.queryInt("SELECT count(*) FROM review WHERE detail LIKE '%2024-01-03%' AND detail LIKE '%125.00%'") == 1,
              "nearest return amount and date");
    });
    verify(payments({2}, {}) + crlf({"D1/3'24","T50","L[Missing]","^"}), 0, 0, 1, "missing", [](core::Database& db) {
        check(db.queryInt("SELECT count(*) FROM review WHERE detail LIKE '%no transfer back%'") == 1, "no return");
        check(db.queryInt("SELECT count(*) FROM review WHERE kind='unknown_account' AND detail LIKE '%Missing%not in the file%'") == 1,
              "missing account explained");
    });
    auto combined = kFile;
    combined.replace(combined.find("D1/ 5'24\r\nNXIn"), 8, "D1/ 7'24");
    verify(combined, 3, 2, 1, "combined", [](core::Database& db) {
        const auto id = db.queryInt("SELECT id FROM account WHERE name='401k'");
        check(core::cashBalance(db, id, 2024y/January/6) == 0 && core::cashBalance(db, id, 2024y/January/7) == 50000,
              "investment receipt keeps date and amount");
        check(validate::balancesMatch(db, validate::readBalanceReport(kReport)).passed, "dated combined balances");
        check(validate::holdingsMatch(db, validate::readPortfolioReport(kPortfolio)).passed, "dated combined portfolio");
        const auto held = core::holdings(db, id, 2024y/January/7);
        check(held.size() == 1 && held.begin()->second == 2000000, "XIn preserves existing shares");
        check(!db.queryInt("SELECT count(*) FROM split s JOIN txn t ON t.id=s.txn_id WHERE s.transfer_account_id=t.account_id "
                           "AND s.partner_id IS NOT NULL"), "self transfers excluded");
    });
    auto three = combined;
    three.replace(three.find("$-200.00"), 8, "$-150.00\r\nS[401k]\r\n$-50.00");
    verify(three, 4, 3, 1, "three contributions", [](core::Database& db) {
        check(db.queryInt("SELECT count(*) FROM split s JOIN invest i ON s.txn_id=i.txn_id "
                          "WHERE i.action='XIn' AND s.partner_id IS NOT NULL") == 3, "all three receipt pieces paired");
    });
    combined.insert(combined.find("!Type:Prices"), crlf({"D1/ 6'24","NXIn","L[Checking]","T500.00","$500.00","^"}));
    verify(combined, 1, 0, 5, "two combined candidates", [](core::Database&) {});
}

int main()
{
    try {
        testSha256();
        testCsv();
        testImport();
        testImportBoundaries();
        testRepeatable();
        testTransferDates();
        testInvestmentValues();
        testShareArithmetic();
        testCacheRestored();
        testDuplicatesByTag();
        testValidationFindings();
    } catch (const std::exception& error) {
        std::cerr << "FAILED with exception: " << error.what() << '\n';
        return 1;
    }
    if (failures == 0)
        std::cout << "All import tests passed\n";
    return failures == 0 ? 0 : 1;
}

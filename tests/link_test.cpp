// SPDX-License-Identifier: GPL-3.0-or-later
// Linking feed accounts: choices, refusals, undo, new and ignored accounts,
// and suggestions, on made-up data.
#include "core/balances.h"
#include "core/database.h"
#include "core/feed.h"
#include "core/history.h"
#include "core/ledger.h"
#include "core/schema.h"
#include "core/simplefin.h"
#include "core/sql_files.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>

using namespace std::chrono;
using core::LinkChoice;

namespace {
int failures = 0;
#define CHECK(condition) \
    do { if (!(condition)) { std::cerr << __FILE__ << ':' << __LINE__ << ": " #condition "\n"; ++failures; } } while (false)

const core::Date today = 2026y / March / 31;
const core::Date reach = 2026y / January / 2; // Today's 90-day reach

template <typename F>
std::string refusal(F&& action)
{
    try {
        action();
    } catch (const std::invalid_argument& error) {
        return error.what();
    }
    return {};
}

LinkChoice existing(const char* id, std::int64_t account) { return {id, id, LinkChoice::Kind::Existing, account, {}}; }
LinkChoice fresh(const char* id, const char* name = "") { return {id, id, LinkChoice::Kind::New, 0, name}; }
LinkChoice ignore(const char* id) { return {id, id, LinkChoice::Kind::Ignore, 0, {}}; }
LinkChoice skip(const char* id) { return {id, id, LinkChoice::Kind::Skip, 0, {}}; }

void entry(core::Database& db, int account, const char* date, int cents)
{
    db.exec("INSERT INTO txn(account_id,date,payee) VALUES (" + std::to_string(account) + ",'" + date + "','x');"
            "INSERT INTO split(txn_id,seq,amount) VALUES (last_insert_rowid(),0," + std::to_string(cents) + ")");
}

// The connections the tests download through.
void connections(core::Database& db)
{
    db.exec("INSERT INTO feed_connection (id, kind, credential_name, created, name) VALUES "
            "('simplefin','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z','SimpleFIN'),"
            "('other','simplefin','Hasten/SimpleFIN/other','2026-01-01T00:00:00Z','Other'),"
            "('simplefin:test','simplefin','Hasten/SimpleFIN/t','2026-01-01T00:00:00Z','Test'),"
            "('simplefin:1111-aaaa','simplefin','Hasten/SimpleFIN/1','2026-01-01T00:00:00Z','First'),"
            "('simplefin:2222-bbbb','simplefin','Hasten/SimpleFIN/2','2026-01-01T00:00:00Z','Second')");
}
} // namespace

int main()
{
    CHECK(core::lastFourDigits("Checking x1234") == "1234");
    CHECK(core::lastFourDigits("Visa 4111 1111 1111 5678") == "5678");
    CHECK(core::lastFourDigits("Savings (...0042)") == "0042");
    CHECK(core::lastFourDigits("Account 123") == "");
    CHECK(core::lastFourDigits("12345 Plan") == "2345");
    CHECK(core::lastFourDigits("") == "");
    CHECK(core::suggestedFeedAccountName("Lyman HSA (7321)") == "Lyman HSA");
    CHECK(core::suggestedFeedAccountName("Checking - 1234") == "Checking");
    CHECK(core::suggestedFeedAccountName("Checking *1234") == "Checking");
    CHECK(core::suggestedFeedAccountName("Checking:1234") == "Checking");
    CHECK(core::suggestedFeedAccountName("Checking – 1234") == "Checking");
    CHECK(core::suggestedFeedAccountName("Checking — 1234") == "Checking");
    CHECK(core::suggestedFeedAccountName("Checking #2024") == "Checking");
    CHECK(core::suggestedFeedAccountName("Everyday Checking x1234") == "Everyday Checking");
    CHECK(core::suggestedFeedAccountName("Everyday Checking x2024") == "Everyday Checking");
    CHECK(core::suggestedFeedAccountName("Everyday Checking 2024") == "Everyday Checking 2024");
    CHECK(core::suggestedFeedAccountName("Everyday Checking 1888") == "Everyday Checking");
    CHECK(core::suggestedFeedAccountName("Everyday Checking 2200") == "Everyday Checking");
    CHECK(core::suggestedFeedAccountName("Everyday Checking 1234") == "Everyday Checking");
    CHECK(core::suggestedFeedAccountName("Retirement Fund – 2055") == "Retirement Fund – 2055");
    CHECK(core::suggestedFeedAccountName("Retirement Plan - 2040") == "Retirement Plan - 2040");
    CHECK(core::suggestedFeedAccountName("Retirement Fund - 1234") == "Retirement Fund");
    // The target-date exception recognizes exactly the whole words "fund" and "plan".
    CHECK(core::suggestedFeedAccountName("Pension Fund - 2040") == "Pension Fund - 2040");
    CHECK(core::suggestedFeedAccountName("Fundamental Portfolio - 2040") == "Fundamental Portfolio");
    CHECK(core::suggestedFeedAccountName("Personal Brokerage 5678") == "Personal Brokerage");
    CHECK(core::suggestedFeedAccountName("Home Value Asset 9012") == "Home Value Asset");
    CHECK(core::suggestedFeedAccountName("Plan 2026") == "Plan 2026");
    CHECK(core::suggestedFeedAccountName("Christmas Savings 2026") == "Christmas Savings 2026");
    CHECK(core::suggestedFeedAccountName("Fox 1234") == "Fox 1234");
    CHECK(core::suggestedFeedAccountName("#1234") == "#1234");
    CHECK(core::suggestedFeedAccountName("(7321)") == "(7321)");
    CHECK(core::suggestedFeedAccountName("Everyday Checking") == "Everyday Checking");
    CHECK(core::suggestedFeedAccountKind("Daily Checking") == "bank");
    CHECK(core::suggestedFeedAccountKind("Travel Wallet") == "cash");
    CHECK(core::suggestedFeedAccountKind("Rewards Visa") == "credit_card");
    CHECK(core::suggestedFeedAccountKind("Home Value Asset") == "asset");
    CHECK(core::suggestedFeedAccountKind("Home Value") == "asset");
    CHECK(core::suggestedFeedAccountKind("Home Equity") == "asset");
    CHECK(core::suggestedFeedAccountKind("Mortgage Loan") == "liability");
    CHECK(core::suggestedFeedAccountKind("Line of Credit") == "liability");
    CHECK(core::suggestedFeedAccountKind("Personal Brokerage") == "investment");
    CHECK(core::suggestedFeedAccountKind("529 Plan") == "investment");
    CHECK(core::suggestedFeedAccountKind("Rainy Day") == "bank");
    CHECK(core::suggestedFeedAccountTaxTreatment("Family HSA") == "tax_free");
    CHECK(core::suggestedFeedAccountTaxTreatment("Roth IRA") == "tax_free");
    CHECK(core::suggestedFeedAccountTaxTreatment("Traditional IRA") == "tax_deferred");
    CHECK(core::suggestedFeedAccountTaxTreatment("401(k)") == "tax_deferred");
    CHECK(core::suggestedFeedAccountTaxTreatment("Brokerage") == "taxable");
    CHECK(core::suggestedFeedAccountTaxTreatment("529 Plan") == "tax_free");

    // Linking.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Savings','bank'),(3,'Brokerage','investment')");
        entry(db, 1, "2026-03-20", -500);
        entry(db, 1, "2026-03-25", -700);

        const auto logged = db.queryInt("SELECT count(*) FROM change_log");
        CHECK(core::linkFeedAccounts(ledger, "simplefin", {skip("a"), skip("b")}, today, reach) == 0);
        CHECK(db.queryInt("SELECT count(*) FROM change_log") == logged && db.queryInt("SELECT count(*) FROM feed_link") == 0);

        const auto groups = db.queryInt("SELECT group_id FROM session_state");
        CHECK(core::linkFeedAccounts(ledger, "simplefin",
                                     {existing("a", 1), existing("b", 2), fresh("c", "Rewards Credit Card"), fresh("d"), skip("e")}, today, reach) == 4);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link") == 4);
        CHECK(db.queryInt("SELECT group_id FROM session_state") == groups + 1); // One write
        auto start = [&](const char* id) {
            auto q = db.prepare("SELECT start_date FROM feed_link WHERE external_account_id = ?1");
            q.bind(1, id);
            return q.step() ? q.text(0) : std::string("?");
        };
        CHECK(start("a") == "2026-01-02"); // The day after the newest transaction
        CHECK(start("b") == "2026-01-02" && start("c") == "2026-01-02"); // None: as far back as the reach
        CHECK(db.queryInt("SELECT count(*) FROM account WHERE name='Rewards Credit Card' AND kind='credit_card'") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM account WHERE name='d' AND kind='bank'") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE external_account_id='e'") == 0);
        CHECK(core::linkedExternalIds(db, "simplefin").size() == 4 && core::linkedAccountIds(db, "simplefin").count(1) == 1);
        CHECK(core::linkedAccountIds(db, "other").empty());

        // The same account can be fed by another provider.
        CHECK(core::linkFeedAccounts(ledger, "other", {existing("z", 1)}, today, reach) == 1);

        // Undo takes back the links and the new accounts together; redo puts them back.
        auto next = core::nextUndo(db);
        CHECK(next && next->description.find("linked") == 0);
        core::undo(ledger); // The other provider's link
        next = core::nextUndo(db);
        CHECK(next && next->description == "linked 4 feed accounts");
        core::undo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link") == 0 && db.queryInt("SELECT count(*) FROM account") == 3);
        core::redo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link") == 4 && db.queryInt("SELECT count(*) FROM account") == 5);
        CHECK(ledger.violations().empty());
    }

    // Refusals say why and leave nothing behind, new accounts included.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Savings','bank')");
        core::linkFeedAccounts(ledger, "simplefin", {existing("a", 1)}, today, reach);
        const auto before = db.queryInt("SELECT count(*) FROM change_log");
        const auto refused = [&](std::vector<LinkChoice> choices) {
            const auto message = refusal([&] { core::linkFeedAccounts(ledger, "simplefin", choices, today, reach); });
            CHECK(!message.empty());
            CHECK(db.queryInt("SELECT count(*) FROM feed_link") == 1 && db.queryInt("SELECT count(*) FROM account") == 2);
            CHECK(db.queryInt("SELECT count(*) FROM change_log") == before);
            return message;
        };
        // Linking the same Hasten account twice, in one go or after the fact.
        auto message = refused({existing("b", 2), existing("c", 2)});
        CHECK(message.find("Savings") != std::string::npos && message.find("only one") != std::string::npos);
        message = refused({fresh("n", "New one"), existing("b", 1)});
        CHECK(message.find("Checking") != std::string::npos && message.find("already takes a feed account") != std::string::npos);
        CHECK(refused({fresh("n", "New one"), existing("a", 2)}).find("already linked") != std::string::npos);
        CHECK(refused({existing("b", 2), existing("b", 1)}).find("twice") != std::string::npos);
        CHECK(refused({existing("b", 99)}).find("no longer exists") != std::string::npos);
        CHECK(refused({fresh("n", "savings")}).find("already exists") != std::string::npos); // Ignoring case
        CHECK(refused({fresh("n", "Same"), fresh("m", "SAME")}).find("already exists") != std::string::npos);
        CHECK(!refused({{"", "x", LinkChoice::Kind::New, 0, "X"}}).empty());
        CHECK(!refused({{"n", "", LinkChoice::Kind::New, 0, ""}}).empty());
    }

    // Defaults for the start date.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'A','bank'),(2,'B','bank'),(3,'C','bank'),(4,'D','bank'),(5,'E','bank')");
        entry(db, 1, "2025-06-01", 1); // Before the reach: the reach wins
        entry(db, 2, "2026-04-15", 1); // A future scheduled entry is ignored
        entry(db, 3, "2026-03-28", 1); // Cleared entries are still candidates for overlap
        db.exec("UPDATE txn SET cleared=1 WHERE account_id=3");
        entry(db, 4, "2026-03-29", 1);
        db.exec("UPDATE txn SET cleared=2 WHERE account_id=4");
        entry(db, 5, "2026-03-29", 1);
        db.exec("UPDATE txn SET cleared=2 WHERE account_id=5; INSERT INTO reconciliation(account_id,statement_date,ending_balance) VALUES(5,'2026-03-15',0)");
        CHECK(core::defaultStartDate(db, 1, today, reach) == "2026-01-02");
        CHECK(core::defaultStartDate(db, 2, today, reach) == "2026-01-02");
        CHECK(core::defaultStartDate(db, 3, today, reach) == "2026-01-02");
        CHECK(core::defaultStartDate(db, 4, today, reach) == "2026-03-30");
        CHECK(core::defaultStartDate(db, 5, today, reach) == "2026-03-16");
    }

    // A restrictive link is recoverable without any cached download. Its gap
    // survives a restart, moves the next request back, and stores downloaded items.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("hasten-recovery-test-" + std::to_string(steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        const std::string path = (dir / "restart.hasten").string();
        {
            core::Database db(path);
            core::Ledger ledger(db);
            connections(db);
            db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Everyday','bank'),(2,'Long History','bank')");
            core::linkFeedAccounts(ledger, "simplefin", {existing("gap", 1)}, today, reach);
            core::linkFeedAccounts(ledger, "simplefin", {existing("long", 2)}, today, reach);
            db.exec("UPDATE feed_link SET start_date='2026-03-31' WHERE external_account_id='gap'");
        }
        {
            core::Database db(path); // Fresh handle; no download batch survived the restart.
            core::Ledger ledger(db);
            CHECK(core::linkStartDate(db, "simplefin", "gap") == std::optional<std::string>{"2026-03-31"});
            const auto recovery = core::feedLinksNeedingRecovery(db, "simplefin", today, reach);
            CHECK(recovery.size() == 1 && recovery[0].defaultStartDate == "2026-01-02");
            auto requests = core::feedRequests(db, today);
            const auto request = std::find_if(requests.begin(), requests.end(), [](const auto& item) {
                return item.connection.id == "simplefin";
            });
            CHECK(request != requests.end() && request->first == 2026y / January / 2);
            core::includeEarlierFeedItems(ledger, "simplefin", "gap", 2026y / March / 1, reach);
            CHECK(core::feedLinksNeedingRecovery(db, "simplefin", today, reach).size() == 1);
            requests = core::feedRequests(db, today);
            const auto recoveredRequest = std::find_if(requests.begin(), requests.end(), [](const auto& item) {
                return item.connection.id == "simplefin";
            });
            CHECK(recoveredRequest != requests.end() && recoveredRequest->first <= 2026y / March / 1);
            core::FeedBatch batch{"simplefin", {{"gap", "Everyday", {{"old", "2026-03-01", core::Money::fromCents(-700), "Market", ""}}}}};
            const auto marchEnd = sys_days{2026y / March / 31};
            CHECK(core::storeDownload(db, batch, marchEnd).added == 1);
            CHECK(db.queryInt("SELECT count(*) FROM feed_item WHERE provider_txn_id='old'") == 1);
        }
        fs::remove_all(dir);
    }

    // New accounts: neither linked nor ignored, whatever the provider.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank')");
        const std::vector<std::string> ids{"a", "b", "c", "b", "", "d"};
        CHECK(core::newFeedAccounts(db, "simplefin", ids) == (std::vector<std::string>{"a", "b", "c", "d"}));
        CHECK(core::newFeedAccounts(db, "simplefin", {}).empty());
        const auto groups = db.queryInt("SELECT group_id FROM session_state");
        CHECK(core::linkFeedAccounts(ledger, "simplefin", {existing("a", 1), ignore("b"), skip("c")}, today, reach) == 1);
        CHECK(db.queryInt("SELECT group_id FROM session_state") == groups + 1);
        CHECK(core::newFeedAccounts(db, "simplefin", ids) == (std::vector<std::string>{"c", "d"})); // Skip leaves it new
        CHECK(core::newFeedAccounts(db, "other", ids).size() == 4); // Other providers have their own
        CHECK(core::ignoredExternalIds(db, "simplefin") == std::set<std::string>{"b"});
        auto step = core::nextUndo(db);
        CHECK(step && step->description == "linked feed account");
        core::undo(ledger);
        CHECK(core::newFeedAccounts(db, "simplefin", ids).size() == 4 && core::ignoredExternalIds(db, "simplefin").empty());
        core::redo(ledger);
        CHECK(core::ignoredExternalIds(db, "simplefin").size() == 1);

        // Only ignoring: one undoable step of its own.
        CHECK(core::linkFeedAccounts(ledger, "simplefin", {ignore("c"), ignore("d")}, today, reach) == 0);
        step = core::nextUndo(db);
        CHECK(step && step->description == "ignored 2 feed accounts");
        CHECK(core::newFeedAccounts(db, "simplefin", ids).empty());
        core::undo(ledger);
        CHECK(core::newFeedAccounts(db, "simplefin", ids) == (std::vector<std::string>{"c", "d"}));
        core::redo(ledger);
        CHECK(core::newFeedAccounts(db, "simplefin", ids).empty());
        // Ignoring one already ignored changes nothing.
        CHECK(core::linkFeedAccounts(ledger, "simplefin", {ignore("c")}, today, reach) == 0);

        // Linking an ignored account removes its ignore in the same step; undo restores both.
        db.exec("INSERT INTO account(id,name,kind) VALUES (2,'Savings','bank')");
        CHECK(core::linkFeedAccounts(ledger, "simplefin", {existing("c", 2)}, today, reach) == 1);
        CHECK(core::ignoredExternalIds(db, "simplefin") == (std::set<std::string>{"b", "d"}));
        CHECK(core::linkedExternalIds(db, "simplefin").count("c") == 1);
        core::undo(ledger);
        CHECK(core::ignoredExternalIds(db, "simplefin").count("c") == 1 && core::linkedExternalIds(db, "simplefin").count("c") == 0);
        core::redo(ledger);
        CHECK(core::ignoredExternalIds(db, "simplefin").count("c") == 0 && core::linkedExternalIds(db, "simplefin").count("c") == 1);
        // A refused change leaves ignores as they were, too.
        CHECK(!refusal([&] { core::linkFeedAccounts(ledger, "simplefin", {existing("d", 2)}, today, reach); }).empty());
        CHECK(core::ignoredExternalIds(db, "simplefin").count("d") == 1);
        CHECK(ledger.violations().empty());
        // Empty keys are refused by the table.
        bool refused = false;
        try { db.exec("INSERT INTO feed_account_ignore VALUES ('', 'x')"); } catch (const core::DatabaseError&) { refused = true; }
        CHECK(refused);
    }

    // Upgrading a version-7 file keeps its data and adds the table, after a backup.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("hasten-link-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        const std::string path = (dir / "seven.hasten").string();
        {
            core::Database db(path);
            for (std::size_t i = 0; i < 7; ++i)
                db.exec(core::sql::kMigrations[i].text);
            db.exec("PRAGMA user_version=7");
            db.exec("PRAGMA application_id=" + std::to_string(0x4873746e));
            db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank');"
                    "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES ('simplefin','a',1,'2026-01-01')");
        }
        {
            core::Database db(path);
            core::Ledger ledger(db);
            CHECK(db.queryInt("PRAGMA user_version") == core::kSchemaVersion && core::kSchemaVersion >= 8);
            CHECK(db.queryInt("SELECT count(*) FROM feed_link") == 1 && db.queryInt("SELECT count(*) FROM feed_account_ignore") == 0);
            CHECK(fs::exists(path + ".before-upgrade-7"));
            CHECK(db.queryInt("SELECT count(*) FROM pragma_table_info('feed_connection')") == 6 && db.queryInt("SELECT count(*) FROM feed_connection") == 0);
            connections(db);
            CHECK(core::linkFeedAccounts(ledger, "simplefin", {ignore("z")}, today, reach) == 0);
            CHECK(db.queryInt("SELECT count(*) FROM change_log WHERE table_name='feed_account_ignore'") == 1);
        }
        fs::remove_all(dir);
    }

    // Suggestions: evidence in order, never a guess between equals.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Everyday Checking','bank'),(2,'Reserve','bank'),(3,'Example Bank Savings 4242','bank'),"
                "(4,'Old','bank'),(5,'Brokerage','investment')");
        db.exec("UPDATE account SET closed = 1 WHERE id = 4");
        entry(db, 1, "2026-03-10", -1250);
        entry(db, 1, "2026-03-12", -999);
        entry(db, 1, "2026-03-20", 250000);
        entry(db, 2, "2026-03-11", -1250); // One of the amounts only
        core::FeedAccount feed{"f", "Checking 9999",
                               {{"1", "2026-03-11", core::Money::fromCents(-1250), "a", ""}, // a day off
                                {"2", "2026-03-12", core::Money::fromCents(-999), "b", ""},
                                {"3", "2026-03-18", core::Money::fromCents(-1), "c", ""}},
                               "Some Bank", core::Money::fromCents(5), "2026-03-31"};
        auto s = core::suggestLink(db, "simplefin", feed, today);
        CHECK(s && s->accountId == 1 && std::find(s->reasons.begin(), s->reasons.end(), "2 recent amounts match") != s->reasons.end());

        // An amount is used once: two items with one entry is one match.
        core::FeedAccount repeated{"g", "Plain", {{"1", "2026-03-10", core::Money::fromCents(-1250), "", ""}, {"2", "2026-03-10", core::Money::fromCents(-1250), "", ""}}};
        CHECK(!core::suggestLink(db, "simplefin", repeated, today)); // One match is not enough

        // Last four plus institution, with no transactions to go on.
        core::FeedAccount saving{"s", "Savings x4242", {}, "Example Bank, N.A.", std::nullopt, ""};
        s = core::suggestLink(db, "simplefin", saving, today);
        CHECK(s && s->accountId == 3 && s->reasons.size() == 2);
        // An exact suffix is strong evidence even without other clues.
        saving.institution = "Other";
        CHECK(core::suggestLink(db, "simplefin", saving, today)->accountId == 3);
        saving.institution = "Example Bank";
        saving.name = "Savings";
        CHECK(core::suggestLink(db, "simplefin", saving, today)->accountId == 3);
        // The bank balance is compared on its own date.
        saving.balance = core::Money::fromCents(0);
        saving.balanceDate = "2026-03-30";
        s = core::suggestLink(db, "simplefin", saving, today);
        CHECK(s && s->accountId == 3);
        saving.balance = core::Money::fromCents(1);
        CHECK(core::suggestLink(db, "simplefin", saving, today)->accountId == 3);
        // A better name and institution match remains ahead of a weaker suffix duplicate.
        db.exec("INSERT INTO account(id,name,kind) VALUES (6,'Example Bank Savings 4242 copy','bank')");
        saving = {"s", "Savings x4242", {}, "Example Bank", std::nullopt, ""};
        CHECK(core::suggestLink(db, "simplefin", saving, today)->accountId == 3);
        // Linked accounts are not offered again for the same provider.
        db.exec("DELETE FROM account WHERE id = 6");
        core::linkFeedAccounts(ledger, "simplefin", {existing("q", 3)}, today, reach);
        CHECK(!core::suggestLink(db, "simplefin", saving, today));
        CHECK(core::suggestLink(db, "other", saving, today));
        // Malformed provider dates don't crash it.
        saving.balanceDate = "garbage";
        saving.items.push_back({"1", "nope", core::Money::fromCents(1), "", ""});
        (void)core::suggestLink(db, "other", saving, today);
    }

    // Account kind and suffix must dominate incidental balance and amount matches.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind,tax_treatment) VALUES "
                "(1,'Spouse Pre-tax IRA','investment','tax_deferred'),"
                "(2,'Partner HSA (1234)','investment','tax_free'),"
                "(3,'Joint Checking','bank','taxable'),"
                "(4,'Joint Brokerage','investment','taxable'),"
                "(5,'Everyday Checking','bank','taxable'),"
                "(6,'Savings (9999)','bank','taxable'),"
                "(7,'Cedar Grove Checking','bank','taxable')");
        entry(db, 1, "2026-03-20", 5000);
        entry(db, 2, "2026-03-20", 5000); // The IRA's matching balance must not beat the HSA suffix.
        entry(db, 3, "2026-03-10", -1250);
        entry(db, 3, "2026-03-12", -999); // Amount overlap must not make Checking a brokerage.
        entry(db, 5, "2026-03-10", -200);
        entry(db, 5, "2026-03-12", -300);

        core::FeedAccount hsa{"hsa", "Health Savings Account (1234)", {}, "Fidelity", core::Money::fromCents(5000), "2026-03-31"};
        auto suggestion = core::suggestLink(db, "simplefin", hsa, today);
        CHECK(suggestion && suggestion->accountId == 2);

        core::FeedAccount brokerage{"brokerage", "Joint Brokerage (5678)",
            {{"a", "2026-03-10", core::Money::fromCents(-1250), "", ""},
             {"b", "2026-03-12", core::Money::fromCents(-999), "", ""}}};
        suggestion = core::suggestLink(db, "simplefin", brokerage, today);
        CHECK(suggestion && suggestion->accountId == 4);

        core::FeedAccount investment{"investment", "Retirement Brokerage",
            {{"a", "2026-03-10", core::Money::fromCents(-200), "", ""},
             {"b", "2026-03-12", core::Money::fromCents(-300), "", ""}}};
        CHECK(!core::suggestLink(db, "simplefin", investment, today));

        core::FeedAccount suffix{"suffix", "Checking (9999)",
            {{"a", "2026-03-10", core::Money::fromCents(-200), "", ""},
             {"b", "2026-03-12", core::Money::fromCents(-300), "", ""}}};
        suggestion = core::suggestLink(db, "simplefin", suffix, today);
        CHECK(suggestion && suggestion->accountId == 6);

        core::FeedAccount sameName{"same", "Everyday Checking x1111", {}};
        suggestion = core::suggestLink(db, "simplefin", sameName, today);
        CHECK(suggestion && suggestion->accountId == 5);

        core::FeedAccount typo{"typo", "Cedar Groves Checking", {}};
        suggestion = core::suggestLink(db, "simplefin", typo, today);
        CHECK(suggestion && suggestion->accountId == 7);
    }

    // Weak amount-only candidates stay uncertain even after clearer rows claim accounts.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES "
                "(1,'Checking (1111)','bank'),(2,'Reserve (2222)','bank'),(3,'Fund (3333)','bank')");
        entry(db, 2, "2026-03-10", -100);
        entry(db, 3, "2026-03-10", -100);
        core::FeedAccount ambiguous{"ambiguous", "Savings", {{"x", "2026-03-10", core::Money::fromCents(-100), "", ""}}};
        auto one = core::suggestLinks(db, "simplefin", {ambiguous}, today);
        CHECK(one.size() == 1 && !one[0].accountId);

        core::FeedAccount checking{"checking", "Checking (1111)", {}};
        core::FeedAccount savings{"savings", "Reserve (2222)", {}};
        const auto all = core::suggestLinks(db, "simplefin", {ambiguous, checking, savings}, today);
        CHECK(all.size() == 3 && !all[0].accountId && all[1].accountId == 1 && all[2].accountId == 2);
        CHECK(std::find(all[0].reasons.begin(), all[0].reasons.end(), "only remaining compatible account") == all[0].reasons.end());
    }

    // Kind words must beat generic words, and bank terms override credit-union wording.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES "
                "(1,'Individual Checking','bank'),(2,'Individual Roth IRA','investment'),"
                "(3,'Credit Union Share Savings','bank'),(4,'Credit Card Account','credit_card'),"
                "(5,'Federal Credit Union Checking','bank'),(6,'Credit Union Share Draft','bank'),"
                "(7,'Premier Money Market','bank')");
        entry(db, 1, "2026-03-10", 500);
        entry(db, 2, "2026-03-10", 500); // A matching IRA balance must not beat the checking account.
        entry(db, 3, "2026-03-10", 600);
        entry(db, 4, "2026-03-10", 600); // Credit Union must not turn a savings account into a card.
        const std::vector<std::pair<std::string, std::int64_t>> bankNames{
            {"Individual Checking", 1}, {"Credit Union Share Savings", 3},
            {"Federal Credit Union Checking", 5}, {"Credit Union Share Draft", 6},
            {"Premier Money Market", 7}};
        for (const auto& [name, id] : bankNames) {
            core::FeedAccount feed{"kind", name, {}, {}, std::nullopt, {}};
            if (id == 1) feed.balance = core::Money::fromCents(500);
            if (id == 3) feed.balance = core::Money::fromCents(600);
            const auto suggestion = core::suggestLink(db, "simplefin", feed, today);
            CHECK(suggestion && suggestion->accountId == id);
        }
    }

    // Equal suffix and name evidence remains ambiguous.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES "
                "(1,'Savings (7777) A','bank'),(2,'Savings (7777) B','bank')");
        core::FeedAccount feed{"tie", "Savings (7777)", {}};
        const auto result = core::suggestLinks(db, "simplefin", {feed}, today);
        CHECK(result.size() == 1 && !result[0].accountId);
        CHECK(std::find(result[0].reasons.begin(), result[0].reasons.end(), "two candidates") != result[0].reasons.end());
    }

    // Education 529 suggestions stay within the subtype and use the last four.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind,tax_treatment) VALUES "
                "(1,'Northstar 529 College Plan (1111)','investment','tax_free'),"
                "(2,'Northstar 529 College Plan (2222)','investment','tax_free'),"
                "(3,'Northstar Roth IRA (2222)','investment','tax_free')");
        core::FeedAccount plan{"edu", "Northstar Education Savings 529 (2222)", {}};
        const auto suggestion = core::suggestLink(db, "simplefin", plan, today);
        CHECK(suggestion && suggestion->accountId == 2);
    }

    // Recent amounts, balance and institution alone are never enough to suggest a link.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Example Checking','bank')");
        entry(db, 1, "2026-03-10", -200);
        core::FeedAccount institution{"institution", "Mystery", {}, "Example", std::nullopt, {}};
        core::FeedAccount balance{"balance", "Mystery", {}, {}, core::Money::fromCents(-200), "2026-03-31"};
        core::FeedAccount amounts{"amounts", "Mystery", {{"x", "2026-03-10", core::Money::fromCents(-200), "", ""}}};
        CHECK(!core::suggestLink(db, "simplefin", institution, today));
        CHECK(!core::suggestLink(db, "simplefin", balance, today));
        CHECK(!core::suggestLink(db, "simplefin", amounts, today));
    }

    // Unknown kinds require the account suffix; name or amount evidence alone is not enough.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind,description) VALUES (1,'Everyday Acme Checking','bank','account ending 1234')");
        entry(db, 1, "2026-03-10", -200);
        core::FeedAccount unknownName{"unknown-name", "Everyday Acme", {}};
        const auto nameOnly = core::suggestLinks(db, "simplefin", {unknownName}, today);
        CHECK(nameOnly.size() == 1 && !nameOnly[0].accountId);
        core::FeedAccount unknown{"unknown", "Everyday Acme", {{"x", "2026-03-10", core::Money::fromCents(-200), "", ""}}};
        const auto undecided = core::suggestLinks(db, "simplefin", {unknown}, today);
        CHECK(undecided.size() == 1 && !undecided[0].accountId);
        CHECK(std::find(undecided[0].reasons.begin(), undecided[0].reasons.end(), "kind unknown") != undecided[0].reasons.end());
        unknown.name = "Everyday Acme 1234";
        const auto bySuffix = core::suggestLink(db, "simplefin", unknown, today);
        CHECK(bySuffix && bySuffix->accountId == 1);
    }

    // Storing a download, live or from saved answers, reports the new accounts.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'); INSERT INTO reconciliation(account_id,statement_date,ending_balance) VALUES(1,'2026-01-04',0)");
        const std::vector<std::string> saved{
            R"json({"accounts": [{"id": "a", "name": "A", "transactions": [{"id": "before", "posted": 1767398400, "amount": "-3.00", "description": "old"},{"id": "1", "posted": 1767571200, "amount": "-1.00", "description": "x"}]},
                                 {"id": "b", "name": "B", "transactions": [{"id": "2", "posted": 1767225600, "amount": "-2.00", "description": "y"}]}]})json",
            R"json({"accounts": [{"id": "a", "name": "A", "transactions": [{"id": "before", "posted": 1767398400, "amount": "-3.00", "description": "old"},{"id": "1", "posted": 1767571200, "amount": "-1.00", "description": "x"}]}]})json"};
        const auto batch = core::parseSimpleFinResponses(saved, "simplefin:test");
        CHECK(batch.provider == "simplefin:test" && batch.accounts.size() == 2 && batch.accounts[0].items.size() == 2);
        auto result = core::storeDownload(db, batch);
        CHECK(result.added == 0 && result.newAccounts == (std::vector<std::string>{"a", "b"})); // Nothing is stored for new accounts
        CHECK(db.queryInt("SELECT count(*) FROM feed_item") == 0);
        core::linkFeedAccounts(ledger, batch.provider, {existing("a", 1), ignore("b")}, today, reach);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE external_account_id='a' AND start_date='2026-01-05'") == 1);
        db.exec("UPDATE feed_link SET start_date = '2026-01-10'"); // Simulate an older, restrictive link.
        const auto marchEnd = sys_days{2026y / March / 31};
        result = core::storeDownload(db, batch, marchEnd); // The original linked start date excludes these items.
        CHECK(result.skippedByAccount.size() == 1 && result.skippedByAccount.at(1).count == 1 &&
              result.skippedByAccount.at(1).earliestDate == "2026-01-05");
        core::includeEarlierFeedItems(ledger, batch.provider, "a", 2026y / January / 5, reach);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE start_date='2026-01-05'") == 1);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE start_date='2026-01-10'") == 1);
        core::redo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE start_date='2026-01-05'") == 1);
        result = core::storeDownload(db, batch, marchEnd);
        CHECK(result.added == 1 && result.newAccounts.empty());
        result = core::storeDownload(db, batch, marchEnd); // Again: nothing twice
        CHECK(result.added == 0);
        // Storing never makes a transaction, and keeps the balance and the time (not in the history).
        CHECK(db.queryInt("SELECT count(*) FROM txn") == 0 && db.queryInt("SELECT count(*) FROM split") == 0);
        const auto logged = db.queryInt("SELECT count(*) FROM change_log");
        core::FeedBatch reported = batch;
        reported.accounts[0].balance = core::Money::fromCents(12345);
        reported.accounts[0].balanceDate = "2026-03-30";
        reported.accounts[1].balance = core::Money::fromCents(7); // Not linked: not kept
        reported.accounts[1].balanceDate = "2026-03-30";
        const auto noon = sys_days{2026y / March / 30} + hours{12} + minutes{34} + seconds{56};
        core::storeDownload(db, reported, noon);
        CHECK(db.queryInt("SELECT count(*) FROM feed_balance") == 1 &&
              db.queryInt("SELECT count(*) FROM feed_balance WHERE external_account_id='a' AND balance_date='2026-03-30' AND balance=12345") == 1);
        reported.accounts[0].balance = core::Money::fromCents(-1); // Same day, newer report
        core::storeDownload(db, reported, noon + hours{1});
        CHECK(db.queryInt("SELECT count(*) FROM feed_balance WHERE balance=-1") == 1 && db.queryInt("SELECT count(*) FROM feed_balance") == 1);
        reported.accounts[0].balanceDate = "2026-03-31"; // Another day: another row
        core::storeDownload(db, reported, noon + hours{2});
        CHECK(db.queryInt("SELECT count(*) FROM feed_balance") == 2);
        auto sync = db.prepare("SELECT last_download FROM feed_sync WHERE provider = 'simplefin:test'");
        CHECK(sync.step() && sync.text(0) == "2026-03-30T14:34:56Z");
        CHECK(db.queryInt("SELECT count(*) FROM feed_sync") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM change_log") == logged); // Downloaded data isn't a change to undo
        CHECK(db.queryInt("SELECT count(*) FROM txn") == 0);
        // A failure mid-store leaves the balance and the time as they were.
        core::FeedBatch broken = reported;
        broken.accounts[0].balance = core::Money::fromCents(999);
        broken.accounts[0].items[0].transactionId.clear();
        bool failed = false;
        try { core::storeDownload(db, broken, noon + hours{9}); } catch (const std::invalid_argument&) { failed = true; }
        CHECK(failed && db.queryInt("SELECT count(*) FROM feed_balance WHERE balance=999") == 0);
        auto again = db.prepare("SELECT last_download FROM feed_sync");
        CHECK(again.step() && again.text(0) == "2026-03-30T14:34:56Z");
        bool refused = false;
        try { core::parseSimpleFinResponses({saved[0], "{"}, "simplefin:test"); } catch (const core::FeedError&) { refused = true; }
        CHECK(refused);
    }

    // Two connections whose feed accounts reuse an external ID stay apart.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        connections(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Savings','bank')");
        const auto first = core::simpleFinConnectionId("1111-aaaa"), second = core::simpleFinConnectionId("2222-bbbb");
        CHECK(first == "simplefin:1111-aaaa");
        bool refused = false;
        try { core::simpleFinConnectionId("bad id"); } catch (const std::invalid_argument&) { refused = true; }
        CHECK(refused);
        const auto download = [&](const std::string& connection, int cents) {
            core::FeedAccount account{"same", "Account", {{"t1", "2026-03-30", core::Money::fromCents(cents), "d", "r"}}, "Bank", core::Money::fromCents(cents), "2026-03-30"};
            return core::FeedBatch{connection, {account}, {}};
        };
        CHECK(core::storeDownload(db, download(first, -1)).newAccounts.size() == 1);
        CHECK(core::storeDownload(db, download(second, -2)).newAccounts.size() == 1);
        CHECK(core::linkFeedAccounts(ledger, first, {existing("same", 1)}, today, reach) == 1);
        CHECK(core::newFeedAccounts(db, first, {"same"}).empty() && core::newFeedAccounts(db, second, {"same"}) == std::vector<std::string>{"same"});
        CHECK(core::linkFeedAccounts(ledger, second, {existing("same", 2)}, today, reach) == 1); // The same external ID, another account
        db.exec("UPDATE feed_link SET start_date = '2026-01-01'");
        CHECK(core::storeDownload(db, download(first, -1)).added == 1 && core::storeDownload(db, download(second, -2)).added == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item WHERE account_id = 1 AND provider = '" + first + "' AND amount = -1") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item WHERE account_id = 2 AND provider = '" + second + "' AND amount = -2") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_balance") == 2 && db.queryInt("SELECT count(*) FROM feed_sync") == 2);
        // Ignoring in one doesn't touch the other.
        db.exec("DELETE FROM feed_link WHERE provider = '" + second + "'");
        CHECK(core::linkFeedAccounts(ledger, second, {ignore("same")}, today, reach) == 0);
        CHECK(core::newFeedAccounts(db, second, {"same"}).empty() && core::linkedExternalIds(db, first).count("same") == 1);
        CHECK(core::ignoredExternalIds(db, first).empty());
    }

    // A download is whole or absent: a failure in the second window returns nothing.
    {
        int calls = 0;
        auto good = [&](const core::FetchWindow& w) {
            ++calls;
            return core::FeedBatch{"simplefin", {{"x", "X", {{std::to_string(calls), core::isoDate(w.first), core::Money::fromCents(calls), "d", "r"}}}}, {}};
        };
        const auto batch = core::fetchWindowed(2026y / January / 1, 2026y / March / 31, good);
        CHECK(calls == 2 && batch.accounts.size() == 1 && batch.accounts[0].items.size() == 2);
        int windows = 0;
        bool thrown = false;
        try {
            core::fetchWindowed(2026y / January / 1, 2026y / March / 31, [&](const core::FetchWindow& w) {
                if (++windows == 2)
                    throw core::FeedError("SimpleFIN couldn't be reached.");
                return good(w);
            });
        } catch (const core::FeedError&) {
            thrown = true;
        }
        CHECK(thrown);
        CHECK(core::fetchWindowed(2026y / March / 31, 2026y / January / 1, good).accounts.empty()); // Reversed: nothing to fetch
    }
    // Legacy targets keep working. Linking a new account stores its eligible
    // history, or rolls the entire operation back if the batch is bad.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z')");
        CHECK(core::latestFeedConnection(db)->credentialName == "Hasten/SimpleFIN");
        core::FeedBatch cache{"p", {{"x", "Checking", {
            {"1", "2026-01-01", core::Money::fromCents(1), "Early", "r"},
            {"2", "2026-01-02", core::Money::fromCents(2), "First", "r"},
            {"3", "2026-02-30", core::Money::fromCents(3), "Bad", "r"}
        }, "Bank", core::Money::fromCents(100), "2026-03-31"}}};
        const auto link = [&] { return core::linkFeedAccounts(ledger, "p", {fresh("x")}, today, reach, &cache); };
        CHECK(!refusal(link).empty());
        CHECK(db.queryInt("SELECT count(*) FROM account") == 0 && db.queryInt("SELECT count(*) FROM feed_item") == 0);
        cache.accounts.front().items.pop_back();
        CHECK(link() == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item") == 1 && db.queryInt("SELECT amount FROM feed_item") == 2);
        CHECK(db.queryInt("SELECT balance FROM feed_balance") == 100);
        CHECK(core::storeDownload(db, cache).added == 0);
    }
    // Two files share the OS credential namespace.
    {
        core::Database a(":memory:"), b(":memory:");
        core::Ledger home(a), work(b);
        std::map<std::string, std::string> store;
        const auto connect = [&](core::Ledger& ledger, const std::string& id, const std::string& url) {
            const auto connection = core::newFeedConnection(ledger.database(), "simplefin", id);
            store[connection.credentialName] = url;
            core::addFeedConnection(ledger, connection);
        };
        connect(home, "aaaa", "https://example.invalid/a");
        connect(work, "bbbb", "https://example.invalid/b");
        CHECK(store.at(core::latestFeedConnection(a)->credentialName) == "https://example.invalid/a");
        CHECK(store.at(core::latestFeedConnection(b)->credentialName) == "https://example.invalid/b");
    }
    // Connections: named, undoable, and the only providers a download or a link may use.
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank')");
        CHECK(!core::latestFeedConnection(db));
        const auto when = system_clock::time_point{} + hours{24 * 365 * 56}; // Some day in 2026
        const auto first = core::newFeedConnection(db, "simplefin", "1111-aaaa");
        CHECK(first.id == "simplefin:1111-aaaa" && first.credentialName == "Hasten/SimpleFIN/simplefin:1111-aaaa");
        core::addFeedConnection(ledger, first, when);
        const auto second = core::newFeedConnection(db, "simplefin", "2222-bbbb");
        CHECK(second.credentialName == "Hasten/SimpleFIN/simplefin:2222-bbbb");
        core::addFeedConnection(ledger, second, when + hours{1});
        const auto latest = core::latestFeedConnection(db);
        CHECK(latest && latest->id == second.id && latest->credentialName == second.credentialName);
        CHECK(db.queryInt("SELECT count(*) FROM change_log WHERE table_name = 'feed_connection'") == 2);
        core::undo(ledger); // The newest claim
        CHECK(db.queryInt("SELECT count(*) FROM feed_connection") == 1 && core::latestFeedConnection(db)->id == first.id);
        core::redo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_connection") == 2 && core::latestFeedConnection(db)->id == second.id);
        CHECK(refusal([&] { core::newFeedConnection(db, "other", "x"); }).size() > 0);

        // An unknown connection is refused, and nothing is stored.
        const core::FeedBatch stray{"simplefin:unknown", {{"a", "A", {{"1", "2026-03-30", core::Money::fromCents(-1), "d", "r"}}}}, {}};
        CHECK(!refusal([&] { core::storeDownload(db, stray); }).empty());
        CHECK(!refusal([&] { core::linkFeedAccounts(ledger, "simplefin:unknown", {existing("a", 1)}, today, reach); }).empty());
        CHECK(db.queryInt("SELECT count(*) FROM feed_sync") == 0 && db.queryInt("SELECT count(*) FROM feed_link") == 0
              && db.queryInt("SELECT count(*) FROM feed_account_ignore") == 0);
        CHECK(core::linkFeedAccounts(ledger, first.id, {existing("a", 1)}, today, reach) == 1);
    }
    if (failures == 0)
        std::cout << "links ok\n";
    return failures == 0 ? 0 : 1;
}

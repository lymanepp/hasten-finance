// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 1 of docs/PLAN.md. All expected values are calculated from the
// examples here, independently of the balance routines and the QIF reader.
#include "core/balances.h"
#include "core/ledger.h"
#include "core/schema.h"
#include "core/sql_files.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using core::Database;
using core::Ledger;
using namespace std::chrono;

void expect(bool ok, const std::string& message)
{
    if (!ok)
        throw std::runtime_error(message);
}

void write(Ledger& ledger, std::string_view sql)
{
    ledger.write([&](Database& db) { db.exec(sql); });
    expect(ledger.violations().empty(), "accepted write left a broken ledger rule");
}

void refuse(Ledger& ledger, std::string_view sql, std::string_view kind,
            Ledger::Mode mode = Ledger::Mode::Normal)
{
    try {
        ledger.write([&](Database& db) { db.exec(sql); }, mode);
    } catch (const core::RefusedChange& error) {
        for (const auto& violation : error.violations())
            if (violation.kind == kind)
                return;
        throw;
    }
    throw std::runtime_error("expected " + std::string(kind) + " for " + std::string(sql));
}

void paycheck(Ledger& ledger)
{
    // $4,000 gross, fifteen $10 deductions, two retirement contributions
    // ($200 and $100) and a $40 card payment. 19 lines, $3,510 deposited.
    write(ledger, R"(
        INSERT INTO account(id,name,kind) VALUES
            (1,'Checking','bank'),(2,'401k','investment'),(3,'Visa','credit_card');
        INSERT INTO txn(id,account_id,date,payee,cleared) VALUES
            (1,1,'2024-02-29','Payroll',2),(2,2,'2024-02-29','Contribution',0),
            (3,3,'2024-03-01','Payment',0);
        INSERT INTO split(id,txn_id,seq,amount) VALUES (1,1,1,400000);
        WITH RECURSIVE deductions(n) AS (VALUES(2) UNION ALL SELECT n+1 FROM deductions WHERE n<16)
        INSERT INTO split(id,txn_id,seq,amount) SELECT n,1,n,-1000 FROM deductions;
        INSERT INTO split(id,txn_id,seq,amount,transfer_account_id,partner_id) VALUES
            (17,1,17,-20000,2,20),(18,1,18,-10000,2,21),(19,1,19,-4000,3,22),
            (20,2,1,20000,1,17),(21,2,2,10000,1,18),(22,3,1,4000,1,19);
    )");
    auto& db = ledger.database();
    expect(db.queryInt("SELECT count(*) FROM split WHERE txn_id=1") == 19, "paycheck line count");
    expect(core::cashBalance(db, 1, 2024y/February/28) == 0, "future paycheck included");
    expect(core::cashBalance(db, 1, 2024y/February/29) == 351000, "incorrect net pay");
    expect(core::cashBalance(db, 2, 2024y/February/29) == 30000, "missing retirement contribution");
    expect(core::cashBalance(db, 3, 2024y/February/29) == 0, "partner posted early");
    expect(core::cashBalance(db, 3, 2024y/March/1) == 4000, "card payment missing");
}

void transfers(Ledger& ledger)
{
    paycheck(ledger);
    // Equal and opposite account totals alone cannot detect crossed partners.
    refuse(ledger, "UPDATE split SET partner_id=NULL WHERE id IN (17,18);"
                   "UPDATE split SET partner_id=38-id WHERE id IN (17,18)", "transfer_mismatch");
    try {
        ledger.write([](Database& db) { db.exec("UPDATE split SET partner_id=20 WHERE id=18"); });
        throw std::runtime_error("two contributions claimed the same partner");
    } catch (const core::DatabaseError& error) {
        expect(std::string_view(error.what()).find("split.partner_id") != std::string_view::npos, error.what());
    }
    refuse(ledger, "UPDATE split SET transfer_account_id=3 WHERE id=17", "transfer_mismatch");
    refuse(ledger, "DELETE FROM txn WHERE id=2", "unpaired_transfer");
    // Move one cent between the two contributions, preserving both totals.
    refuse(ledger, "UPDATE split SET amount=amount+CASE id WHEN 17 THEN 1 ELSE -1 END WHERE id IN (17,18)",
           "transfer_mismatch");
    write(ledger, R"(
        UPDATE split SET amount=-19999 WHERE id=17;
        UPDATE split SET amount=19999 WHERE id=20;
    )");
    auto& db = ledger.database();
    expect(core::cashBalance(db, 1, 2024y/March/1) == 351001, "checking after paired edit");
    expect(core::cashBalance(db, 2, 2024y/March/1) == 29999, "retirement after paired edit");
}

void rollback(Ledger& ledger, Ledger::Mode mode)
{
    paycheck(ledger);
    auto& db = ledger.database();
    const auto group = db.queryInt("SELECT group_id FROM session_state");
    const auto history = db.queryInt("SELECT count(*) FROM change_log");
    refuse(ledger, R"(
        UPDATE txn SET payee='Discarded' WHERE id=1;
        UPDATE split SET amount=0 WHERE id=1;
        DELETE FROM split WHERE id=20;
    )", "unpaired_transfer", mode);
    struct Interrupted {};
    try {
        ledger.write([](Database& file) {
            file.exec("DELETE FROM txn; DELETE FROM account");
            throw Interrupted{};
        }, mode);
    } catch (const Interrupted&) {
        // A caller failure must unwind the entire transaction too.
    }
    expect(db.queryInt("SELECT count(*) FROM change_log") == history, "failed edit left history");
    expect(db.queryInt("SELECT group_id FROM session_state") == group, "failed edit consumed group");
    expect(db.queryInt("SELECT logging AND indexing FROM session_state") == 1, "session flags lost");
    expect(db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'Payroll'") == 1,
           "old search term missing");
    expect(db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'Discarded'") == 0,
           "rolled back payee still searchable");
    expect(db.queryInt("SELECT count(*) FROM split WHERE partner_id IS NOT NULL") == 6, "lost partner");
    expect(core::cashBalance(db, 1, 2024y/March/1) == 351000, "partial edit persisted");
    write(ledger, "UPDATE txn SET payee='Restored' WHERE id=1");
    expect(db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'Restored'") == 1,
           "search stopped updating after rollback");
    expect(db.queryInt("SELECT count(*) FROM change_log") == history + 1, "logging stopped after rollback");
}

void history(Ledger& ledger)
{
    paycheck(ledger);
    write(ledger, R"(
        INSERT INTO reconciliation(account_id,statement_date,ending_balance) VALUES(1,'2024-02-29',351000);
        UPDATE txn SET memo='Correction' WHERE id=1;
        UPDATE split SET amount=400001 WHERE id=1;
    )");
    auto& db = ledger.database();
    expect(db.queryInt("SELECT ending_balance FROM reconciliation") == 351000, "statement rewritten");
    expect(core::cashBalance(db, 1, 2024y/February/29) == 351001, "reconciled edit not applied");
    expect(db.queryInt(R"(
        SELECT count(*) FROM change_log WHERE group_id=(SELECT group_id FROM session_state) AND (
          (table_name='reconciliation' AND action='insert' AND json_extract(after,'$.ending_balance')=351000)
          OR (table_name='txn' AND row_id=1 AND json_extract(before,'$.cleared')=2
              AND json_extract(after,'$.memo')='Correction')
          OR (table_name='split' AND row_id=1 AND json_extract(before,'$.amount')=400000
              AND json_extract(after,'$.amount')=400001))
    )") == 3, "one action must preserve all three history records together");
}

void portfolio(Ledger& ledger)
{
    write(ledger, R"(
        INSERT INTO account(id,name,kind) VALUES(1,'Broker','investment');
        INSERT INTO security(id,name) VALUES(1,'Fund');
        INSERT INTO txn(id,account_id,date) VALUES
          (1,1,'2023-01-01'),(2,1,'2023-01-02'),(3,1,'2023-12-31'),
          (4,1,'2024-01-01'),(5,1,'2024-03-01'),(6,1,'2025-01-01');
        INSERT INTO split(txn_id,seq,amount) VALUES
          (1,1,100000),(2,1,-20000),(3,1,500),(3,2,-500),(5,1,3600);
        INSERT INTO invest(txn_id,action,security_id,quantity,price) VALUES
          (2,'Buy',1,10000000,20000000),(3,'ReinvDiv',1,250000,20000000),
          (5,'Sell',1,3000000,12000000);
        INSERT INTO invest(txn_id,action,security_id,ratio_new,ratio_old) VALUES
          (4,'StkSplit',1,2,1),(6,'StkSplit',1,1,5);
        INSERT INTO price VALUES (1,'2023-12-31',20000000,'manual'),(1,'2024-01-01',10000000,'manual'),
          (1,'2024-03-01',12000000,'manual'),(1,'2025-01-01',60000000,'manual');
    )");
    struct Snapshot { core::Date date; int cash, shares, value; };
    const Snapshot expected[] = {
        {2023y/January/2, 80000, 10000000, 100000},
        {2023y/December/31, 80000, 10250000, 100500},
        {2024y/January/1, 80000, 20500000, 100500},
        {2024y/March/1, 83600, 17500000, 104600},
        {2025y/January/1, 83600, 3500000, 104600},
    };
    auto& db = ledger.database();
    for (const auto& [date, cash, shares, value] : expected) {
        const auto day = core::isoDate(date);
        expect(core::cashBalance(db, 1, date) == cash, "cash on " + day);
        expect(core::holdings(db, 1, date).at(1) == shares, "shares on " + day);
        expect(core::accountBalance(db, 1, date) == value, "single balance on " + day);
        expect(core::accountBalances(db, date).at(1) == value, "batch balance on " + day);
    }
}

void rounding(Ledger& ledger)
{
    // Each 0.004999 share at $1.000001 is just under half a cent.
    // Round the sum once per account. Never combine fractions across accounts.
    write(ledger, R"(
        INSERT INTO account(id,name,kind) VALUES(1,'A','investment'),(2,'B','investment');
        INSERT INTO security(id,name) VALUES(1,'One'),(2,'Two');
        INSERT INTO txn(id,account_id,date) VALUES(1,1,'2024-01-01'),(2,1,'2024-01-01'),(3,2,'2024-01-01');
        INSERT INTO invest(txn_id,action,security_id,quantity) VALUES
          (1,'ShrsIn',1,4999),(2,'ShrsIn',2,4999),(3,'ShrsIn',2,4999);
        INSERT INTO price VALUES(1,'2024-01-01',1000001,'manual'),(2,'2024-01-01',1000001,'manual');
    )");
    auto& db = ledger.database();
    const auto date = 2024y/January/1;
    const auto all = core::accountBalances(db, date);
    expect(all.at(1) == 1 && all.at(2) == 0, "fractional cents rounded outside account boundaries");
    write(ledger, "UPDATE invest SET quantity=5000 WHERE txn_id=3; UPDATE price SET price=1000000");
    expect(core::accountBalance(db, 2, date) == 1, "exact half cent rounds up");
}

void valuationRange(Ledger& ledger)
{
    // Stress the cents boundary using whole shares and whole-dollar prices.
    // A billion shares at $92.1 million still fits in signed 64-bit cents.
    // At $92.3 million the same position no longer fits.
    write(ledger, R"(
        INSERT INTO account(id,name,kind) VALUES(1,'Broker','investment');
        INSERT INTO security(id,name) VALUES(1,'Fund');
        INSERT INTO txn(id,account_id,date) VALUES(1,1,'2024-01-01');
        INSERT INTO invest(txn_id,action,security_id,quantity) VALUES(1,'ShrsIn',1,1000000000000000);
        INSERT INTO price VALUES(1,'2024-01-01',92100000000000,'manual'),
                                (1,'2024-01-02',92300000000000,'manual');
    )");
    auto& db = ledger.database();
    try {
        (void)core::accountBalance(db, 1, 2024y/January/2);
        throw std::runtime_error("out-of-range value accepted");
    } catch (const std::overflow_error&) {
    }
    constexpr std::int64_t expected = 9'210'000'000'000'000'000LL;
    expect(core::accountBalance(db, 1, 2024y/January/1) == expected, "incorrect in-range valuation");
}

void review(Ledger& ledger)
{
    write(ledger, R"(
        INSERT INTO account(id,name,kind) VALUES (1,'Old','bank'),(2,'Savings','bank'),(3,'Other','bank');
        INSERT INTO txn(id,account_id,date) VALUES(1,1,'1995-01-01');
        INSERT INTO split(id,txn_id,seq,transfer_account_id,amount) VALUES(1,1,1,2,-500);
        INSERT INTO review(kind,txn_id,split_id,state) VALUES('unpaired_transfer',1,1,'2 -500');
    )");
    write(ledger, "UPDATE txn SET memo='Legacy entry' WHERE id=1");
    refuse(ledger, "UPDATE split SET transfer_account_id=3 WHERE id=1", "unpaired_transfer");
    refuse(ledger, "UPDATE split SET amount=-501 WHERE id=1", "unpaired_transfer");
    refuse(ledger, "UPDATE review SET resolved=1", "unpaired_transfer");
    write(ledger, R"(
        UPDATE review SET resolved=1;
        INSERT INTO txn(id,account_id,date) VALUES(2,2,'1995-01-02');
        INSERT INTO split(id,txn_id,seq,transfer_account_id,amount,partner_id) VALUES(2,2,1,1,500,1);
        UPDATE split SET partner_id=2 WHERE id=1;
    )");
    refuse(ledger, "DELETE FROM txn WHERE id=2", "unpaired_transfer");
    expect(ledger.database().queryInt("SELECT count(*) FROM violations_all") == 0,
           "resolved review still masks a broken transfer");
}

void feed(Ledger& ledger)
{
    paycheck(ledger);
    write(ledger, R"(
        INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,raw) VALUES
          (1,1,'P','123','2024-02-29',351000,'original'),
          (2,2,'P','123','2024-02-29',30000,'other account'),
          (3,1,'Q','123','2024-02-29',351000,'other provider');
        INSERT INTO feed_match VALUES(1,1);
    )");
    for (const auto* sql : {
             "INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES(4,1,'P','123','2024-03-01',0,'changed','changed')",
             "INSERT INTO feed_match VALUES(1,2)"}) {
        try {
            ledger.write([&](Database& db) { db.exec(sql); });
            throw std::runtime_error(std::string("duplicate accepted: ") + sql);
        } catch (const core::DatabaseError&) {
            // Both identities are enforced by SQLite constraints.
        }
    }
    auto& db = ledger.database();
    expect(db.queryInt("SELECT count(*) FROM feed_item") == 3, "feed identity scope");
    expect(db.queryInt("SELECT raw='original' AND amount=351000 FROM feed_item WHERE id=1") == 1,
           "repeated download changed original");
    expect(db.queryInt("SELECT txn_id FROM feed_match WHERE feed_item_id=1") == 1, "match replaced");
    expect(db.queryInt("SELECT payee='Payroll' FROM txn WHERE id=1") == 1, "match rewrote ledger");
}

void upgrade()
{
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("hasten-upgrade-" + std::to_string(std::random_device{}()));
    expect(fs::create_directory(dir), "cannot reserve test directory");
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{dir};
    const auto path = (dir / "ledger.db").string();
    {
        Database db(path);
        db.exec(core::sql::kMigrations[0].text);
        // Force a failure after migration 2 has changed the application ID
        // and created its first trigger.
        db.exec(R"(
            PRAGMA user_version=1;
            INSERT INTO account(id,name,kind) VALUES(1,'Original','bank');
            CREATE TRIGGER review_log_update AFTER UPDATE ON review BEGIN SELECT 1; END;
        )");
        try {
            Ledger failed(db);
            throw std::runtime_error("conflicting trigger did not stop upgrade");
        } catch (const core::DatabaseError& error) {
            expect(std::string_view(error.what()).find("review_log_update") != std::string_view::npos,
                   error.what());
        }
    }
    for (const auto& file : {path, path + ".before-upgrade-1"}) {
        Database db(file, Database::Mode::Inspect);
        Ledger original(db);
        expect(db.queryInt("PRAGMA user_version") == 1 && db.queryInt("PRAGMA application_id") == 0,
               "partial version change in " + file);
        expect(db.queryInt("SELECT count(*) FROM sqlite_schema WHERE name='review_log_insert'") == 0,
               "partial migration trigger in " + file);
        expect(db.queryInt("SELECT name='Original' FROM account WHERE id=1") == 1, "lost account in " + file);
    }
    Database db(path);
    db.exec("DROP TRIGGER review_log_update");
    Ledger retry(db);
    expect(db.queryInt("PRAGMA user_version") == core::kSchemaVersion, "upgrade retry failed");
    expect(fs::exists(path + ".before-upgrade-1-2"), "retry did not reserve a second backup");
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view scenario = argc == 2 ? argv[1] : "";
        Database db(":memory:");
        Ledger ledger(db);
        if (scenario == "transfers") transfers(ledger);
        else if (scenario == "rollback") rollback(ledger, Ledger::Mode::Normal);
        else if (scenario == "bulk") rollback(ledger, Ledger::Mode::Bulk);
        else if (scenario == "history") history(ledger);
        else if (scenario == "portfolio") portfolio(ledger);
        else if (scenario == "rounding") rounding(ledger);
        else if (scenario == "range") valuationRange(ledger);
        else if (scenario == "review") review(ledger);
        else if (scenario == "feed") feed(ledger);
        else if (scenario == "upgrade") upgrade();
        else throw std::runtime_error("unknown database test");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

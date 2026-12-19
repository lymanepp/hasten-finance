// SPDX-License-Identifier: GPL-3.0-or-later
// Database guarantees from Phase 1 of docs/PLAN.md. No importer or UI.
#include "core/balances.h"
#include "core/history.h"
#include "core/ledger.h"
#include "core/schema.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using core::Database;
using core::Ledger;
using std::int64_t;
using namespace std::chrono;
namespace fs = std::filesystem;

void require(bool ok, const std::string& message)
{
    if (!ok)
        throw std::runtime_error(message);
}

struct TemporaryBook {
    fs::path dir = fs::temp_directory_path() / ("ledger-" + std::to_string(std::random_device{}()));
    std::string path = (dir / "book").string();
    TemporaryBook() { require(fs::create_directory(dir), "cannot reserve test directory"); }
    ~TemporaryBook()
    {
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }
};

void write(Ledger& ledger, std::string_view sql, Ledger::Mode mode = Ledger::Mode::Normal)
{
    ledger.write([&](Database& db) { db.exec(sql); }, mode);
    require(ledger.violations().empty(), "accepted a broken ledger");
}

// Each generated account has one position, a split, and a later sale.
// Bounds keep the independent integer products below 2^63. Calculate
// millionths and cents directly, without the production rounding routines.
void arithmetic()
{
    Database db(":memory:");
    Ledger ledger(db);
    std::mt19937 random(70421);
    const auto pick = [&](int n) { return 1 + static_cast<int>(random() % static_cast<unsigned>(n)); };
    constexpr int count = 2048;
    std::array<std::map<int64_t, int64_t>, 3> expected;
    std::map<int64_t, int64_t> finalShares;
    ledger.write([&](Database& file) {
        auto account = file.prepare("INSERT INTO account(id,name,kind) VALUES(?1,'Fund '||?1,'investment')");
        auto security = file.prepare("INSERT INTO security(id,name) VALUES(?1,'Stock '||?1)");
        auto txn = file.prepare("INSERT INTO txn(id,account_id,date) VALUES(?,?,?)");
        auto event = file.prepare("INSERT INTO invest(txn_id,action,security_id,quantity) VALUES(?,?,?,?)");
        auto split = file.prepare("INSERT INTO invest(txn_id,action,security_id,ratio_new,ratio_old) "
                                  "VALUES(?,'StkSplit',?,?,?)");
        auto quote = file.prepare("INSERT INTO price VALUES(?,?,?,'manual')");
        auto cash = file.prepare("INSERT INTO split(txn_id,seq,amount) VALUES(?,1,?)");
        for (int id = 1; id <= count; ++id) {
            const int64_t start = pick(10000000);
            const int64_t num = pick(12), den = pick(12);
            const int64_t adjusted = (start * num + den / 2) / den;
            const int64_t sold = pick(5000000);
            const int64_t proceeds = pick(50000);
            const int base = 3 * id;
            account.bind(1, id).run();
            security.bind(1, id).run();
            const std::array<int64_t, 3> shares{start, adjusted, adjusted - sold};
            finalShares[id] = shares.back();
            for (int day = 0; day < 3; ++day) {
                const auto date = "2024-01-0" + std::to_string(day + 1);
                txn.bind(1, base + day).bind(2, id).bind(3, date).run();
                const int64_t price = pick(50000000);
                quote.bind(1, id).bind(2, date).bind(3, price).run();
                const auto index = static_cast<std::size_t>(day);
                const auto value = shares[index] > 0 ? shares[index] * price : 0;
                expected[index][id] = (value + 5000000000LL) / 10000000000LL + (day == 2 ? proceeds : 0);
            }
            event.bind(1, base).bind(2, "ShrsIn").bind(3, id).bind(4, start).run();
            split.bind(1, base + 1).bind(2, id).bind(3, num).bind(4, den).run();
            event.bind(1, base + 2).bind(2, "Sell").bind(3, id).bind(4, sold).run();
            cash.bind(1, base + 2).bind(2, proceeds).run();
        }
    }, Ledger::Mode::Bulk);
    require(ledger.violations().empty(), "generated portfolio broke a rule");
    for (unsigned day = 1; day <= 3; ++day) {
        const auto date = 2024y/January/day;
        const auto actual = core::accountBalances(db, date);
        require(actual.size() == count, "missing accounts");
        for (const auto& [id, cents] : expected[day - 1]) {
            const auto where = "account " + std::to_string(id) + " on " + core::isoDate(date);
            require(actual.at(id) == cents, "wrong cents for " + where);
            if (id % 31 == 0)
                require(core::accountBalance(db, id, date) == cents, "wrong single balance for " + where);
        }
    }
    for (const auto& [id, shares] : finalShares) {
        const auto held = core::holdings(db, id, 2024y/January/3);
        require(shares == 0 ? held.empty() : held.at(id) == shares, "wrong shares for " + std::to_string(id));
    }
}

constexpr auto pairData = R"(
    INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank'),(2,'Savings','bank');
    INSERT INTO txn(id,account_id,date,payee) VALUES(1,1,'2024-01-01','Initial'),(2,2,'2024-01-01','Partner');
    INSERT INTO split(id,txn_id,seq,transfer_account_id,partner_id,amount)
        VALUES(1,1,1,2,2,-1234),(2,2,1,1,1,1234);
)";

void mutations()
{
    Database db(":memory:");
    Ledger ledger(db);
    write(ledger, pairData);
    std::mt19937 random(13579);
    int amount = 1234;
    std::string name = "Initial";
    for (int step = 1; step <= 500; ++step) {
        const auto label = "iteration " + std::to_string(step);
        const auto candidate = "Edit" + std::to_string(step);
        const int next = 1 + static_cast<int>(random() % 100000U);
        const auto operation = random() % 6U;
        const auto mode = step % 5 == 0 ? Ledger::Mode::Bulk : Ledger::Mode::Normal;
        const auto logs = db.queryInt("SELECT count(*) FROM change_log");
        const auto group = db.queryInt("SELECT group_id FROM session_state");
        try {
            ledger.write([&](Database& file) {
                file.prepare("UPDATE txn SET payee=? WHERE id=1").bind(1,candidate).run();
                file.prepare("UPDATE split SET amount=-? WHERE id=1").bind(1,next).run();
                file.prepare("UPDATE split SET amount=? WHERE id=2").bind(1,next).run();
                switch (operation) {
                case 0: file.exec("UPDATE split SET amount=amount+1 WHERE id=2"); break;
                case 1: file.exec("DELETE FROM txn WHERE id=2"); break;
                case 2: file.exec("UPDATE split SET partner_id=NULL WHERE id=1"); break;
                case 3: file.exec("UPDATE txn SET account_id=1 WHERE id=2"); break;
                default: break;
                }
            }, mode);
            require(operation >= 4, "invalid edit accepted at " + label);
            amount = next;
            name = candidate;
        } catch (const core::RefusedChange&) {
            require(operation < 4, "valid edit refused at " + label);
            require(db.queryInt("SELECT group_id FROM session_state") == group, "group leaked at " + label);
        }
        const int added = operation >= 4 && mode == Ledger::Mode::Normal ? 3 : 0;
        require(db.queryInt("SELECT count(*) FROM change_log") == logs + added, "history at " + label);
        require(ledger.violations().empty(), "violations at " + label);
        require(db.queryInt("SELECT count(*) FROM split WHERE partner_id=3-id AND txn_id=id") == 2,
                "partner links at " + label);
        const auto balances = core::accountBalances(db, 2024y/January/1);
        require(balances.at(1) == -amount && balances.at(2) == amount, "cash at " + label);
        auto search = db.prepare("SELECT rowid,payee FROM txn_search WHERE txn_search MATCH ?");
        search.bind(1, name);
        require(search.step() && search.integer(0) == 1 && search.text(1) == name && !search.step(), "search at " + label);
        // rank=1 also detects obsolete terms in an external-content FTS index.
        db.exec("INSERT INTO txn_search(txn_search,rank) VALUES('integrity-check',1)");
    }
}

// Exactly one row in each logged table, apart from a second tag used
// as the target of both tag assignment updates.
constexpr auto records = R"(
    INSERT INTO account(id,name,kind) VALUES(1,'Broker','investment');
    INSERT INTO category(id,name,kind) VALUES(2,'Savings','income');
    INSERT INTO security(id,name,symbol) VALUES(3,'Fund','FX');
    INSERT INTO tag(id,name) VALUES(4,'Original'),(5,'Replacement');
    INSERT INTO import_file(id,name,sha256) VALUES(6,'fixture','abc');
    INSERT INTO source_line VALUES(7,6,10,'original text');
    INSERT INTO txn(id,account_id,date,payee,source_id) VALUES(8,1,'2024-01-01','Purchase',7);
    INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES(9,8,1,2,-2000);
    INSERT INTO split_tag VALUES(9,4);
    INSERT INTO invest(txn_id,action,security_id,quantity,price) VALUES(8,'Buy',3,2000000,10000000);
    INSERT INTO price VALUES(3,'2024-01-02',12000000,'manual');
    INSERT INTO reconciliation VALUES(10,1,'2024-01-31',-2000,'2024-02-01T01:02:03Z');
    INSERT INTO review(id,kind,txn_id,detail) VALUES(11,'possible_duplicate',8,'Check');
    INSERT INTO memorized_payee(id,payee) VALUES(12,'Fund');
    INSERT INTO memorized_line(id,memorized_id,seq,category_id) VALUES(13,12,1,2);
    INSERT INTO memorized_line_tag VALUES(13,4);
    INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES(14,1,'P','first','2024-01-01',-2000,'A','raw A'),
                                (15,1,'P','second','2024-01-02',-2000,'B','raw B');
    INSERT INTO feed_match VALUES(14,8);
)";

// Construct an independent JSON image from every stored column. Sort
// keys so JSON formatting and trigger column order don't affect equality.
std::string rowExpression(Database& db, const std::string& table, bool legacyFeed = false)
{
    // Include migration 10's unknown source in the same sorted key order.
    auto columns = db.prepare(legacyFeed
        ? "SELECT name FROM pragma_table_info(?) UNION ALL SELECT 'external_account_id' ORDER BY name"
        : "SELECT name FROM pragma_table_info(?) ORDER BY name");
    columns.bind(1, table);
    std::string args;
    while (columns.step()) {
        if (!args.empty())
            args += ", ";
        if (legacyFeed && columns.text(0) == "external_account_id")
            args += "'external_account_id', NULL";
        else
            args += "'" + columns.text(0) + "',\"" + columns.text(0) + "\"";
    }
    require(!args.empty(), "no columns for " + table);
    return "json_object(" + args + ")";
}

using Rows = std::map<std::string, std::vector<std::string>>;
Rows snapshot(Database& db, bool expectSourceColumn = false)
{
    Rows rows;
    auto tables = db.prepare("SELECT name FROM pragma_table_list WHERE schema='main' AND type='table' "
                             "AND name NOT LIKE 'sqlite_%'");
    while (tables.step()) {
        const auto table = tables.text(0);
        // Keep the primary tag first even when its name or description changes.
        const auto order = table == "tag" ? " ORDER BY id" : " ORDER BY 1";
        const auto expression = rowExpression(db, table, expectSourceColumn && table == "feed_item");
        auto query = db.prepare("SELECT " + expression + " FROM " + table + order);
        auto& values = rows[table];
        while (query.step())
            values.push_back(query.text(0));
    }
    return rows;
}

void images()
{
    Database db(":memory:");
    Ledger ledger(db);
    // Compare every field, including nulls and generated timestamps.
    const std::map<std::string, int> keys{
        {"account", 1}, {"category", 2}, {"security", 3}, {"tag", 4}, {"txn", 8},
        {"split", 9}, {"split_tag", 9}, {"invest", 8}, {"price", 3}, {"reconciliation", 10},
        {"review", 11}, {"memorized_payee", 12}, {"memorized_line", 13},
        {"memorized_line_tag", 13}, {"feed_match", 14}
    };
    std::string errors;
    const auto verify = [&](const std::string& action, const Rows& before, const Rows& after) {
        const auto group = db.queryInt("SELECT group_id FROM session_state");
        for (const auto& [table, key] : keys) {
            const int id = table == "feed_match" && action != "insert" ? 15 : key;
            auto log = db.prepare(R"(
                SELECT CASE WHEN before IS NOT NULL THEN
                         (SELECT json_group_object(key,value ORDER BY key) FROM json_each(before)) END,
                       CASE WHEN after IS NOT NULL THEN
                         (SELECT json_group_object(key,value ORDER BY key) FROM json_each(after)) END
                FROM change_log WHERE group_id=? AND table_name=? AND row_id=? AND action=?
            )");
            log.bind(1, group).bind(2, table).bind(3, id).bind(4, action);
            const auto label = table + " " + action;
            if (!log.step()) {
                errors += label + " missing\n";
                continue;
            }
            const auto compare = [&](const Rows& state, int column) {
                const auto& rows = state.at(table);
                if (rows.empty() ? !log.isNull(column) : rows.front() != log.text(column))
                    errors += label + (column == 0 ? " before" : " after") + " expected "
                        + (rows.empty() ? "NULL" : rows.front()) + " got " + log.text(column) + "\n";
            };
            compare(before, 0);
            compare(after, 1);
            if (log.step())
                errors += label + " duplicated\n";
        }
    };
    const auto empty = snapshot(db);
    write(ledger, records);
    const auto inserted = snapshot(db);
    verify("insert", empty, inserted);
    write(ledger, R"(
        UPDATE account SET closed=1;
        UPDATE category SET tax_line='tax';
        UPDATE security SET symbol='FY';
        UPDATE tag SET name='Edited' WHERE id=4;
        UPDATE txn SET memo='A "quoted" memo',cleared=2;
        UPDATE split SET memo='New memo';
        UPDATE split_tag SET tag_id=5;
        UPDATE invest SET commission=25;
        UPDATE price SET price=13000000;
        UPDATE reconciliation SET ending_balance=-2001;
        UPDATE review SET resolved=1;
        UPDATE memorized_payee SET memo='Changed';
        UPDATE memorized_line SET memo='Recurring';
        UPDATE memorized_line_tag SET tag_id=5;
        UPDATE feed_match SET feed_item_id=15;
    )");
    const auto updated = snapshot(db);
    verify("update", inserted, updated);
    // Exercise ON DELETE CASCADE for lines, assignments, matches, reviews,
    // investment details and prices, as well as direct deletions.
    write(ledger, R"(
        DELETE FROM txn;
        DELETE FROM memorized_payee;
        DELETE FROM security;
        DELETE FROM tag;
        DELETE FROM category;
        DELETE FROM reconciliation;
        DELETE FROM feed_item;
        DELETE FROM account;
    )");
    verify("delete", updated, snapshot(db));
    require(errors.empty(), errors);
}

void migration()
{
    TemporaryBook book;
    Rows original, upgraded;
    {
        Database db(book.path);
        db.exec(core::sql::kMigrations[0].text);
        db.exec("PRAGMA user_version=1");
        db.exec(records);
        original = snapshot(db);
        upgraded = snapshot(db, true);
        require(!original.at("change_log").empty(), "missing pre-upgrade history");
    }
    const auto check = [&](const std::string& file, Database::Mode mode, int version) {
        Database db(file, mode);
        Ledger ledger(db);
        require(db.queryInt("PRAGMA user_version") == version, "unexpected version in " + file);
        const auto actual = snapshot(db);
        for (const auto& [table, rows] : (version == 1 ? original : upgraded))
            require(actual.at(table) == rows, "migration changed " + table + " in " + file);
        require(ledger.violations().empty(), "invalid migrated ledger");
        require(db.queryInt("SELECT count(*) FROM pragma_foreign_key_check") == 0, "broken reference");
        require(db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'Purchase'") == 1,
                "lost search posting");
        require(core::accountBalance(db, 1, 2024y/January/2) == 400, "expected two $12 shares minus $20");
    };
    check(book.path, Database::Mode::Inspect, 1);
    check(book.path, Database::Mode::ReadWrite, core::kSchemaVersion);
    check(book.path, Database::Mode::ReadWrite, core::kSchemaVersion);
    require(!fs::exists(book.path + ".before-upgrade-1-2"), "reopened book upgraded twice");
    {
        Database db(book.path);
        Ledger ledger(db);
        write(ledger, "UPDATE split SET amount=-1999");
    }
    check(book.path + ".before-upgrade-1", Database::Mode::Inspect, 1);
}

void boundaries()
{
    Database db(":memory:");
    Ledger ledger(db);
    // Ten thousand lines alternating +$10 and -$9.99 net $50.00.
    write(ledger, R"(
        INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank');
        INSERT INTO txn(id,account_id,date) VALUES(1,1,'2024-01-01');
        WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<10000)
        INSERT INTO split(txn_id,seq,amount) SELECT 1,i,CASE i%2 WHEN 1 THEN 1000 ELSE -999 END FROM n;
    )");
    require(core::cashBalance(db, 1, 2024y/January/1) == 5000, "large split sum");
    write(ledger, R"(
        INSERT INTO txn(id,account_id,date) VALUES(2,1,'2024-01-02'),(3,1,'2024-01-03');
        INSERT INTO split(txn_id,seq,amount) VALUES(2,1,9223372036854770807),(3,1,1);
    )");
    require(core::cashBalance(db, 1, 2024y/January/2) == std::numeric_limits<int64_t>::max(),
            "maximum cash balance");
    for (bool batch : {false, true}) {
        try {
            if (batch)
                (void)core::accountBalances(db, 2024y/January/3);
            else
                (void)core::cashBalance(db, 1, 2024y/January/3);
            throw std::runtime_error("cash overflow returned a balance");
        } catch (const core::DatabaseError& error) {
            require(std::string_view(error.what()).find("overflow") != std::string_view::npos, error.what());
        } catch (const std::overflow_error&) {
        }
    }
}

void interrupted()
{
    Database db(":memory:");
    Ledger ledger(db);
    write(ledger, pairData);
    const auto original = snapshot(db);
    try {
        ledger.write([&](Database& file) {
            file.exec("UPDATE txn SET payee='Outer'");
            ledger.write([](Database& nested) { nested.exec("UPDATE txn SET memo='Inner'"); });
            throw std::runtime_error("nested transaction unexpectedly committed");
        });
    } catch (const core::DatabaseError& error) {
        require(std::string_view(error.what()).find("transaction") != std::string_view::npos, error.what());
    }
    require(snapshot(db) == original, "nested edit leaked");
    // A missing partner is a deferred FK error at COMMIT, after validation
    // and the bulk search rebuild. The connection must still be reusable.
    try {
        ledger.write([](Database& file) {
            file.exec("UPDATE txn SET payee='Discarded'; UPDATE split SET partner_id=id+1000");
        }, Ledger::Mode::Bulk);
        throw std::runtime_error("dangling partner committed");
    } catch (const core::DatabaseError& error) {
        require(std::string_view(error.what()).find("FOREIGN KEY") != std::string_view::npos, error.what());
    }
    require(snapshot(db) == original, "failed commit leaked");
    db.exec("INSERT INTO txn_search(txn_search,rank) VALUES('integrity-check',1)");
    write(ledger, "UPDATE txn SET memo='Retry'");
}

void connections()
{
    TemporaryBook book;
    Database first(book.path);
    Ledger writer(first);
    write(writer, pairData);
    Database second(book.path);
    Ledger contender(second);
    second.exec("PRAGMA busy_timeout=0");
    Database reader(book.path, Database::Mode::Inspect);
    Ledger view(reader);
    const auto balance = [](Database& db) { return core::cashBalance(db, 1, 2024y/January/1); };
    require(balance(reader) == -1234, "initial snapshot");
    writer.write([&](Database& db) {
        db.exec("UPDATE split SET amount=-555 WHERE id=1");
        require(balance(second) == -1234, "uncommitted transfer visible");
        try {
            write(contender, "UPDATE txn SET memo='Lost'");
            throw std::runtime_error("second writer entered transaction");
        } catch (const core::DatabaseError& error) {
            require(std::string_view(error.what()).find("locked") != std::string_view::npos, error.what());
        }
        db.exec("UPDATE split SET amount=555 WHERE id=2");
    });
    require(balance(reader) == -1234, "inspection snapshot changed");
    require(balance(second) == -555, "committed transfer invisible");
    require(second.queryInt("SELECT count(*) FROM txn WHERE memo='Lost'") == 0, "blocked write persisted");
    write(contender, "UPDATE txn SET payee='Retried' WHERE id=1");
    require(first.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'Retried'") == 1,
            "writer could not retry");
    require(reader.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'Initial'") == 1,
            "reader mixed snapshots");
    try {
        write(view, "DELETE FROM txn");
        throw std::runtime_error("inspection accepted a write");
    } catch (const core::DatabaseError&) {
    }
}

void constraints()
{
    Database db(":memory:");
    Ledger ledger(db);
    write(ledger, records);
    const auto initial = snapshot(db);
    for (const std::string sql : {
        "UPDATE account SET kind='unknown'", "UPDATE account SET closed=-1",
        "UPDATE txn SET cleared=3", "UPDATE txn SET void=2", "UPDATE txn SET date='2100-02-29'",
        "UPDATE txn SET source_id=999", "UPDATE split SET amount=1.25",
        "UPDATE split SET transfer_account_id=1", "UPDATE split SET partner_id=9",
        "INSERT INTO split(txn_id, seq, amount) VALUES(8, 1, 1)",
        "UPDATE split_tag SET tag_id=999", "UPDATE invest SET action='Unknown'",
        "UPDATE invest SET price=-1", "UPDATE invest SET ratio_old=1",
        "UPDATE invest SET action='StkSplit', ratio_old=0, ratio_new=1",
        "DELETE FROM invest_action WHERE name='Buy'", "UPDATE price SET source='unknown'",
        "UPDATE price SET price=-1", "UPDATE review SET resolved=-1",
        "UPDATE review SET split_id=9, state=NULL", "UPDATE category SET parent_id=id",
        "UPDATE category SET name='A:B'", "UPDATE memorized_line SET transfer_account_id=1",
        "UPDATE memorized_line_tag SET tag_id=999", "UPDATE reconciliation SET statement_date='2023-02-29'",
        "UPDATE feed_item SET posted='2023-04-31'", "UPDATE feed_match SET txn_id=999",
        "INSERT INTO security(name, symbol) VALUES('Other','FX')", "INSERT INTO tag(name) VALUES('original')"
    }) {
        try {
            ledger.write([&](Database& file) {
                file.exec("UPDATE txn SET payee='Temporary'");
                file.exec(sql);
            });
            throw std::runtime_error("invalid row accepted: " + sql);
        } catch (const core::DatabaseError& error) {
            const std::string message = error.what();
            require(message.find("constraint") != std::string::npos || message.find("cannot store") != std::string::npos
                    || message.find("migration") != std::string::npos || message.find("subcategory") != std::string::npos,
                    sql + ": " + message);
        }
        require(snapshot(db) == initial, "partial write after " + sql);
    }
    write(ledger, "UPDATE txn SET date='2000-02-29', cleared=2, void=0; UPDATE price SET price=0");
}

// Feed links, ignored items and renaming rules (migration 7).
bool refuses(Ledger& ledger, std::string_view sql, Ledger::Mode mode = Ledger::Mode::Normal)
{
    try {
        ledger.write([&](Database& db) { db.exec(sql); }, mode);
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

bool undoRefused(Ledger& ledger, bool redo = false)
{
    try {
        redo ? core::redo(ledger) : core::undo(ledger);
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

constexpr auto linkBase = R"(
    INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank'),(2,'Savings','bank');
    INSERT INTO category(id,name,kind) VALUES(3,'Food','expense');
    INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES(14,1,'P','first','2024-01-01',-2000,'A','raw A'),
                                (15,1,'P','second','2024-01-02',-2000,'B','raw B');
)";

void links()
{
    // Constraints.
    {
        Database db(":memory:");
        Ledger ledger(db);
        write(ledger, linkBase);
        write(ledger, "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','x',1,'2024-01-01'); INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','y',2,'2024-02-29')");
        write(ledger, "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('Q','x',1,'2024-01-01')"); // Another provider.
        for (const char* sql : {
                 "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','x',2,'2024-01-01')",      // key taken
                 "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','z',1,'2024-01-01')",      // account has one per provider
                 "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','z',9,'2024-01-01')",      // no such account
                 "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','z',2,'2023-02-29')",      // not a date
                 "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','z',2,'2024-1-1')",
                 "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('','z',2,'2024-01-01')",
                 "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','','2','2024-01-01')",
                 "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('R','z',2,NULL)",
                 "UPDATE feed_link SET start_date='nope'",
                 "UPDATE feed_link SET account_id=2 WHERE external_account_id='x' AND provider='P'",
                 "DELETE FROM account WHERE id=1",
                 "INSERT INTO feed_ignore VALUES(99)",
                 "INSERT INTO rename_rule(pattern,match_kind,payee) VALUES('','exact','Cafe')",
                 "INSERT INTO rename_rule(pattern,match_kind,payee) VALUES('CAFE','exact','')",
                 "INSERT INTO rename_rule(pattern,match_kind,payee) VALUES('CAFE','contains','Cafe')",
                 "INSERT INTO rename_rule(pattern,match_kind,payee,category_id) VALUES('CAFE','exact','Cafe',99)"}) {
            require(refuses(ledger, sql), std::string("accepted ") + sql);
        }
        write(ledger, "INSERT INTO feed_ignore VALUES(14)");
        write(ledger, "INSERT INTO rename_rule(pattern,match_kind,payee,category_id) VALUES('Cafe','exact','The Cafe',3),"
                      "('cafe','start','The Cafe',NULL)");
        for (const char* sql : {"INSERT INTO rename_rule(pattern,match_kind,payee) VALUES('CAFE','exact','Other')",
                                "INSERT INTO feed_ignore VALUES(14)",
                                "DELETE FROM category WHERE id=3"})
            require(refuses(ledger, sql), std::string("accepted ") + sql);
    }

    // Upgrading a version-6 file keeps its data and brings the new tables.
    {
        TemporaryBook book;
        Rows original;
        {
            Database db(book.path);
            for (std::size_t i = 0; i < 6; ++i)
                db.exec(core::sql::kMigrations[i].text);
            db.exec("PRAGMA user_version=6");
            db.exec("PRAGMA application_id=" + std::to_string(0x4873746e));
            db.exec(records);
            original = snapshot(db, true);
        }
        Database db(book.path);
        Ledger ledger(db);
        require(db.queryInt("PRAGMA user_version") == core::kSchemaVersion && core::kSchemaVersion >= 7, "not upgraded");
        const auto actual = snapshot(db);
        for (const auto& [table, rows] : original)
            require(actual.at(table) == rows, "upgrade to 7 changed " + table);
        require(actual.at("feed_link").empty() && actual.at("rename_rule").empty(), "new tables not empty");
        require(fs::exists(book.path + ".before-upgrade-6"), "no backup before the upgrade");
        write(ledger, "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','x',1,'2024-01-01')");
    }

    // Undo and redo, for each table and each action.
    {
        Database db(":memory:");
        Ledger ledger(db);
        write(ledger, linkBase);
        const auto state = [&](const char* table) {
            auto query = db.prepare(std::string("SELECT ifnull(group_concat(json(r), ';'), '') FROM (SELECT ") +
                                    rowExpression(db, table) + " AS r FROM " + table + " ORDER BY 1)");
            return query.step() ? query.text(0) : std::string("?");
        };
        const struct { const char* table; const char* insert; const char* update; const char* remove; } cases[] = {
            {"feed_link", "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','x',1,'2024-01-01'),('P','y',2,'2024-01-05'),('Q','x',2,'2024-01-09')",
             "UPDATE feed_link SET start_date='2024-03-01', account_id=1 WHERE provider='Q'",
             "DELETE FROM feed_link WHERE provider='P' AND external_account_id='y'"},
            {"feed_connection",
             "INSERT INTO feed_connection(id,kind,credential_name,created,name) VALUES('c1','simplefin','Hasten/SimpleFIN','2024-01-01T00:00:00Z','First'),('c2','simplefin','Hasten/SimpleFIN/c2','2024-02-01T00:00:00Z','Second')",
             "UPDATE feed_connection SET credential_name='Other' WHERE id='c2'", "DELETE FROM feed_connection WHERE id='c1'"},
            {"feed_ignore", "INSERT INTO feed_ignore VALUES(14),(15)", "UPDATE feed_ignore SET feed_item_id=16 WHERE feed_item_id=15",
             "DELETE FROM feed_ignore WHERE feed_item_id=14"},
            {"rename_rule", "INSERT INTO rename_rule VALUES(1,'AMZN','start','Amazon',3),(2,'AMZN','exact','Amazon',NULL)",
             "UPDATE rename_rule SET payee='Amazon.com', category_id=NULL, match_kind='exact', pattern='amazon mktp' WHERE id=1",
             "DELETE FROM rename_rule WHERE id=2"}};
        write(ledger, "INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES(16,2,'P','third','2024-01-03',-1,'C','raw C')");
        for (const auto& c : cases) {
            const std::string name = c.table;
            const auto empty = state(c.table);
            write(ledger, c.insert);
            const auto inserted = state(c.table);
            write(ledger, c.update);
            const auto updated = state(c.table);
            write(ledger, c.remove);
            const auto removed = state(c.table);
            require(empty != inserted && inserted != updated && updated != removed, name + " test data too weak");
            require(db.queryInt("SELECT count(*) FROM change_log WHERE table_name='" + name + "'") >= 4, name + " not logged");
            core::undo(ledger);
            require(state(c.table) == updated, name + " undo of delete");
            core::undo(ledger);
            require(state(c.table) == inserted, name + " undo of update");
            core::undo(ledger);
            require(state(c.table) == empty, name + " undo of insert");
            core::redo(ledger);
            require(state(c.table) == inserted, name + " redo of insert");
            core::redo(ledger);
            require(state(c.table) == updated, name + " redo of update");
            core::redo(ledger);
            require(state(c.table) == removed, name + " redo of delete");
        }
        require(ledger.violations().empty(), "violations after undo");
    }

    // Outside the history: a changed row refuses undo; a row deleted by a
    // bulk write refuses undo of what changed it earlier, even if it's back.
    {
        Database db(":memory:");
        Ledger ledger(db);
        write(ledger, linkBase);
        write(ledger, "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','x',1,'2024-01-01')");
        write(ledger, "UPDATE feed_link SET start_date='2024-02-01'");
        write(ledger, "UPDATE feed_link SET start_date='2024-02-01'"); // Unchanged: still a group or none, never wrong.
        write(ledger, "UPDATE feed_link SET start_date='2024-03-01'");
        write(ledger, "UPDATE feed_link SET start_date='2024-04-01'", Ledger::Mode::Bulk);
        require(undoRefused(ledger) && db.queryInt("SELECT count(*) FROM feed_link WHERE start_date='2024-04-01'") == 1,
                "undo over an outside update of a link");
        write(ledger, "UPDATE feed_link SET start_date='2024-03-01'", Ledger::Mode::Bulk);
        core::undo(ledger);
        require(db.queryInt("SELECT count(*) FROM feed_link WHERE start_date='2024-02-01'") == 1, "undo after outside restore");
        // Deleted and replaced outside the history.
        write(ledger, "DELETE FROM feed_link; INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','x',1,'2024-02-01')", Ledger::Mode::Bulk);
        require(undoRefused(ledger), "undo of a link deleted and replaced outside the history");
        require(db.queryInt("SELECT count(*) FROM outside_delete WHERE table_name='feed_link' AND row_key='[\"P\",\"x\"]'") == 1,
                "outside deletion of a link keyed by its whole key");
    }
    {
        Database db(":memory:");
        Ledger ledger(db);
        write(ledger, linkBase);
        write(ledger, "INSERT INTO feed_ignore VALUES(14)");
        write(ledger, "INSERT INTO rename_rule(id,pattern,match_kind,payee) VALUES(1,'A','exact','B')");
        write(ledger, "UPDATE rename_rule SET payee='C'");
        write(ledger, "DELETE FROM rename_rule; INSERT INTO rename_rule(id,pattern,match_kind,payee) VALUES(1,'A','exact','B')",
              Ledger::Mode::Bulk);
        require(undoRefused(ledger), "undo of a rule deleted and replaced outside the history");
        // A feed_item deleted outside the history takes its ignore with it, and says so.
        write(ledger, "DELETE FROM feed_item WHERE id=14", Ledger::Mode::Bulk);
        require(db.queryInt("SELECT count(*) FROM feed_ignore") == 0, "ignore not cascaded");
        require(db.queryInt("SELECT count(*) FROM outside_delete WHERE table_name='feed_ignore' AND row_key='[14]'") == 1,
                "cascaded ignore not recorded as an outside deletion");
        // The same in the history is logged, and undo (of the cascade) restores the row.
        write(ledger, "INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES(20,1,'P','t','2024-01-01',-1,'','r'); INSERT INTO feed_ignore VALUES(20)");
        write(ledger, "DELETE FROM feed_item WHERE id=20");
        require(db.queryInt("SELECT count(*) FROM change_log WHERE table_name='feed_ignore' AND action='delete'") == 1,
                "cascaded ignore delete not logged");
    }

    // Every write form on the new tables is logged, or refused, alike.
    {
        Database db(":memory:");
        Ledger ledger(db);
        write(ledger, linkBase);
        write(ledger, "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','x',1,'2024-01-01'); INSERT INTO feed_ignore VALUES(14);"
                      "INSERT INTO rename_rule(id,pattern,match_kind,payee) VALUES(1,'A','exact','B')");
        const auto logged = [&](const char* table) {
            return db.queryInt(std::string("SELECT count(*) FROM change_log WHERE table_name='") + table + "'");
        };
        const auto before = std::array{logged("feed_link"), logged("feed_ignore"), logged("rename_rule")};
        // OR REPLACE that removes a row: the deletion and the insertion are both logged.
        write(ledger, "INSERT OR REPLACE INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','x',2,'2024-05-01')");
        write(ledger, "INSERT OR REPLACE INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','w',2,'2024-06-01')"); // replaces via UNIQUE(account,provider)
        write(ledger, "UPDATE OR REPLACE rename_rule SET payee='D' WHERE id=1");
        write(ledger, "INSERT INTO rename_rule(pattern,match_kind,payee) VALUES('a','exact','E') "
                      "ON CONFLICT(match_kind,pattern) DO UPDATE SET payee='F'");
        write(ledger, "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('P','w',2,'2024-07-01') "
                      "ON CONFLICT(provider,external_account_id) DO UPDATE SET start_date=excluded.start_date");
        write(ledger, "INSERT OR REPLACE INTO feed_ignore VALUES(14)");
        require(db.queryInt("SELECT payee='F' FROM rename_rule") == 1 && db.queryInt("SELECT count(*) FROM rename_rule") == 1,
                "upsert");
        // Every row change is in the log: replaying the log from nothing gives the table.
        for (const char* table : {"feed_link", "feed_ignore", "rename_rule"}) {
            const auto inserts = db.queryInt(std::string("SELECT count(*) FROM change_log WHERE action='insert' AND table_name='") + table + "'");
            const auto deletes = db.queryInt(std::string("SELECT count(*) FROM change_log WHERE action='delete' AND table_name='") + table + "'");
            const auto rows = db.queryInt(std::string("SELECT count(*) FROM ") + table);
            require(inserts - deletes == rows, std::string("log out of step with ") + table);
        }
        require(logged("feed_link") > before[0] && logged("rename_rule") > before[2] && logged("feed_ignore") > before[1],
                "replace forms not logged");
        // Bulk replace is recorded as outside deletions.
        write(ledger, "INSERT OR REPLACE INTO rename_rule VALUES(1,'Z','start','Y',NULL)", Ledger::Mode::Bulk);
        require(db.queryInt("SELECT count(*) FROM outside_delete WHERE table_name='rename_rule'") >= 1,
                "bulk replace not recorded as an outside deletion");
    }
}

void crashWriter(const std::string& path, bool before)
{
    Database db(path);
    Ledger ledger(db);
    write(ledger, pairData);
    // Remove all earlier frames, then force dirty pages to spill, including
    // in the before-commit case. The driver checks that the WAL is nonempty.
    db.exec("PRAGMA wal_checkpoint(TRUNCATE); PRAGMA wal_autocheckpoint=0; PRAGMA cache_size=8");
    ledger.write([&](Database& file) {
        file.exec(R"(
            UPDATE txn SET payee='Committed' WHERE id=1;
            UPDATE split SET amount=amount*2;
            INSERT INTO import_file(id,name,sha256) VALUES(1,'synthetic','abc');
            WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<128)
            INSERT INTO source_line(file_id,line,text) SELECT 1,i,hex(zeroblob(2048)) FROM n;
        )");
        if (before)
            std::_Exit(42);
    });
    std::_Exit(42);
}

void recover(const std::string& path, bool committed)
{
    for (int open = 0; open < 2; ++open) {
        Database db(path);
        Ledger ledger(db);
        require(db.queryInt("SELECT integrity_check='ok' FROM pragma_integrity_check") == 1, "corrupt book");
        require(ledger.violations().empty(), "broken links after writer exit");
        require(db.queryInt("SELECT count(*) FROM source_line") == (committed ? 128 : 0), "partial payload");
        require(db.queryInt("SELECT count(*) FROM split") == 2, "duplicated transfer");
        require(core::cashBalance(db, 1, 2024y/January/1) == (committed ? -2468 : -1234), "wrong cash");
        require(db.queryInt("SELECT count(*) FROM change_log WHERE action='update'") == (committed ? 3 : 0),
                "partial history");
        require(db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'Committed'") ==
                (committed ? 1 : 0), "stale index");
        db.exec("INSERT INTO txn_search(txn_search,rank) VALUES('integrity-check',1)");
    }
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view scenario = argc >= 2 ? argv[1] : "";
        if (scenario == "arithmetic") arithmetic();
        else if (scenario == "mutations") mutations();
        else if (scenario == "boundaries") boundaries();
        else if (scenario == "interrupted") interrupted();
        else if (scenario == "images") images();
        else if (scenario == "migration") migration();
        else if (scenario == "connections") connections();
        else if (scenario == "constraints") constraints();
        else if (scenario == "links") links();
        else if (argc == 3 && scenario.starts_with("exit-")) crashWriter(argv[2], scenario == "exit-before");
        else if (argc == 3 && scenario.starts_with("recover-")) recover(argv[2], scenario == "recover-after");
        else throw std::runtime_error("unknown integrity test");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

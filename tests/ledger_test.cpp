// SPDX-License-Identifier: GPL-3.0-or-later
// Tries to save bad data through the single write path and confirms it is
// refused (phase 1, "Try to break it"), and that good data is accepted.
#include "core/database.h"
#include "core/ledger.h"
#include "core/schema.h"

#include <cstdio>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>

using core::Database;
using core::Ledger;
using core::Statement;

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    if (!ok) {
        ++failures;
        std::cerr << "FAILED: " << what << '\n';
    }
}

// Returns the kind of the first violation, "error" for another failure, or
// "" when the change was saved.
std::string attempt(Ledger& ledger, const std::function<void(Database&)>& change)
{
    try {
        ledger.write(change);
        return "";
    } catch (const core::RefusedChange& refused) {
        return refused.violations().front().kind;
    } catch (const std::exception&) {
        return "error";
    }
}

std::int64_t count(Database& db, const char* table)
{
    return db.queryInt(std::string("SELECT count(*) FROM ") + table);
}

// Accounts 1 (checking), 2 (card), 3 (brokerage); category 1 (Groceries).
void setUp(Ledger& ledger)
{
    ledger.write([](Database& db) {
        db.exec("INSERT INTO account (id, name, kind) VALUES (1, 'Checking', 'bank'), "
                "(2, 'Card', 'credit_card'), (3, 'Brokerage', 'investment');"
                "INSERT INTO category (id, name, kind) VALUES (1, 'Groceries', 'expense'), (2, 'Salary', 'income');"
                "INSERT INTO security (id, name, symbol) VALUES (1, 'Index Fund', 'IDX');");
    });
}

// A card payment: checking line 10 pays the card, card line 20 receives it.
void addTransfer(Database& db, std::int64_t checkingAmount, std::int64_t cardAmount)
{
    db.exec("INSERT INTO txn (id, account_id, date, payee) VALUES (10, 1, '2024-03-01', 'Card payment'), "
            "(20, 2, '2024-03-01', 'Payment');");
    Statement lines = db.prepare(
        "INSERT INTO split (id, txn_id, seq, transfer_account_id, partner_id, amount) VALUES "
        "(10, 10, 1, 2, 20, ?1), (20, 20, 1, 1, 10, ?2)");
    lines.bind(1, checkingAmount).bind(2, cardAmount).run();
}

} // namespace

int main()
{
    {
        Database db(":memory:");
        Ledger ledger(db);
        setUp(ledger);
        check(db.queryInt("PRAGMA user_version") == core::kSchemaVersion, "schema version set");

        // Good data is accepted.
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date, payee) VALUES (1, 1, '2024-03-02', 'Grocer');"
                         "INSERT INTO split (txn_id, seq, category_id, amount) VALUES (1, 1, 1, -4250), (1, 2, 1, -750);");
              }) == "",
              "a two-line transaction is saved");
        check(db.queryInt("SELECT sum(amount) FROM split WHERE txn_id = 1") == -5000, "its total is the sum of its lines");
        check(attempt(ledger, [](Database& d) { addTransfer(d, -10000, 10000); }) == "", "a matched transfer is saved");

        // Bad data is refused, and nothing from the change is kept.
        const auto before = count(db, "txn");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (2, 1, '2024-03-03')");
              }) == "no_lines",
              "a transaction with no lines is refused");
        check(count(db, "txn") == before, "the refused transaction is not saved");

        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (3, 1, '2024-02-30');"
                         "INSERT INTO split (txn_id, seq, amount) VALUES (3, 1, -100);");
              }) == "error",
              "an impossible date is refused");

        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (4, 1, '2024-03-04');"
                         "INSERT INTO split (txn_id, seq, category_id, transfer_account_id, amount) VALUES (4, 1, 1, 2, -100);");
              }) == "error",
              "a line with both a category and a transfer is refused");

        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (5, 1, '2024-03-05');"
                         "INSERT INTO split (txn_id, seq, transfer_account_id, amount) VALUES (5, 1, 2, -100);");
              }) == "unpaired_transfer",
              "a transfer without its other side is refused");

        check(attempt(ledger, [](Database& d) {
                  d.exec("UPDATE split SET amount = -9999 WHERE id = 10");
              }) == "transfer_mismatch",
              "changing one side of a transfer alone is refused");
        check(db.queryInt("SELECT amount FROM split WHERE id = 10") == -10000, "the transfer is unchanged");

        check(attempt(ledger, [](Database& d) { d.exec("DELETE FROM txn WHERE id = 20"); }) == "unpaired_transfer",
              "deleting one side of a transfer is refused");
        check(count(db, "txn") == before, "both sides of the transfer remain");

        check(attempt(ledger, [](Database& d) {
                  d.exec("UPDATE split SET amount = -12000 WHERE id = 10; UPDATE split SET amount = 12000 WHERE id = 20;");
              }) == "",
              "changing both sides of a transfer together is saved");
        check(attempt(ledger, [](Database& d) { d.exec("DELETE FROM txn WHERE id IN (10, 20)"); }) == "",
              "deleting both sides of a transfer is saved");

        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (6, 1, '2024-03-06');"
                         "INSERT INTO split (txn_id, seq, amount) VALUES (6, 1, -100);");
                  throw std::runtime_error("the interface failed half way");
              }) == "error" || count(db, "txn") == before,
              "a change that fails half way leaves nothing behind");

        // Investments.
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (7, 3, '2024-03-07');"
                         "INSERT INTO split (txn_id, seq, amount) VALUES (7, 1, -100000);"
                         "INSERT INTO invest (txn_id, action, security_id) VALUES (7, 'Buy', 1);");
              }) == "missing_quantity",
              "a purchase without a quantity is refused");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (8, 1, '2024-03-08');"
                         "INSERT INTO split (txn_id, seq, amount) VALUES (8, 1, -100000);"
                         "INSERT INTO invest (txn_id, action, security_id, quantity) VALUES (8, 'Buy', 1, 1000000);");
              }) == "not_investment_account",
              "an investment action in a bank account is refused");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (9, 3, '2024-03-09');"
                         "INSERT INTO split (txn_id, seq, amount) VALUES (9, 1, 0);"
                         "INSERT INTO invest (txn_id, action, security_id) VALUES (9, 'StkSplit', 1);");
              }) == "missing_ratio",
              "a stock split without a ratio is refused");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (11, 3, '2024-03-10');"
                         "INSERT INTO split (txn_id, seq, amount) VALUES (11, 1, -100000);"
                         "INSERT INTO invest (txn_id, action, security_id, quantity, price) VALUES (11, 'Buy', 1, 2500000, 40000000);");
              }) == "",
              "a complete purchase is saved");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (12, 3, '2024-03-11');"
                         "INSERT INTO split (txn_id, seq, amount) VALUES (12, 1, 0);"
                         "INSERT INTO invest (txn_id, action) VALUES (12, 'Teleport');");
              }) == "error",
              "an unknown investment action is refused");

        // A known exception on the review list lets its violation stand.
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (13, 1, '1994-05-06');"
                         "INSERT INTO split (txn_id, seq, transfer_account_id, amount) VALUES (13, 1, 2, -2500);"
                         "INSERT INTO review (kind, txn_id, detail) VALUES ('unpaired_transfer', 13, 'imported');");
              }) == "",
              "an unpaired transfer on the review list is saved");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE review SET resolved = 1 WHERE txn_id = 13"); })
                  == "unpaired_transfer",
              "resolving the review item without fixing the transfer is refused");
        check(ledger.violations().empty(), "the file has no violations");

        // Tax treatment is an option on investment accounts only.
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO account (name, kind, tax_treatment) VALUES ('Roth IRA', 'investment', 'tax_free')");
              }) == "",
              "an investment account can be tax-free");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO account (name, kind, tax_treatment) VALUES ('Savings', 'bank', 'tax_deferred')");
              }) == "error",
              "a bank account can't be tax-deferred");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO account (name, kind) VALUES ('Pension', 'retirement')");
              }) == "error",
              "retirement is not an account kind");

        // Categories.
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO category (parent_id, name, kind) VALUES (1, 'Bonus', 'income')");
              }) == "error",
              "an income subcategory under an expense category is refused");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO category (name, kind) VALUES ('groceries', 'expense')");
              }) == "error",
              "a duplicate category name is refused");

        // History.
        const auto group = db.queryInt("SELECT group_id FROM session_state");
        ledger.write([](Database& d) { d.exec("UPDATE txn SET payee = 'Corner Grocery' WHERE id = 1"); });
        check(db.queryInt("SELECT count(*) FROM change_log WHERE group_id = " + std::to_string(group + 1)
                          + " AND table_name = 'txn' AND action = 'update'") == 1,
              "an edit is recorded in the history");
        ledger.setHistory(false);
        const auto logged = count(db, "change_log");
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'quiet' WHERE id = 1"); });
        check(count(db, "change_log") == logged, "history can be turned off for bulk work");
        ledger.setHistory(true);

        // Search.
        check(db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'corner'") == 1,
              "full-text search finds the edited payee");
    }

    // Upgrades.
    const auto path = std::filesystem::temp_directory_path() / "hasten-ledger-test.db";
    std::filesystem::remove(path);
    {
        Database db(path.string());
        Ledger ledger(db);
        db.exec("PRAGMA user_version = 99");
    }
    try {
        Database db(path.string());
        Ledger ledger(db);
        check(false, "a file from a newer version is refused");
    } catch (const core::DatabaseError&) {
    }
    for (const char* suffix : {"", "-wal", "-shm"})
        std::filesystem::remove(path.string() + suffix);

    if (failures == 0)
        std::cout << "All ledger tests passed\n";
    return failures == 0 ? 0 : 1;
}

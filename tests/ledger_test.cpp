// SPDX-License-Identifier: GPL-3.0-or-later
// Tries to save bad data through the single write path and confirms it is
// refused (phase 1, "Try to break it"), and that good data is accepted.
#include "core/backup.h"
#include "core/balances.h"
#include "core/database.h"
#include "core/entry.h"
#include "core/history.h"
#include "core/import_file.h"
#include "core/ledger.h"
#include "core/schema.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <limits>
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
        // A clean file stays clean: no accepted change may leave a violation
        // anywhere, not just in the transactions it touched.
        if (!ledger.violations().empty()) {
            ++failures;
            std::cerr << "FAILED: an accepted change left a violation: " << ledger.violations().front().kind << '\n';
        }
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

// The daily backup: one copy a day, the newest ten kept, other ledgers'
// copies and stray files left alone, and a name with accents works.
void testDailyBackup()
{
    namespace fs = std::filesystem;
    using namespace std::chrono;
    const fs::path dir = fs::temp_directory_path() / "hasten-backup-test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path ledgerPath = dir / fs::path(u8"Résumé.hasten");
    const fs::path backups = dir / "Backups";
    {
        Database db(core::utf8Path(ledgerPath));
        Ledger ledger(db);
        setUp(ledger);
        const auto first = dailyBackup(db, ledgerPath, 2026y / December / 1);
        check(first == backups / fs::path(u8"Résumé 2026-12-01.hasten") && fs::exists(first), "the first open of the day makes a copy");
        check(dailyBackup(db, ledgerPath, 2026y / December / 1).empty(), "a second open the same day doesn't");
        {
            Database copy(core::utf8Path(first), Database::Mode::Inspect);
            check(copy.queryInt("SELECT count(*) FROM account") == db.queryInt("SELECT count(*) FROM account")
                      && copy.queryInt("PRAGMA user_version") == core::kSchemaVersion,
                  "the copy is a complete ledger");
        }
        // Somebody else's copies, and a stray file, in the same folder.
        std::ofstream(backups / fs::path(u8"Résumé 2 2026-01-01.hasten")) << "x";
        std::ofstream(backups / "notes.txt") << "x";
        for (int day = 2; day <= 14; ++day)
            dailyBackup(db, ledgerPath, 2026y / December / day);
    }
    int ours = 0;
    std::string oldest;
    for (const auto& entry : fs::directory_iterator(backups)) {
        const auto name = entry.path().filename().u8string();
        const std::string text(name.begin(), name.end());
        if (text.starts_with("R") && text.find(" 2026-12-") != std::string::npos && !text.starts_with("Résumé 2 ")) {
            ++ours;
            if (oldest.empty() || text < oldest)
                oldest = text;
        }
    }
    check(ours == 10, "the newest ten copies are kept");
    check(oldest == "Résumé 2026-12-05.hasten", "the oldest copies are removed first");
    check(fs::exists(backups / fs::path(u8"Résumé 2 2026-01-01.hasten")) && fs::exists(backups / "notes.txt"),
          "another ledger's copies and other files are left alone");
    fs::remove_all(dir);
}

// Register entries: a new transaction, a change, a refused change leaving
// nothing behind, the edit history, and deletion.
void testEntries()
{
    Database db(":memory:");
    Ledger ledger(db);
    setUp(ledger);
    const auto logged = [&] { return db.queryInt("SELECT count(*) FROM change_log"); };
    const auto history = logged();

    core::Entry entry{0, 1, "2024-05-02", "101", "Grocer", "weekly", core::EntryLine{1, std::nullopt, "", -4250}};
    const auto id = core::saveEntry(ledger, entry);
    check(id > 0 && db.queryInt("SELECT count(*) FROM split WHERE txn_id = " + std::to_string(id)) == 1,
          "a new transaction is saved with its line");
    check(logged() > history, "and it goes into the edit history");

    entry.id = id;
    entry.payee = "Corner Grocer";
    entry.line = core::EntryLine{std::nullopt, std::nullopt, "", -5000};
    core::saveEntry(ledger, entry);
    check(db.queryInt("SELECT amount FROM split WHERE txn_id = " + std::to_string(id)) == -5000
              && db.queryInt("SELECT category_id IS NULL FROM split WHERE txn_id = " + std::to_string(id)) == 1,
          "a change replaces the amount and can leave the line uncategorized");

    // A bad date is refused and nothing changes.
    entry.date = "2024-02-30";
    bool refused = false;
    try {
        core::saveEntry(ledger, entry);
    } catch (const std::exception&) {
        refused = true;
    }
    check(refused && db.queryInt("SELECT count(*) FROM txn WHERE payee = 'Corner Grocer' AND date = '2024-05-02'") == 1,
          "an impossible date is refused and the transaction is unchanged");
    entry.date = "2024-5-2";
    refused = false;
    try {
        core::saveEntry(ledger, entry);
    } catch (const std::exception&) {
        refused = true;
    }
    check(refused && db.queryInt("SELECT count(*) FROM txn WHERE payee = 'Corner Grocer' AND date = '2024-05-02'") == 1,
          "a noncanonical date is refused and the transaction is unchanged");

    // An existing transfer's memo changes without touching its other side.
    ledger.write([](Database& d) { addTransfer(d, -10000, 10000); });
    core::Entry transfer{10, 1, "2024-03-01", "", "Card payment", "", std::nullopt};
    transfer.memo = "paid in full";
    core::saveEntry(ledger, transfer);
    check(db.queryInt("SELECT count(*) FROM txn WHERE id = 10 AND memo = 'paid in full'") == 1
              && db.queryInt("SELECT amount FROM split WHERE id = 20") == 10000,
          "a transfer's memo can change");

    // Another account's transaction can't be saved through this one.
    entry.date = "2024-05-02";
    entry.account = 2;
    refused = false;
    try {
        core::saveEntry(ledger, entry);
    } catch (const std::exception&) {
        refused = true;
    }
    check(refused, "an entry can't move a transaction between accounts here");

    core::deleteEntry(ledger, id);
    check(db.queryInt("SELECT count(*) FROM txn WHERE id = " + std::to_string(id)) == 0
              && db.queryInt("SELECT count(*) FROM split WHERE txn_id = " + std::to_string(id)) == 0,
          "deleting removes the transaction and its line");
    check(ledger.violations().empty(), "the ledger is clean afterwards");
}

// Transfers typed in the register keep their other side in step.
void testEntryTransfers()
{
    Database db(":memory:");
    Ledger ledger(db);
    setUp(ledger);
    const auto q = [&](const std::string& sql) { return db.queryInt(sql); };
    const auto refused = [&](const std::function<void()>& act) {
        try {
            act();
        } catch (const std::exception&) {
            return true;
        }
        return false;
    };
    // The other side of transaction `id`'s only line: its transaction.
    const auto other = [&](std::int64_t id) {
        return q("SELECT p.txn_id FROM split s JOIN split p ON p.id = s.partner_id AND p.partner_id = s.id "
                 "WHERE s.txn_id = " + std::to_string(id));
    };

    core::Entry entry{0, 1, "2024-04-01", "", "To card", "", core::EntryLine{std::nullopt, 2, "", -2500}};
    const auto id = core::saveEntry(ledger, entry);
    auto side = other(id);
    check(side > 0 && q("SELECT account_id FROM txn WHERE id = " + std::to_string(side)) == 2
              && q("SELECT amount FROM split WHERE txn_id = " + std::to_string(side)) == 2500
              && q("SELECT count(*) FROM txn WHERE id = " + std::to_string(side)
                   + " AND date = '2024-04-01' AND payee = 'To card'") == 1,
          "a new transfer creates its other side: the opposite amount, same date and payee");

    entry.id = id;
    entry.date = "2024-04-03";
    entry.payee = "Card bill";
    entry.line->amount = -3000;
    core::saveEntry(ledger, entry);
    check(other(id) == side && q("SELECT amount FROM split WHERE txn_id = " + std::to_string(side)) == 3000
              && q("SELECT count(*) FROM txn WHERE id = " + std::to_string(side)
                   + " AND date = '2024-04-03' AND payee = 'Card bill'") == 1,
          "the other side follows the amount, date and payee");

    entry.line->transfer = 3;
    core::saveEntry(ledger, entry);
    // (IDs are reused, so the card's side is looked for by account.)
    check(q("SELECT count(*) FROM txn WHERE account_id = 2") == 0
              && q("SELECT account_id FROM txn WHERE id = " + std::to_string(other(id))) == 3,
          "moving the transfer to another account moves its other side");

    entry.line->transfer.reset();
    entry.line->category = 1;
    core::saveEntry(ledger, entry);
    check(q("SELECT count(*) FROM txn") == 1,
          "a transfer that becomes a category leaves no other side");

    entry.line->category.reset();
    entry.line->transfer = 1;
    check(refused([&] { core::saveEntry(ledger, entry); }), "a transfer to its own account is refused");

    entry.line->transfer = 2;
    core::saveEntry(ledger, entry);
    side = other(id);
    core::deleteEntry(ledger, id);
    check(q("SELECT count(*) FROM txn WHERE id IN (" + std::to_string(id) + ", " + std::to_string(side) + ")") == 0,
          "deleting a transfer deletes both sides");

    // A card payment that is one line of a split in checking: from the
    // card, only its number, memo and payee change.
    ledger.write([](Database& d) {
        d.exec("INSERT INTO txn (id, account_id, date, payee) VALUES (30, 1, '2024-05-01', 'Paycheck'), "
               "(31, 2, '2024-05-01', 'Paycheck');"
               "INSERT INTO split (id, txn_id, seq, category_id, transfer_account_id, partner_id, amount) VALUES "
               "(30, 30, 0, 2, NULL, NULL, 50000), (31, 30, 1, NULL, 2, 32, -1000), (32, 31, 0, NULL, 1, 31, 1000);");
    });
    core::Entry card{31, 2, "2024-05-01", "", "Paycheck", "", core::EntryLine{std::nullopt, 1, "", 1500}};
    check(refused([&] { core::saveEntry(ledger, card); }) && q("SELECT amount FROM split WHERE id = 32") == 1000,
          "the amount of a split's transfer line isn't changed from the other side");
    card.line->amount = 1000;
    card.date = "2024-05-02";
    check(refused([&] { core::saveEntry(ledger, card); }), "nor its date");
    card.date = "2024-05-01";
    card.payee = "Employer";
    card.memo = "from pay";
    core::saveEntry(ledger, card);
    check(q("SELECT count(*) FROM txn WHERE id = 31 AND payee = 'Employer' AND memo = 'from pay'") == 1
              && q("SELECT count(*) FROM txn WHERE id = 30 AND payee = 'Paycheck'") == 1,
          "but its payee and memo do, leaving the split's own payee");
    check(refused([&] { core::deleteEntry(ledger, 31); }) && q("SELECT count(*) FROM txn WHERE id = 31") == 1,
          "and it isn't deleted from there");
    core::Entry paycheck{30, 1, "2024-05-03", "", "Paycheck", "", std::nullopt};
    core::saveEntry(ledger, paycheck);
    check(q("SELECT count(*) FROM txn WHERE id = 31 AND date = '2024-05-03'") == 1,
          "the split's date carries to the other side of its transfer line");
    core::deleteEntry(ledger, 30);
    check(q("SELECT count(*) FROM txn WHERE id IN (30, 31)") == 0, "deleting the split deletes that other side");

    // An unpaired transfer from the import: once it becomes a category,
    // it leaves the review list.
    ledger.write([](Database& d) {
        d.exec("INSERT INTO txn (id, account_id, date, payee) VALUES (40, 1, '2024-06-01', 'Lost');"
               "INSERT INTO split (id, txn_id, seq, transfer_account_id, amount) VALUES (40, 40, 0, 2, -700);"
               "INSERT INTO review (kind, txn_id, split_id, state, detail) "
               "VALUES ('unpaired_transfer', 40, 40, '2 -700', 'line 0');");
    }, Ledger::Mode::Bulk);
    core::Entry lost{40, 1, "2024-06-01", "", "Lost", "", core::EntryLine{1, std::nullopt, "", -700}};
    core::saveEntry(ledger, lost);
    check(q("SELECT resolved FROM review WHERE split_id = 40") == 1 && ledger.violations().empty(),
          "an unpaired transfer given a category leaves the review list");

    // Categories created as typed, with any missing parent.
    const auto tires = core::createCategory(ledger, "Car:Tires", "expense");
    check(tires > 0 && q("SELECT count(*) FROM category WHERE name IN ('Car', 'Tires')") == 2
              && core::createCategory(ledger, "car:tires", "expense") == tires,
          "a category path creates its missing parents, and finds what exists");
    check(refused([&] { core::createCategory(ledger, "Car:", "expense"); }), "an empty name is refused");
    check(ledger.violations().empty(), "the ledger is clean afterwards");
}

// The phase 3b steps 1-3 review, step 1: two ledgers with the same name,
// and a ledger replaced at the same path, each get their own backups; each
// ledger keeps its newest ten.
void testBackupIdentity()
{
    namespace fs = std::filesystem;
    using namespace std::chrono;
    const fs::path dir = fs::temp_directory_path() / "hasten-backup-identity-test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path backups = dir / "Backups";
    // A ledger with one account, named to tell its copies apart.
    const auto make = [](const fs::path& path, const std::string& marker) {
        fs::remove(path);
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        ledger.write([&](Database& d) {
            d.prepare("INSERT INTO account (name, kind) VALUES (?1, 'bank')").bind(1, marker).run();
        });
    };
    const auto backup = [](const fs::path& path, year_month_day day) {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        return dailyBackup(db, path, day);
    };
    const auto holds = [](const fs::path& copy) {
        if (copy.empty() || !fs::exists(copy))
            return std::string("(no copy)");
        Database db(core::utf8Path(copy), Database::Mode::Inspect);
        auto query = db.prepare("SELECT group_concat(name) FROM account");
        return query.step() ? query.text(0) : std::string{};
    };

    // Two ledgers named alike in one folder.
    make(dir / "Home.hasten", "first");
    make(dir / "Home.db", "second");
    const auto a = backup(dir / "Home.hasten", 2026y / December / 1);
    const auto b = backup(dir / "Home.db", 2026y / December / 1);
    check(!a.empty() && !b.empty() && a != b, "two ledgers with the same name each get today's backup");
    check(holds(a) == "first" && holds(b) == "second", "and each backup holds its own ledger");
    check(backup(dir / "Home.hasten", 2026y / December / 1).empty()
              && backup(dir / "Home.db", 2026y / December / 1).empty(),
          "a second open the same day still makes no copy");

    // A new ledger in place of the first, the same day.
    make(dir / "Home.hasten", "replacement");
    const auto c = backup(dir / "Home.hasten", 2026y / December / 1);
    check(!c.empty() && holds(c) == "replacement", "a ledger replaced at the same path gets its own backup");
    check(holds(a) == "first", "leaving the old ledger's backup as it was");

    // Each keeps its own newest ten.
    for (int day = 2; day <= 14; ++day) {
        backup(dir / "Home.hasten", 2026y / December / day);
        backup(dir / "Home.db", 2026y / December / day);
    }
    std::map<std::string, int> kept;
    for (const auto& entry : fs::directory_iterator(backups))
        ++kept[holds(entry.path())];
    check(kept["replacement"] == 10 && kept["second"] == 10,
          "each ledger keeps its newest ten copies, whatever the other has");
    fs::remove_all(dir);
}

// Re-review: a file in Backups whose ledger can't be told, an unrelated
// database or a copy from before identities, isn't this ledger's. It's
// neither taken as today's copy nor rotated away; this ledger still keeps
// ten restorable copies of its own.
void testBackupUnidentified()
{
    namespace fs = std::filesystem;
    using namespace std::chrono;
    const fs::path dir = fs::temp_directory_path() / "hasten-backup-unidentified-test";
    fs::remove_all(dir);
    fs::create_directories(dir / "Backups");
    const auto contents = [](const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const fs::path unrelated = dir / "Backups" / "Home 2026-12-01.hasten";
    const fs::path legacy = dir / "Backups" / "Home 2026-11-30.hasten";
    {
        Database other(core::utf8Path(unrelated));
        other.exec("PRAGMA journal_mode = DELETE; CREATE TABLE notes (text TEXT); INSERT INTO notes VALUES ('mine');");
    }
    {
        Database old(core::utf8Path(legacy));
        Ledger ledger(old);
        old.exec("PRAGMA journal_mode = DELETE; DROP TABLE ledger_identity; PRAGMA user_version = 3;");
    }
    const auto unrelatedBefore = contents(unrelated), legacyBefore = contents(legacy);
    check(!unrelatedBefore.empty() && !legacyBefore.empty(), "the unidentified files are set up");

    const fs::path home = dir / "Home.hasten";
    std::vector<fs::path> made;
    for (int day = 1; day <= 12; ++day) {
        Database db(core::utf8Path(home));
        Ledger ledger(db);
        made.push_back(dailyBackup(db, home, 2026y / December / day));
    }
    check(!made.front().empty() && made.front() != unrelated,
          "an unrelated database with today's name isn't taken as today's copy");
    check(contents(unrelated) == unrelatedBefore, "an unrelated database survives rotation unchanged");
    check(contents(legacy) == legacyBefore, "so does a copy from before identities");
    int restorable = 0;
    for (const auto& entry : fs::directory_iterator(dir / "Backups")) {
        if (entry.path() == unrelated || entry.path() == legacy)
            continue;
        try {
            Database copy(core::utf8Path(entry.path()), Database::Mode::Inspect);
            Ledger opened(copy);
            ++restorable;
        } catch (const std::exception&) {
        }
    }
    check(restorable == 10, "and the ledger keeps ten restorable copies of its own");
    fs::remove_all(dir);
}

// The phase 3b steps 1-3 review, steps 2 and 3: what the register must
// never lose or break on the other side of a transfer. Each finding has its
// own ledger, so one failing doesn't hide another.
namespace review {
bool refused(const std::function<void()>& act)
{
    try {
        act();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

// Everything about a transaction that could be lost: its account, date,
// payee, number, memo, cleared state, lines, tags and download match.
std::string dump(Database& db, std::int64_t txn)
{
    auto query = db.prepare(
        "SELECT t.account_id || '|' || t.date || '|' || t.payee || '|' || t.num || '|' || t.memo || '|' || t.cleared "
        "|| '|' || (SELECT group_concat(ifnull(category_id, '-') || ':' || ifnull(transfer_account_id, '-') || ':' "
        "|| ifnull(partner_id, '-') || ':' || memo || ':' || amount, ',') FROM split WHERE txn_id = t.id) "
        "|| '|' || (SELECT count(*) FROM split_tag JOIN split ON split.id = split_id WHERE txn_id = t.id) "
        "|| '|' || (SELECT count(*) FROM feed_match WHERE txn_id = t.id) FROM txn t WHERE t.id = ?1");
    query.bind(1, txn);
    return query.step() ? query.text(0) : std::string("(gone)");
}

// A transfer from checking (50) to the card (51), whose card side is
// reconciled, numbered, has its own memo, payee and date, is tagged, and
// is matched to a download; and a savings account to move it to.
void seedTransfer(Ledger& ledger)
{
    setUp(ledger);
    ledger.write([](Database& d) {
        d.exec("INSERT INTO account (id, name, kind) VALUES (4, 'Savings', 'bank');"
               "INSERT INTO tag (id, name) VALUES (1, 'Trip');"
               "INSERT INTO txn (id, account_id, date, payee) VALUES (50, 1, '2024-07-01', 'Pay card');"
               "INSERT INTO txn (id, account_id, date, payee, num, memo, cleared) "
               "  VALUES (51, 2, '2024-07-02', 'PAYMENT THANK YOU', '77', 'statement', 2);"
               "INSERT INTO split (id, txn_id, seq, transfer_account_id, partner_id, amount) VALUES "
               "  (50, 50, 0, 2, 51, -9000), (51, 51, 0, 1, 50, 9000);"
               "INSERT INTO split_tag VALUES (51, 1);"
               "INSERT INTO feed_item (id, account_id, provider, provider_txn_id, posted, amount, raw) "
               "  VALUES (1, 2, 'test', 'x1', '2024-07-02', 9000, '{}');"
               "INSERT INTO feed_match VALUES (1, 51);");
    });
}
} // namespace review

// Phase 3b step 4: a split saved from its Split window. Each line keeps
// its own transfer in step; lines left out go with their other sides; the
// order is the window's. Checked after reopening.
// Undo and redo (step 6): one user action at a time, in order, with both
// sides of a transfer, tags, review items and bank matches; refused undo
// changes nothing; it all survives a restart.
void testUndoRedo()
{
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / "hasten-undo.hasten";
    fs::remove(path);
    // Every row of what undo touches, to compare whole states.
    const auto state = [](Database& db) {
        std::string all;
        for (const char* sql :
             {"SELECT group_concat(id || account_id || date || payee || memo, ';') FROM (SELECT * FROM txn ORDER BY id)",
              "SELECT group_concat(id || '/' || txn_id || '/' || seq || '/' || ifnull(category_id, '-') || '/' || "
              "ifnull(transfer_account_id, '-') || '/' || ifnull(partner_id, '-') || '/' || amount || memo, ';') FROM "
              "(SELECT * FROM split ORDER BY id)",
              "SELECT group_concat(split_id || '/' || tag_id, ';') FROM (SELECT * FROM split_tag ORDER BY split_id)",
              "SELECT group_concat(id || kind || ifnull(txn_id, '-') || resolved, ';') FROM (SELECT * FROM review ORDER BY id)",
              "SELECT group_concat(feed_item_id || '/' || txn_id, ';') FROM feed_match",
              "SELECT group_concat(payee, ';') FROM (SELECT * FROM memorized_payee ORDER BY id)",
              "SELECT group_concat(name, ';') FROM (SELECT * FROM category ORDER BY id)"}) {
            auto query = db.prepare(sql);
            all += (query.step() && !query.isNull(0) ? query.text(0) : std::string()) + " | ";
        }
        return all;
    };
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        check(!core::nextUndo(db) && !core::nextRedo(db), "a new ledger has nothing to undo or redo");
        bool threw = false;
        try {
            core::undo(ledger);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "undo with nothing to undo says so");
        setUp(ledger); // Itself a change that could be undone.

        // 1. A new transfer: undo takes back both sides and the memorized
        //    payee; redo puts them back as they were, same IDs.
        const auto empty = state(db);
        const auto id = core::saveEntry(ledger, core::Entry{0, 1, "2024-05-01", "", "Card payment", "may",
                                                            core::EntryLine{std::nullopt, 2, "", -5000}});
        const auto recorded = state(db);
        const auto logged = db.queryInt("SELECT count(*) FROM change_log");
        const auto step = core::nextUndo(db);
        check(step && step->description == "new transaction Card payment, 2024-05-01" && step->transactions.size() == 2
                  && step->transactions.front() == id,
              "the next undo names the new transaction and both sides");
        core::undo(ledger);
        check(state(db) == empty, "undo takes back both sides of a transfer and its memorized payee");
        check(core::nextRedo(db) && core::nextUndo(db)->transactions.empty(),
              "then it can be redone, and the next undo is the setup before it");
        core::redo(ledger);
        check(state(db) == recorded, "redo puts back both sides as they were, with the same IDs");
        check(db.queryInt("SELECT count(*) FROM change_log") == logged, "undo and redo aren't logged again");

        // 2. In order: a change, then a deletion with its tag, review item
        //    and bank match, each undone newest first and redone oldest first.
        ledger.write([](Database& d) {
            d.exec("INSERT INTO tag (id, name) VALUES (1, 'Trip');"
                   "INSERT INTO txn (id, account_id, date, payee) VALUES (50, 1, '2024-06-01', 'Hotel');"
                   "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (50, 50, 0, 1, -9000), "
                   "(51, 50, 1, NULL, -1000);"
                   "INSERT INTO split_tag (split_id, tag_id) VALUES (50, 1);"
                   "INSERT INTO review (id, kind, txn_id) VALUES (7, 'possible_duplicate', 50);"
                   "INSERT INTO feed_item (id, account_id, provider, provider_txn_id, posted, amount, raw) VALUES "
                   "(1, 1, 'test', 'x', '2024-06-02', -10000, '{}');"
                   "INSERT INTO feed_match (feed_item_id, txn_id) VALUES (1, 50);");
        }, Ledger::Mode::Bulk);
        const auto imported = state(db);
        core::saveEntry(ledger, core::Entry{50, 1, "2024-06-01", "", "Grand Hotel", "", std::nullopt});
        const auto renamed = state(db);
        check(core::nextUndo(db)->description == "change to Grand Hotel, 2024-06-01", "a change is named by its transaction");
        core::deleteEntry(ledger, 50);
        const auto deleted = state(db);
        check(core::nextUndo(db)->description == "deleted transaction Grand Hotel, 2024-06-01", "a deletion is named");
        core::undo(ledger);
        check(state(db) == renamed, "undoing a deletion brings back its lines, tag, review item and bank match");
        core::undo(ledger);
        check(state(db) == imported, "then the change before it");
        core::undo(ledger);
        check(db.queryInt("SELECT count(*) FROM txn WHERE payee = 'Card payment'") == 0
                  && db.queryInt("SELECT count(*) FROM txn WHERE id = 50") == 1,
              "then the transfer before that, leaving what was imported (not in the history)");
        core::redo(ledger);
        check(state(db) == imported, "redo goes oldest first: the transfer");
        core::redo(ledger);
        check(state(db) == renamed, "then the change");
        core::redo(ledger);
        check(state(db) == deleted, "then the deletion");
        check(!core::nextRedo(db), "until nothing is left to redo");

        // 3. A new change after undo: what was undone can't be redone, and
        //    undo passes over it.
        core::undo(ledger); // The deletion.
        core::saveEntry(ledger, core::Entry{0, 1, "2024-07-01", "", "Bakery", "", core::EntryLine{1, std::nullopt, "", -300}});
        check(!core::nextRedo(db), "a new change abandons what was undone");
        core::undo(ledger); // The bakery.
        check(core::nextUndo(db)->description == "change to Grand Hotel, 2024-06-01",
              "undo passes over the abandoned deletion");
        check(core::nextRedo(db)->description == "new transaction Bakery, 2024-07-01", "and redo offers only the bakery");

        // 4. A refused undo changes nothing: a category deleted, then its ID
        //    taken by an import, can't come back.
        core::redo(ledger); // The bakery again.
        ledger.write([](Database& d) { d.exec("INSERT INTO category (id, name, kind) VALUES (9, 'Gifts', 'expense');"); });
        ledger.write([](Database& d) { d.exec("DELETE FROM category WHERE id = 9;"); });
        ledger.write([](Database& d) { d.exec("INSERT INTO category (id, name, kind) VALUES (9, 'Taken', 'expense');"); },
                     Ledger::Mode::Bulk);
        const auto before = state(db);
        const auto undoable = core::nextUndo(db);
        threw = false;
        try {
            core::undo(ledger);
        } catch (const std::exception&) {
            threw = true;
        }
        check(threw && state(db) == before && core::nextUndo(db)->group == undoable->group && !core::nextRedo(db),
              "an undo that can't be done is refused, changing nothing");
        ledger.write([](Database& d) { d.exec("DELETE FROM category WHERE id = 9;"); }, Ledger::Mode::Bulk);
        core::undo(ledger);
        check(db.queryInt("SELECT count(*) FROM category WHERE id = 9 AND name = 'Gifts'") == 1, "once it can, it's done");
        check(core::nextUndo(db)->description == "new category Gifts", "a category change is named");
        core::undo(ledger);
    }
    // 5. Across a restart: what can be undone and redone carries on.
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        const auto redoable = core::nextRedo(db);
        check(redoable && redoable->description == "new category Gifts", "what can be redone survives a restart");
        core::redo(ledger);
        check(db.queryInt("SELECT count(*) FROM category WHERE name = 'Gifts'") == 1, "and redoes after it");
        core::undo(ledger);
        core::undo(ledger); // The bakery.
        check(db.queryInt("SELECT count(*) FROM txn WHERE payee = 'Bakery'") == 0, "undo carries on after a restart too");
    }
    fs::remove(path); // Closed first: Windows can't remove an open file.
}

// The step 6 review: replay never overwrites a change made since outside
// the history, refuses a missing row, keeps everything (and its place in
// the history) when it refuses, and restores a category tree whole.
void testUndoConflicts()
{
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / "hasten-undo-conflicts.hasten";
    fs::remove(path);
    const auto refused = [](const std::function<void()>& act) {
        try {
            act();
        } catch (const std::exception&) {
            return true;
        }
        return false;
    };
    const auto txn = [](Database& db, std::int64_t id) {
        auto query = db.prepare("SELECT memo || '/' || cleared FROM txn WHERE id = ?1");
        query.bind(1, id);
        return query.step() ? query.text(0) : std::string("gone");
    };
    const auto kinds = [](Database& db) {
        auto query = db.prepare("SELECT group_concat(name || '=' || kind, ' ') FROM (SELECT * FROM category "
                                "WHERE id >= 10 ORDER BY id)");
        return query.step() ? query.text(0) : std::string();
    };
    const auto bulk = [](Ledger& ledger, const std::string& sql) {
        ledger.write([&](Database& d) { d.exec(sql); }, Ledger::Mode::Bulk);
    };
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        setUp(ledger);
        bulk(ledger, "INSERT INTO txn (id, account_id, date, payee) VALUES (60, 1, '2024-01-05', 'A'), "
                     "(61, 1, '2024-01-06', 'B');"
                     "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (60, 60, 0, 1, -100), "
                     "(61, 61, 0, 1, -200);");

        // 1. Undo writes only what the action changed: a later bulk change
        //    to another column (a reconciliation) stays.
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'note' WHERE id = 60"); });
        bulk(ledger, "UPDATE txn SET cleared = 2 WHERE id = 60");
        core::undo(ledger);
        check(txn(db, 60) == "/2", "undo keeps a later change to another column");
        core::redo(ledger);
        check(txn(db, 60) == "note/2", "and so does redo");

        // 2. The same column changed since: refused, nothing changed, still
        //    next to undo.
        bulk(ledger, "UPDATE txn SET memo = 'imported' WHERE id = 60");
        const auto next = core::nextUndo(db)->group;
        check(refused([&] { core::undo(ledger); }) && txn(db, 60) == "imported/2" && core::nextUndo(db)->group == next
                  && !core::nextRedo(db),
              "undo of a column changed since is refused, changing nothing");
        bulk(ledger, "UPDATE txn SET memo = 'note' WHERE id = 60");

        // 3. In one action of two rows, the conflict on the row put back
        //    second leaves the first as it was too.
        ledger.write([](Database& d) {
            d.exec("UPDATE txn SET memo = 'b1' WHERE id = 61; UPDATE txn SET memo = 'a1' WHERE id = 60;");
        });
        bulk(ledger, "UPDATE txn SET memo = 'b2' WHERE id = 61");
        check(refused([&] { core::undo(ledger); }) && txn(db, 60) == "a1/2" && txn(db, 61) == "b2/0",
              "a conflict partway through an action rolls back the rows before it");
        bulk(ledger, "UPDATE txn SET memo = 'b1' WHERE id = 61");
        core::undo(ledger);
        check(txn(db, 60) == "note/2" && txn(db, 61) == "/0", "once the conflict is gone, the whole action is undone");

        // 4. Redo of a row deleted since: refused, and still to redo.
        bulk(ledger, "DELETE FROM txn WHERE id = 61");
        check(refused([&] { core::redo(ledger); }) && txn(db, 61) == "gone" && core::nextRedo(db),
              "redo of a row deleted since is refused and stays to redo");

        // 5. Undoing a new transaction changed since: refused.
        const auto id = core::saveEntry(ledger, core::Entry{0, 1, "2024-02-01", "", "C", "", core::EntryLine{1, std::nullopt, "", -5}});
        bulk(ledger, "UPDATE txn SET cleared = 1 WHERE id = " + std::to_string(id));
        check(refused([&] { core::undo(ledger); }) && txn(db, id) == "/1", "undoing a transaction cleared since is refused");
        bulk(ledger, "UPDATE txn SET cleared = 0 WHERE id = " + std::to_string(id));
        core::undo(ledger);
        check(txn(db, id) == "gone", "and done once it's as recorded again");

        // 7. Something added since that depends on a row, a bank match or a
        //    tag, refuses a replay that would delete the row (and it with
        //    it). The rows put back before the refusal come back too.
        const auto match = core::saveEntry(ledger, core::Entry{0, 1, "2024-03-01", "", "Matched", "",
                                                               core::EntryLine{1, std::nullopt, "", -7}});
        bulk(ledger, "INSERT INTO feed_item (id, account_id, provider, provider_txn_id, posted, amount, raw) VALUES "
                     "(5, 1, 'test', 'm', '2024-03-01', -7, '{}');"
                     "INSERT INTO feed_match (feed_item_id, txn_id) VALUES (5, " + std::to_string(match) + ");");
        auto group = core::nextUndo(db)->group;
        check(refused([&] { core::undo(ledger); }) && db.queryInt("SELECT count(*) FROM feed_match WHERE feed_item_id = 5") == 1
                  && db.queryInt("SELECT count(*) FROM memorized_payee WHERE payee = 'Matched'") == 1
                  && core::nextUndo(db)->group == group,
              "undo is refused when a bank match added since would go with the transaction, changing nothing");
        bulk(ledger, "DELETE FROM feed_match WHERE feed_item_id = 5");
        core::undo(ledger);
        check(txn(db, match) == "gone", "and done once the match is gone");
        const auto tagged = core::saveEntry(ledger, core::Entry{0, 1, "2024-03-02", "", "Tagged", "",
                                                                core::EntryLine{1, std::nullopt, "", -8}});
        bulk(ledger, "INSERT INTO tag (id, name) VALUES (5, 'Later');"
                     "INSERT INTO split_tag (split_id, tag_id) SELECT id, 5 FROM split WHERE txn_id = " + std::to_string(tagged));
        check(refused([&] { core::undo(ledger); }) && txn(db, tagged) == "/0"
                  && db.queryInt("SELECT count(*) FROM split_tag WHERE tag_id = 5") == 1,
              "undo is refused when a tag added since would go with the line");
        bulk(ledger, "DELETE FROM split_tag WHERE tag_id = 5");
        core::undo(ledger);
        // Redo of a deletion, with a match added after it was undone.
        const auto redone = core::saveEntry(ledger, core::Entry{0, 1, "2024-03-03", "", "Redone", "",
                                                                core::EntryLine{1, std::nullopt, "", -9}});
        core::deleteEntry(ledger, redone);
        core::undo(ledger);
        bulk(ledger, "INSERT INTO feed_match (feed_item_id, txn_id) VALUES (5, " + std::to_string(redone) + ");");
        group = core::nextRedo(db)->group;
        check(refused([&] { core::redo(ledger); }) && txn(db, redone) == "/0"
                  && db.queryInt("SELECT count(*) FROM feed_match WHERE feed_item_id = 5") == 1
                  && core::nextRedo(db)->group == group,
              "redo of a deletion is refused when a match added since would go with it, and stays to redo");
        bulk(ledger, "DELETE FROM feed_match WHERE feed_item_id = 5");
        core::redo(ledger);
        check(txn(db, redone) == "gone", "and done once the match is gone");

        // 8. A different transaction that took the same ID isn't the one an
        //    action changed: undo and redo of it are refused, and stay so
        //    even if it's made to look like the original again, as nothing
        //    can tell the two apart.
        const auto make = [&](int row) {
            const auto n = std::to_string(row);
            bulk(ledger, "INSERT INTO txn (id, account_id, date, payee) VALUES (" + n + ", 1, '2024-04-01', 'Original');"
                         "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (" + n + ", " + n + ", 0, 1, -100);");
        };
        const auto replace = [&](int row, const char* memo) {
            const auto n = std::to_string(row);
            bulk(ledger, "DELETE FROM txn WHERE id = " + n + ";"
                         "INSERT INTO txn (id, account_id, date, payee, memo) VALUES (" + n + ", 1, '2024-09-09', "
                         "'Someone else', '" + memo + "');"
                         "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (" + n + ", " + n + ", 0, 1, -999);");
        };
        const auto restore = [&](int row, const char* memo) {
            const auto n = std::to_string(row);
            bulk(ledger, "DELETE FROM txn WHERE id = " + n + ";"
                         "INSERT INTO txn (id, account_id, date, payee, memo) VALUES (" + n + ", 1, '2024-04-01', "
                         "'Original', '" + memo + "');"
                         "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (" + n + ", " + n + ", 0, 1, -100);");
        };
        make(70);
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'changed' WHERE id = 70"); });
        replace(70, "changed");
        group = core::nextUndo(db)->group;
        check(refused([&] { core::undo(ledger); }) && txn(db, 70) == "changed/0" && core::nextUndo(db)->group == group,
              "undo of a change to a transaction whose ID another took is refused");
        restore(70, "changed");
        check(refused([&] { core::undo(ledger); }) && txn(db, 70) == "changed/0" && core::nextUndo(db)->group == group,
              "and still refused when it's made to look like the original again");
        make(71);
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'changed' WHERE id = 71"); });
        core::undo(ledger);
        check(txn(db, 71) == "/0", "another transaction's change undoes");
        replace(71, "");
        group = core::nextRedo(db)->group;
        check(refused([&] { core::redo(ledger); }) && txn(db, 71) == "/0" && core::nextRedo(db)->group == group,
              "redo of it is refused once another took its ID, and stays to redo");

        // 9. A transaction deleted in bulk and put back with the same ID and
        //    header but other lines is another purchase: undo and redo of a
        //    change older than that are refused, also after reopening. A
        //    reconciliation alone (test 1) still doesn't refuse.
        const auto seed = [&](std::int64_t first) {
            bulk(ledger, "DELETE FROM txn WHERE id = 80;"
                         "INSERT INTO txn (id, account_id, date, payee, memo) VALUES (80, 1, '2026-01-01', 'Shop', 'before');"
                         "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (80, 80, 0, 1, "
                         + std::to_string(first) + "), (81, 80, 1, 1, -50);");
        };
        const auto replaceSplits = [&](const char* memo) {
            bulk(ledger, std::string("DELETE FROM txn WHERE id = 80;"
                                     "INSERT INTO txn (id, account_id, date, payee, memo) VALUES (80, 1, '2026-01-01', 'Shop', '")
                             + memo + "');"
                                      "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (80, 80, 0, 1, -2000), "
                                      "(81, 80, 1, 1, -50);");
        };
        const auto total = [&] { return db.queryInt("SELECT sum(amount) FROM split WHERE txn_id = 80"); };
        seed(-100);
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'after' WHERE id = 80"); });
        replaceSplits("after");
        group = core::nextUndo(db)->group;
        check(refused([&] { core::undo(ledger); }) && txn(db, 80) == "after/0" && total() == -2050
                  && core::nextUndo(db)->group == group,
              "undo of a memo change is refused once the transaction was replaced in bulk, other lines and all");
        seed(-100);
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'after' WHERE id = 80"); });
        core::undo(ledger);
        check(txn(db, 80) == "before/0", "a later transaction's memo change undoes");
        replaceSplits("before");
        group = core::nextRedo(db)->group;
        check(refused([&] { core::redo(ledger); }) && txn(db, 80) == "before/0" && total() == -2050
                  && core::nextRedo(db)->group == group,
              "redo is refused too, and stays to redo");
        {
            Database again(core::utf8Path(path)); // As after a restart.
            Ledger reopened(again);
            check(refused([&] { core::redo(reopened); }) && total() == -2050 && core::nextRedo(again)->group == group,
                  "and after reopening");
        }

        // 10. INSERT OR REPLACE deletes the row it replaces too, and rows
        //     with two-column keys (prices, tags on lines) are told apart by
        //     both: deleting one in bulk doesn't block undo of another, and
        //     putting one back doesn't clear another's record.
        seed(-100);
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'after' WHERE id = 80"); });
        const auto orReplace = [&](const char* memo) {
            bulk(ledger, std::string("INSERT OR REPLACE INTO txn (id, account_id, date, payee, memo) VALUES "
                                     "(80, 1, '2026-01-01', 'Shop', '") + memo + "');"
                         "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (80, 80, 0, 1, -2000), "
                         "(81, 80, 1, 1, -50);");
        };
        orReplace("after");
        check(db.queryInt("SELECT group_id FROM outside_delete WHERE table_name = 'txn' AND row_key = '[80]'")
                  > core::nextUndo(db)->group,
              "INSERT OR REPLACE records the transaction it replaced");
        group = core::nextUndo(db)->group;
        check(refused([&] { core::undo(ledger); }) && txn(db, 80) == "after/0" && total() == -2050
                  && core::nextUndo(db)->group == group,
              "undo is refused after a transaction was replaced by INSERT OR REPLACE");
        seed(-100);
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'after' WHERE id = 80"); });
        core::undo(ledger);
        orReplace("before");
        group = core::nextRedo(db)->group;
        check(refused([&] { core::redo(ledger); }) && txn(db, 80) == "before/0" && total() == -2050
                  && core::nextRedo(db)->group == group,
              "and so is redo");

        // Prices: two days for one security.
        bulk(ledger, "INSERT INTO security (id, name) VALUES (9, 'Fund');"
                     "INSERT INTO price (security_id, date, price, source) VALUES "
                     "(9, '2026-01-01', 1000000, 'manual'), (9, '2026-01-02', 2000000, 'manual');");
        const auto price = [&](const char* date) {
            auto query = db.prepare("SELECT price FROM price WHERE security_id = 9 AND date = ?1");
            query.bind(1, std::string(date));
            return query.step() ? query.integer(0) : -1;
        };
        ledger.write([](Database& d) { d.exec("UPDATE price SET price = 1500000 WHERE security_id = 9 AND date = '2026-01-01'"); });
        bulk(ledger, "DELETE FROM price WHERE security_id = 9 AND date = '2026-01-02'");
        core::undo(ledger);
        check(price("2026-01-01") == 1000000, "deleting another day's price in bulk doesn't block undo of this one's");
        core::redo(ledger);
        check(price("2026-01-01") == 1500000, "or redo");
        bulk(ledger, "DELETE FROM price WHERE security_id = 9 AND date = '2026-01-01';"
                     "INSERT INTO price (security_id, date, price, source) VALUES (9, '2026-01-01', 1500000, 'import');"
                     "INSERT INTO price (security_id, date, price, source) VALUES (9, '2026-01-02', 2000000, 'import');");
        group = core::nextUndo(db)->group;
        check(refused([&] { core::undo(ledger); }) && price("2026-01-01") == 1500000 && core::nextUndo(db)->group == group,
              "but replacing the same day's price in bulk does");

        // Tags: B on a line in bulk, then A added normally.
        const auto line = std::to_string(db.queryInt("SELECT id FROM split WHERE txn_id = 80 AND seq = 0"));
        bulk(ledger, "INSERT INTO tag (id, name) VALUES (6, 'A'), (7, 'B');"
                     "INSERT INTO split_tag (split_id, tag_id) VALUES (" + line + ", 7);");
        ledger.write([&](Database& d) { d.exec("INSERT INTO split_tag (split_id, tag_id) VALUES (" + line + ", 6)"); });
        bulk(ledger, "DELETE FROM split_tag WHERE tag_id = 7");
        const auto tags = [&] { return db.queryInt("SELECT count(*) FROM split_tag WHERE split_id = " + line); };
        core::undo(ledger);
        check(tags() == 0, "removing another tag in bulk doesn't block undo of adding this one");
        core::redo(ledger);
        check(tags() == 1, "or redo");
        // A deleted in bulk with B; history puts nothing back of B's.
        bulk(ledger, "DELETE FROM split_tag WHERE tag_id = 6;"
                     "INSERT INTO split_tag (split_id, tag_id) VALUES (" + line + ", 6), (" + line + ", 7);"
                     "DELETE FROM split_tag WHERE tag_id = 7;");
        group = core::nextUndo(db)->group;
        check(refused([&] { core::undo(ledger); }) && tags() == 1 && core::nextUndo(db)->group == group,
              "but the same tag replaced in bulk does");
        check(db.queryInt("SELECT count(*) FROM outside_delete WHERE table_name = 'split_tag' AND row_key = '[" + line
                          + ",7]'") == 1,
              "each tag is recorded by its whole key");
        {
            Database again(core::utf8Path(path)); // As after a restart.
            Ledger reopened(again);
            check(refused([&] { core::undo(reopened); }) && core::nextUndo(again)->group == group,
                  "still refused after reopening");
        }
        // Putting one key back clears only its own record.
        bulk(ledger, "INSERT INTO price (security_id, date, price, source) VALUES (9, '2026-01-03', 3000000, 'manual')");
        ledger.write([](Database& d) { d.exec("DELETE FROM price WHERE security_id = 9 AND date = '2026-01-03'"); });
        core::undo(ledger); // The history puts the 3rd back: its own again.
        check(price("2026-01-03") == 3000000
                  && db.queryInt("SELECT count(*) FROM outside_delete WHERE table_name = 'price' AND row_key = '[9,\"2026-01-01\"]'") == 1,
              "the history putting one day's price back keeps another day's record");

        // 6. A category tree: a parent's kind carries to every subcategory;
        //    undo and redo restore the tree whole.
        ledger.write([](Database& d) {
            d.exec("INSERT INTO category (id, parent_id, name, kind) VALUES (10, NULL, 'Home', 'expense'), "
                   "(11, 10, 'Repairs', 'expense'), (12, 10, 'Garden', 'expense'), (13, 11, 'Roof', 'expense');");
        });
        ledger.write([](Database& d) { d.exec("UPDATE category SET kind = 'income' WHERE id = 10"); });
        check(kinds(db) == "Home=income Repairs=income Garden=income Roof=income", "a parent's kind carries down");
        core::undo(ledger);
        check(kinds(db) == "Home=expense Repairs=expense Garden=expense Roof=expense",
              "undo restores a parent's kind and every subcategory's");
        core::redo(ledger);
        check(kinds(db) == "Home=income Repairs=income Garden=income Roof=income", "and redo changes them all again");
        core::undo(ledger);
        check(refused([&] {
                  ledger.write([](Database& d) { d.exec("UPDATE category SET kind = 'income' WHERE id = 13"); });
              }),
              "a subcategory of a different kind is still refused");
    }
    // After reopening: a refused redo is still there, and the tree carries on.
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        check(core::nextRedo(db) && core::nextRedo(db)->description == "change to category Home", "what can be redone survives a restart");
        core::redo(ledger);
        check(kinds(db) == "Home=income Repairs=income Garden=income Roof=income", "redo after a restart");
        core::undo(ledger);
        check(kinds(db) == "Home=expense Repairs=expense Garden=expense Roof=expense", "undo after a restart");
    }
    fs::remove(path);
}

// A ledger made by an early development build of version 6, which kept a
// deleted row by one key column (row_id): opening it backs it up and
// converts it, keeping its records (one of a price as covering the
// security's every date) and its history.
void testEarlySixUpgrade()
{
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / "hasten-early-six.hasten";
    const auto clean = [&] {
        for (const auto& entry : fs::directory_iterator(path.parent_path()))
            if (entry.path().filename().string().rfind(path.filename().string(), 0) == 0)
                fs::remove(entry.path());
    };
    clean();
    const auto bulk = [](Ledger& ledger, const std::string& sql) {
        ledger.write([&](Database& d) { d.exec(sql); }, Ledger::Mode::Bulk);
    };
    std::int64_t memoGroup = 0;
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        bulk(ledger, "INSERT INTO account (id, name, kind) VALUES (1, 'Checking', 'bank');"
                     "INSERT INTO category (id, name, kind) VALUES (1, 'Food', 'expense');"
                     "INSERT INTO security (id, name) VALUES (9, 'Fund');"
                     "INSERT INTO price (security_id, date, price, source) VALUES (9, '2026-01-01', 1000000, 'manual');"
                     "INSERT INTO txn (id, account_id, date, payee) VALUES (91, 1, '2026-01-05', 'Shop');"
                     "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (91, 91, 0, 1, -100);");
        ledger.write([](Database& d) { d.exec("UPDATE price SET price = 1500000 WHERE security_id = 9"); });
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'after' WHERE id = 91"); });
        memoGroup = core::nextUndo(db)->group;
        // The early layout, with a record of a price and of another
        // transaction deleted after both changes: a version 6 file, before
        // migration 7's tables.
        db.exec("DROP TRIGGER IF EXISTS feed_link_pending_origin_match; "
                "DROP TRIGGER IF EXISTS feed_link_pending_origin_ignore; "
                "DROP TRIGGER feed_link_move_pending_insert; DROP TRIGGER feed_link_move_pending_update; "
                "DROP TRIGGER feed_link_unlink_pending; DROP TABLE feed_link_pending_origin; "
                "DROP TABLE feed_account_snapshot; DROP TABLE feed_sync_failure;"
                "DROP VIEW effective_feed_item; DROP TABLE feed_item_review; DROP TABLE feed_conflict; "
                "ALTER TABLE feed_item DROP COLUMN external_account_id;"
                "DROP TRIGGER release_void_download; DROP TABLE feed_match_state; DROP INDEX feed_match_txn;"
                "DROP TABLE feed_connection; DROP TABLE feed_sync; DROP TABLE feed_balance; DROP TABLE feed_account_ignore; DROP TABLE feed_link; DROP TABLE feed_ignore; DROP TABLE rename_rule; PRAGMA user_version = 6");
        std::vector<std::string> triggers;
        for (auto query = db.prepare("SELECT name FROM sqlite_schema WHERE type = 'trigger' AND name GLOB '*_outside_delete'");
             query.step();)
            triggers.push_back(query.text(0));
        for (const auto& name : triggers)
            db.exec("DROP TRIGGER " + name);
        db.exec("DROP TABLE outside_delete;"
                "CREATE TABLE outside_delete (table_name TEXT NOT NULL, row_id INTEGER NOT NULL, group_id INTEGER NOT NULL, "
                "PRIMARY KEY (table_name, row_id)) STRICT, WITHOUT ROWID;"
                "CREATE TRIGGER txn_outside_delete AFTER DELETE ON txn WHEN (SELECT logging = 0 AND indexing = 0 FROM "
                "session_state) BEGIN INSERT OR REPLACE INTO outside_delete (table_name, row_id, group_id) SELECT 'txn', "
                "OLD.id, group_id FROM session_state; END;"
                "INSERT INTO outside_delete SELECT 'price', 9, group_id + 1 FROM session_state;"
                "INSERT INTO outside_delete SELECT 'txn', 80, group_id + 1 FROM session_state;");
        check(triggers.size() == 15, "a version 6 ledger has a deletion trigger per logged table");
    }
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        check(fs::exists(fs::path(path.string() + ".before-upgrade-6")), "an early version 6 ledger is backed up first");
        check(db.queryInt("SELECT count(*) FROM pragma_table_info('outside_delete') WHERE name = 'row_id'") == 0
                  && db.queryInt("SELECT count(*) FROM sqlite_schema WHERE type = 'trigger' AND name GLOB '*_outside_delete'") == 23
                  && db.queryInt("PRAGMA user_version") == core::kSchemaVersion,
              "and converted to whole keys, every trigger in place");
        check(db.queryInt("SELECT count(*) FROM outside_delete WHERE (table_name, row_key) IN "
                          "(VALUES ('price', '[9,\"*\"]'), ('txn', '[80]'))") == 2,
              "its records kept, a price's as covering every date");
        check(core::nextUndo(db) && core::nextUndo(db)->group == memoGroup, "its history kept");
        core::undo(ledger);
        check(db.queryInt("SELECT count(*) FROM txn WHERE id = 91 AND memo = ''") == 1,
              "a change to a row it has no record of undoes");
        check([&] {
                  try {
                      core::undo(ledger);
                  } catch (const std::exception&) {
                      return db.queryInt("SELECT price FROM price WHERE security_id = 9") == 1500000;
                  }
                  return false;
              }(),
              "a price whose date the record lost is refused, changing nothing");
        bulk(ledger, "DELETE FROM txn WHERE id = 91");
        check(db.queryInt("SELECT count(*) FROM outside_delete WHERE table_name = 'txn' AND row_key = '[91]'") == 1,
              "and the new triggers record by whole key");
    }
    {
        Database db(core::utf8Path(path)); // Opened again: converted once.
        Ledger ledger(db);
        check(!fs::exists(fs::path(path.string() + ".before-upgrade-6-2")), "converted only once");
        const auto id = core::saveEntry(ledger, core::Entry{0, 1, "2026-02-01", "", "Cafe", "",
                                                            core::EntryLine{1, std::nullopt, "", -100}});
        core::undo(ledger);
        core::redo(ledger);
        check(db.queryInt("SELECT count(*) FROM txn WHERE id = " + std::to_string(id)) == 1, "undo and redo work after");
    }
    clean();
}

// Payee autofill: what a payee recalls, and memorizing new ones.
void testPayeeAutofill()
{
    Database db(":memory:");
    Ledger ledger(db);
    setUp(ledger);
    ledger.write([](Database& d) { d.exec("INSERT INTO tag (id, name) VALUES (1, 'Vacation');"); });
    // Lines recalled as "category/[transfer]/memo", the memo first.
    const auto recalled = [&](std::int64_t account, const std::string& payee) {
        const auto recall = core::recallPayee(db, account, payee);
        if (!recall)
            return std::string("none");
        std::string shown = recall->memo;
        for (const auto& line : recall->lines)
            shown += " | " + (line.category ? std::to_string(*line.category) : "-") + "/"
                     + (line.transfer ? "[" + std::to_string(*line.transfer) + "]" : "-") + "/" + line.memo;
        return shown;
    };
    const auto memorized = [&](const std::string& payee) {
        auto query = db.prepare(
            "SELECT p.memo || ifnull(' | ' || group_concat(ifnull(l.category_id, '-') || '/' || ifnull('[' || "
            "l.transfer_account_id || ']', '-') || '/' || l.memo, ' | '), '') FROM memorized_payee p "
            "LEFT JOIN (SELECT * FROM memorized_line ORDER BY seq) l ON l.memorized_id = p.id WHERE p.payee = ?1 "
            "GROUP BY p.id");
        query.bind(1, payee);
        return query.step() ? query.text(0) : std::string("none");
    };

    // A new payee is memorized with its transaction: memo and lines, no
    // amounts (the table has none).
    core::Entry market{0, 1, "2024-05-01", "", "Market", "weekly", core::EntryLine{1, std::nullopt, "food", -3000}};
    core::saveEntry(ledger, market);
    check(memorized("Market") == "weekly | 1/-/food", "a new payee is memorized with its memo and line");
    check(recalled(1, "market") == "weekly | 1/-/food", "a payee recalls its transaction, in any case");
    // Later ones recall the most recent transaction; the memorized payee
    // stays as it was first memorized.
    core::Entry again{0, 1, "2024-06-01", "", "Market", "", std::nullopt};
    again.lines = std::vector<core::EntryLine>{{2, std::nullopt, "", 5000}, {std::nullopt, 2, "card", -100}};
    core::saveEntry(ledger, again);
    check(recalled(1, "Market") == " | 2/-/ | -/[2]/card", "the most recent transaction is recalled, a split's every line");
    check(memorized("Market") == "weekly | 1/-/food", "a payee already memorized isn't changed");
    core::Entry older{0, 1, "2023-01-01", "", "Market", "old", core::EntryLine{1, std::nullopt, "", -1}};
    core::saveEntry(ledger, older);
    check(recalled(1, "Market") == " | 2/-/ | -/[2]/card", "by date, not by when it was entered");

    // In another account, its own transactions come first: the card side
    // of the transfer, going to checking, however old.
    check(recalled(2, "Market") == " | -/[1]/card", "the account's own side of a transfer is recalled: " + recalled(2, "Market"));
    core::saveEntry(ledger, core::Entry{0, 1, "2024-06-01", "", "Bakery", "new", core::EntryLine{1, std::nullopt, "", -5}});
    core::saveEntry(ledger, core::Entry{0, 2, "2020-01-01", "", "Bakery", "old", core::EntryLine{2, std::nullopt, "", -5}});
    check(recalled(2, "Bakery") == "old | 2/-/" && recalled(1, "Bakery") == "new | 1/-/",
          "the account's own transaction comes first, however old");
    // One dated after today comes after every one dated through today; a
    // payee with only future ones recalls those.
    core::saveEntry(ledger, core::Entry{0, 1, "2099-01-01", "", "Bakery", "future", core::EntryLine{2, std::nullopt, "", -5}});
    check(recalled(1, "Bakery") == "new | 1/-/", "a future transaction doesn't outrank one through today");
    core::saveEntry(ledger, core::Entry{0, 1, "2099-01-01", "", "Later", "planned", core::EntryLine{2, std::nullopt, "", -5}});
    check(recalled(1, "Later") == "planned | 2/-/", "a payee with only future transactions recalls them");

    // A payee only memorized, as imported from Quicken, recalls that; one
    // never seen recalls nothing.
    ledger.write([](Database& d) {
        d.exec("INSERT INTO memorized_payee (id, payee, memo) VALUES (50, 'Dentist', 'checkup');"
               "INSERT INTO memorized_line (memorized_id, seq, category_id, transfer_account_id, memo) VALUES "
               "(50, 0, 1, NULL, 'a'), (50, 1, NULL, 1, 'b');");
    });
    check(recalled(1, "dentist") == "checkup | 1/-/a | -/-/b", "a memorized payee with no transactions is recalled");
    check(recalled(2, "Dentist") == "checkup | 1/-/a | -/[1]/b", "its transfer, from another account");
    check(recalled(1, "Nobody") == "none" && recalled(1, "") == "none", "an unknown or empty payee recalls nothing");

    // Changing an existing transaction's payee to a new one memorizes it,
    // tags included.
    ledger.write([](Database& d) {
        d.exec("INSERT INTO txn (id, account_id, date, payee) VALUES (90, 1, '2024-07-01', 'Hotel');"
               "INSERT INTO split (id, txn_id, seq, category_id, amount) VALUES (90, 90, 0, 1, -20000);"
               "INSERT INTO split_tag (split_id, tag_id) VALUES (90, 1);");
    });
    core::Entry renamed{90, 1, "2024-07-01", "", "Inn", "", std::nullopt};
    core::saveEntry(ledger, renamed);
    check(memorized("Inn") == " | 1/-/" && db.queryInt("SELECT count(*) FROM memorized_line_tag t JOIN memorized_line l "
                                                        "ON l.id = t.line_id JOIN memorized_payee p ON p.id = l.memorized_id "
                                                        "WHERE p.payee = 'Inn' AND t.tag_id = 1") == 1,
          "a payee given to an existing transaction is memorized, with its lines' tags");
    // No payee, nothing memorized.
    const auto before = db.queryInt("SELECT count(*) FROM memorized_payee");
    core::saveEntry(ledger, core::Entry{0, 1, "2024-08-01", "", "", "", core::EntryLine{1, std::nullopt, "", -1}});
    check(db.queryInt("SELECT count(*) FROM memorized_payee") == before, "a transaction with no payee memorizes nothing");
    // Memorizing is part of the same change, so undo takes both back.
    check(db.queryInt("SELECT count(DISTINCT group_id) FROM change_log WHERE group_id = (SELECT group_id FROM change_log "
                      "WHERE table_name = 'memorized_payee' AND row_id = (SELECT id FROM memorized_payee WHERE payee = 'Inn'))"
                      " AND table_name = 'txn'") == 1,
          "a payee is memorized in the same change as its transaction");
}

void testSplitEntries()
{
    namespace fs = std::filesystem;
    using review::refused;
    const fs::path path = fs::temp_directory_path() / "hasten-split-entries.hasten";
    fs::remove(path);
    // Each line in order: category or [account], amount, memo; and for a
    // transfer, its other side's account and amount.
    const auto shape = [](Database& db, std::int64_t txn) {
        auto query = db.prepare(
            "SELECT group_concat(ifnull(s.category_id, '[' || s.transfer_account_id || ']') || ' ' || s.amount || ' '"
            " || s.memo || ifnull(' -> ' || pt.account_id || ' ' || p.amount, ''), ', ') FROM "
            "(SELECT * FROM split WHERE txn_id = ?1 ORDER BY seq) s "
            "LEFT JOIN split p ON p.id = s.partner_id LEFT JOIN txn pt ON pt.id = p.txn_id");
        query.bind(1, txn);
        return query.step() ? query.text(0) : std::string();
    };
    const auto lineIds = [](Database& db, std::int64_t txn) {
        std::vector<std::int64_t> ids;
        for (auto q = db.prepare("SELECT id FROM split WHERE txn_id = " + std::to_string(txn) + " ORDER BY seq"); q.step();)
            ids.push_back(q.integer(0));
        return ids;
    };
    std::int64_t id = 0;
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        setUp(ledger);
        ledger.write([](Database& d) { d.exec("INSERT INTO account (id, name, kind) VALUES (4, 'Savings', 'bank');"); });
        // A new split: groceries, a card payment and a refund.
        core::Entry entry{0, 1, "2024-06-01", "", "Market", "", std::nullopt};
        entry.lines = std::vector<core::EntryLine>{{1, std::nullopt, "food", -3000},
                                                   {std::nullopt, 2, "card", -5000},
                                                   {1, std::nullopt, "refund", 700}};
        id = core::saveEntry(ledger, entry);
        check(shape(db, id) == "1 -3000 food, [2] -5000 card -> 2 5000, 1 700 refund", "a new split, with its transfer's other side");
        check(db.queryInt("SELECT sum(amount) FROM split WHERE txn_id = " + std::to_string(id)) == -7300,
              "its total is its lines'");

        // Changed: the card line's amount, the refund gone, a transfer to
        // savings added first; the card's other side follows.
        auto ids = lineIds(db, id);
        entry.id = id;
        entry.lines = std::vector<core::EntryLine>{{std::nullopt, 4, "save", -1000, 0},
                                                   {1, std::nullopt, "food", -3000, ids[0]},
                                                   {std::nullopt, 2, "card", -6000, ids[1]}};
        core::saveEntry(ledger, entry);
        check(shape(db, id) == "[4] -1000 save -> 4 1000, 1 -3000 food, [2] -6000 card -> 2 6000",
              "lines change, go and are added, in the window's order");
        check(lineIds(db, id)[1] == ids[0] && lineIds(db, id)[2] == ids[1], "a line kept keeps its identity");

        // A transfer line left out takes its other side with it.
        ids = lineIds(db, id);
        const auto cardSide = db.queryInt("SELECT p.txn_id FROM split s JOIN split p ON p.id = s.partner_id WHERE s.id = "
                                          + std::to_string(ids[2]));
        entry.lines = std::vector<core::EntryLine>{{std::nullopt, 4, "save", -1000, ids[0]},
                                                   {1, std::nullopt, "food", -3000, ids[1]}};
        core::saveEntry(ledger, entry);
        check(db.queryInt("SELECT count(*) FROM txn WHERE id = " + std::to_string(cardSide)) == 0,
              "a transfer line removed takes its other side");

        // A line whose other side is reconciled can't be removed or moved;
        // nothing changes.
        ids = lineIds(db, id);
        ledger.write([&](Database& d) {
            d.exec("UPDATE txn SET cleared = 2 WHERE id = (SELECT p.txn_id FROM split s JOIN split p ON p.id = s.partner_id "
                   "WHERE s.id = " + std::to_string(ids[0]) + ")");
        });
        const auto before = shape(db, id);
        entry.lines = std::vector<core::EntryLine>{{1, std::nullopt, "food", -3000, ids[1]}};
        check(refused([&] { core::saveEntry(ledger, entry); }) && shape(db, id) == before,
              "a line whose other side is reconciled isn't removed");
        entry.lines = std::vector<core::EntryLine>{{std::nullopt, 2, "save", -1000, ids[0]}, {1, std::nullopt, "food", -3000, ids[1]}};
        check(refused([&] { core::saveEntry(ledger, entry); }) && shape(db, id) == before, "nor moved");
        // A new line to the account itself, a line that isn't this
        // transaction's, and no lines at all are refused.
        entry.lines = std::vector<core::EntryLine>{{std::nullopt, 4, "save", -1000, ids[0]}, {std::nullopt, 1, "self", -5, 0}};
        check(refused([&] { core::saveEntry(ledger, entry); }) && shape(db, id) == before, "a new line to its own account is refused");
        entry.lines = std::vector<core::EntryLine>{{std::nullopt, 4, "save", -1000, ids[0]}, {1, std::nullopt, "x", -5, 999999}};
        check(refused([&] { core::saveEntry(ledger, entry); }) && shape(db, id) == before, "a line from elsewhere is refused");
        entry.lines = std::vector<core::EntryLine>{};
        check(refused([&] { core::saveEntry(ledger, entry); }) && shape(db, id) == before, "a split with no lines is refused");
        // A line named twice would leave out, and so delete, the other line
        // and its transfer's other side: refused, with nothing changed. New
        // lines, all ID 0, are fine.
        {
            core::Entry small{0, 1, "2024-06-02", "", "Small", "", std::nullopt};
            small.lines = std::vector<core::EntryLine>{{1, std::nullopt, "", -100}, {std::nullopt, 2, "", -200}};
            small.id = core::saveEntry(ledger, small);
            const auto smallIds = lineIds(db, small.id);
            const auto smallBefore = shape(db, small.id);
            const auto sides = db.queryInt("SELECT count(*) FROM txn");
            small.lines = std::vector<core::EntryLine>{{1, std::nullopt, "", -100, smallIds[0]},
                                                       {1, std::nullopt, "", -100, smallIds[0]}};
            check(refused([&] { core::saveEntry(ledger, small); }) && shape(db, small.id) == smallBefore
                      && db.queryInt("SELECT count(*) FROM txn") == sides,
                  "a line named twice is refused, keeping every line and other side");
            core::deleteEntry(ledger, small.id);
        }

        // A date change reaches each transfer's other side, where they agreed.
        entry.date = "2024-06-03";
        entry.lines = std::nullopt;
        core::saveEntry(ledger, entry);
        check(db.queryInt("SELECT count(*) FROM txn t JOIN split p ON p.txn_id = t.id JOIN split s ON s.partner_id = p.id "
                          "WHERE s.txn_id = " + std::to_string(id) + " AND t.date = '2024-06-03'") == 1,
              "the date reaches a split line's other side");
        // Down to one line, it's a simple transaction again.
        ids = lineIds(db, id);
        entry.lines = std::vector<core::EntryLine>{{std::nullopt, 4, "save", -1000, ids[0]}};
        core::saveEntry(ledger, entry);
        check(shape(db, id) == "[4] -1000 save -> 4 1000", "one line left is a simple transaction");
        check(ledger.violations().empty(), "the ledger is clean afterwards");
    }
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        check(shape(db, id) == "[4] -1000 save -> 4 1000", "after reopening, as saved");
    }
    fs::remove(path);
}

// High: changing a transfer's account mustn't discard the other side's data.
void testTransferStatementRecord()
{
    using review::dump, review::refused;
    Database db(":memory:");
    Ledger ledger(db);
    review::seedTransfer(ledger);
    const auto card = dump(db, 51), checking = dump(db, 50);
    // Redirecting it to savings, making it a category, or deleting it would
    // lose the card side's statement record: refused, both unchanged.
    core::Entry entry{50, 1, "2024-07-01", "", "Pay card", "", core::EntryLine{std::nullopt, 4, "", -9000}};
    check(refused([&] { core::saveEntry(ledger, entry); }) && dump(db, 51) == card && dump(db, 50) == checking,
          "a transfer whose other side is reconciled and matched isn't redirected");
    entry.line = core::EntryLine{1, std::nullopt, "", -9000};
    check(refused([&] { core::saveEntry(ledger, entry); }) && dump(db, 51) == card && dump(db, 50) == checking,
          "nor made a category");
    check(refused([&] { core::deleteEntry(ledger, 50); }) && dump(db, 51) == card && dump(db, 50) == checking,
          "nor deleted");
    // Only cleared is enough, and so is only a download match.
    ledger.write([](Database& d) { d.exec("UPDATE txn SET cleared = 1 WHERE id = 51; DELETE FROM feed_match;"); });
    check(refused([&] { core::deleteEntry(ledger, 50); }), "a cleared other side keeps the transfer");
    ledger.write([](Database& d) { d.exec("UPDATE txn SET cleared = 0 WHERE id = 51; INSERT INTO feed_match VALUES (1, 51);"); });
    check(refused([&] { core::deleteEntry(ledger, 50); }), "so does a matched one");
    // With no statement record on the other side, a redirect moves it,
    // keeping its number, memo, payee, date and tags; it is never given a
    // download match in its new account.
    ledger.write([](Database& d) { d.exec("DELETE FROM feed_match;"); });
    entry.line = core::EntryLine{std::nullopt, 4, "", -9500};
    core::saveEntry(ledger, entry);
    check(dump(db, 51) == "4|2024-07-02|PAYMENT THANK YOU|77|statement|0|-:1:50::9500|1|0",
          "a redirect moves the other side, keeping its own details");
    check(ledger.violations().empty(), "the ledger is clean afterwards");
}

// High: a date-only or payee-only edit changes only that field on the other
// side, and only where the two sides agreed. Checked after reopening.
void testTransferPropagation()
{
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / "hasten-review-propagation.hasten";
    fs::remove(path);
    core::Entry entry{50, 1, "2024-07-01", "", "Pay card", "", std::nullopt};
    const auto other = [](Database& db) {
        auto query = db.prepare("SELECT date || ' ' || payee FROM txn WHERE id = 51");
        return query.step() ? query.text(0) : std::string();
    };
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        review::seedTransfer(ledger);
        entry.date = "2024-07-03";
        core::saveEntry(ledger, entry);
        check(other(db) == "2024-07-02 PAYMENT THANK YOU", "a date change leaves the other side's own date and payee");
        entry.payee = "Card payment";
        core::saveEntry(ledger, entry);
        check(other(db) == "2024-07-02 PAYMENT THANK YOU", "a payee change leaves the other side's own payee and date");
        // Where the sides agree, the field changed follows, and only it.
        ledger.write([](Database& d) { d.exec("UPDATE txn SET date = '2024-07-03', payee = 'Card payment' WHERE id = 51;"); });
        entry.date = "2024-07-04";
        core::saveEntry(ledger, entry);
        check(other(db) == "2024-07-04 Card payment", "a date change follows where the dates agreed");
        ledger.write([](Database& d) { d.exec("UPDATE txn SET date = '2024-07-05' WHERE id = 51;"); });
        entry.payee = "Card bill";
        core::saveEntry(ledger, entry);
        check(other(db) == "2024-07-05 Card bill", "a payee change follows, leaving a date that differs");
    }
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        check(other(db) == "2024-07-05 Card bill", "after reopening: the other side's date and payee");
        check(db.queryInt("SELECT count(*) FROM txn WHERE id = 50 AND date = '2024-07-04' AND payee = 'Card bill'") == 1,
              "after reopening: this side's");
    }
    fs::remove(path);
}

// Medium: an imported opening balance, a transfer to its own account, takes
// a memo change; a new transfer to its own account is still refused.
void testOpeningBalanceMemo()
{
    namespace fs = std::filesystem;
    using review::refused;
    const fs::path path = fs::temp_directory_path() / "hasten-review-opening.hasten";
    fs::remove(path);
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        setUp(ledger);
        ledger.write([](Database& d) {
            d.exec("INSERT INTO txn (id, account_id, date, payee) VALUES (60, 1, '2024-01-01', 'Opening Balance');"
                   "INSERT INTO split (id, txn_id, seq, transfer_account_id, amount) VALUES (60, 60, 0, 1, 100000);");
        });
        core::Entry opening{60, 1, "2024-01-01", "", "Opening Balance", "from Quicken",
                            core::EntryLine{std::nullopt, 1, "", 100000}};
        check(!refused([&] { core::saveEntry(ledger, opening); }), "an opening balance's memo can change");
        core::Entry self{0, 1, "2024-08-01", "", "Myself", "", core::EntryLine{std::nullopt, 1, "", 100}};
        check(refused([&] { core::saveEntry(ledger, self); }), "a new transfer to its own account is still refused");
        core::Entry made{0, 1, "2024-08-01", "", "Other", "", core::EntryLine{1, std::nullopt, "", 100}};
        made.id = core::saveEntry(ledger, made);
        made.line = core::EntryLine{std::nullopt, 1, "", 100};
        check(refused([&] { core::saveEntry(ledger, made); }), "and nor is changing a line into one");
    }
    {
        Database db(core::utf8Path(path));
        Ledger ledger(db);
        check(db.queryInt("SELECT count(*) FROM txn WHERE id = 60 AND memo = 'from Quicken'") == 1
                  && db.queryInt("SELECT amount FROM split WHERE id = 60") == 100000
                  && db.queryInt("SELECT transfer_account_id FROM split WHERE id = 60") == 1,
              "after reopening: the opening balance's memo, amount and account");
    }
    fs::remove(path);
}

// Medium: an amount whose opposite can't be stored is refused before any
// change; the largest that can, and its neighbors, are accepted. (The
// overflow itself shows under the sanitizers, in the checked build.)
void testTransferAmountLimits()
{
    using review::dump, review::refused;
    Database db(":memory:");
    Ledger ledger(db);
    setUp(ledger);
    constexpr auto min = std::numeric_limits<std::int64_t>::min();
    constexpr auto max = std::numeric_limits<std::int64_t>::max();
    core::Entry entry{0, 1, "2024-09-01", "", "Huge", "", core::EntryLine{std::nullopt, 2, "", min}};
    check(refused([&] { core::saveEntry(ledger, entry); }) && db.queryInt("SELECT count(*) FROM txn") == 0,
          "a new transfer of the smallest amount is refused, with nothing saved");
    for (const auto amount : {min + 1, max, max - 1}) {
        entry.id = 0;
        entry.line->amount = amount;
        entry.id = core::saveEntry(ledger, entry);
        check(db.queryInt("SELECT p.amount = -s.amount FROM split s JOIN split p ON p.id = s.partner_id "
                          "WHERE s.txn_id = " + std::to_string(entry.id)) == 1,
              "a transfer at the limit of what can be stored has its exact opposite");
        const auto before = dump(db, entry.id);
        entry.line->amount = min;
        check(refused([&] { core::saveEntry(ledger, entry); }) && dump(db, entry.id) == before,
              "changing a transfer to the smallest amount is refused, leaving both sides");
        core::deleteEntry(ledger, entry.id);
    }
    // Nor can an ordinary line have it: it couldn't be shown as a payment.
    core::Entry plain{0, 1, "2024-09-01", "", "Huge", "", core::EntryLine{1, std::nullopt, "", min}};
    check(refused([&] { core::saveEntry(ledger, plain); }), "a category line of the smallest amount is refused");
    check(ledger.violations().empty(), "the ledger is clean afterwards");
}

int main()
{
    testDailyBackup();
    testEntries();
    testEntryTransfers();
    testBackupIdentity();
    testBackupUnidentified();
    // Each finding of the steps 1-3 review is reported on its own, even if
    // another throws.
    using Test = std::pair<const char*, void (*)()>;
    for (const auto& [name, test] : {Test{"statement record", testTransferStatementRecord},
                                     Test{"propagation", testTransferPropagation},
                                     Test{"opening balance memo", testOpeningBalanceMemo},
                                     Test{"amount limits", testTransferAmountLimits},
                                     Test{"split entries", testSplitEntries},
                                     Test{"payee autofill", testPayeeAutofill},
                                     Test{"undo and redo", testUndoRedo},
                                     Test{"undo conflicts", testUndoConflicts},
                                     Test{"early version 6", testEarlySixUpgrade}}) {
        try {
            test();
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAILED: review test " << name << " threw: " << error.what() << '\n';
        }
    }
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
                         "INSERT INTO review (kind, txn_id, split_id, state) "
                         "SELECT 'unpaired_transfer', 13, id, '2 -2500' FROM split WHERE txn_id = 13;");
              }) == "",
              "an unpaired transfer on the review list is saved");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE txn SET memo = 'checked' WHERE id = 13"); }) == "",
              "an unrelated edit to a transaction with a review item is saved");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO split (txn_id, seq, transfer_account_id, amount) VALUES (13, 2, 2, -100)");
              }) == "unpaired_transfer",
              "a new unpaired line isn't excused by the review item for another line");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE split SET amount = -2600 WHERE txn_id = 13"); })
                  == "unpaired_transfer",
              "changing the excused line ends its excuse");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO review (kind, txn_id, detail) VALUES ('unpaired_transfer', 13, 'whole transaction')");
                  d.exec("INSERT INTO split (txn_id, seq, transfer_account_id, amount) VALUES (13, 2, 2, -100)");
              }) == "unpaired_transfer",
              "a review item without a line doesn't excuse a line");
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

        // The write path notices every change a rule depends on.
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (30, 3, '2024-04-01');"
                         "INSERT INTO invest (txn_id, action, security_id, ratio_new, ratio_old) VALUES (30, 'StkSplit', 1, 2, 1);");
              }) == "",
              "a stock split with no cash lines is saved");
        check(attempt(ledger, [](Database& d) { d.exec("DELETE FROM invest WHERE txn_id = 30"); }) == "no_lines",
              "deleting the investment row and leaving an empty transaction is refused");
        check(attempt(ledger, [](Database& d) { d.exec("DELETE FROM txn WHERE id = 30"); }) == "",
              "deleting the whole transaction is saved");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE account SET kind = 'bank' WHERE id = 3"); })
                  == "not_investment_account",
              "making an account with investments a bank account is refused");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE invest_action SET needs_quantity = 0 WHERE name = 'Buy'"); })
                  == "error",
              "the investment actions can't be changed outside a migration");
        check(attempt(ledger, [](Database& d) { d.exec("DELETE FROM invest_action WHERE name = 'Expire'"); }) == "error",
              "an investment action can't be deleted outside a migration");

        // Dates must be real dates, in every table that has one.
        int fixture = 0;
        for (const std::string table : {"txn", "price", "reconciliation", "feed_item"}) {
            const auto insert = [&](const std::string& date) {
                const std::string n = std::to_string(++fixture);
                if (table == "txn")
                    return "INSERT INTO txn (id, account_id, date) VALUES (" + std::to_string(100 + fixture) + ", 1, '" + date
                           + "'); INSERT INTO split (txn_id, seq, amount) VALUES (" + std::to_string(100 + fixture) + ", 1, -1);";
                if (table == "price")
                    return "INSERT INTO price (security_id, date, price, source) VALUES (1, '" + date + "', 1000000, 'manual');";
                if (table == "reconciliation")
                    return "INSERT INTO reconciliation (account_id, statement_date, ending_balance) VALUES (1, '" + date + "', 0);";
                return "INSERT INTO feed_item (account_id, provider, provider_txn_id, posted, amount, raw) VALUES (1, 'test', '"
                       + n + "', '" + date + "', 0, '{}');";
            };
            for (const char* bad : {"2025-99-99", "2025-04-31", "2025-02-29", "2025-13-01", "soon", "2025-1-5", ""}) {
                const std::string sql = insert(bad);
                check(attempt(ledger, [&](Database& d) { d.exec(sql); }) == "error",
                      table + ": the date '" + bad + "' is refused");
            }
            const std::string good = insert("2024-02-29");
            check(attempt(ledger, [&](Database& d) { d.exec(good); }) == "", table + ": a leap day is saved");
        }

        // Category trees.
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO category (id, parent_id, name, kind) VALUES (50, 50, 'Loop', 'expense')");
              }) == "error",
              "a category can't be created as its own parent");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO category (id, parent_id, name, kind) VALUES (51, NULL, 'Home', 'expense'), "
                         "(52, 51, 'Repairs', 'expense'), (53, 52, 'Plumbing', 'expense')");
              }) == "",
              "a three-level category tree is saved");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE category SET parent_id = 51 WHERE id = 51"); }) == "error",
              "a category can't be made its own parent");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE category SET parent_id = 53 WHERE id = 51"); }) == "error",
              "a category can't be moved under its own subcategory");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE category SET kind = 'income' WHERE id = 51"); }) == "",
              "a top-level category can change kind");
        check(db.queryInt("SELECT count(*) FROM category WHERE id IN (52, 53) AND kind = 'income'") == 2,
              "its subcategories change kind with it, at every level");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE category SET parent_id = 2 WHERE id = 52"); }) == "",
              "a subtree can move under another category of its kind");
        check(db.queryInt("SELECT parent_id FROM category WHERE id = 53") == 52, "the moved subtree keeps its own subcategories");
        check(attempt(ledger, [](Database& d) { d.exec("UPDATE category SET parent_id = 1 WHERE id = 52"); }) == "error",
              "a subtree can't move under a category of the other kind");

        // Ratios belong to stock splits only.
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (60, 3, '2024-03-12');"
                         "INSERT INTO split (txn_id, seq, amount) VALUES (60, 1, -100000);"
                         "INSERT INTO invest (txn_id, action, security_id, quantity, price, ratio_new, ratio_old) "
                         "VALUES (60, 'Buy', 1, 10000000, 10000000, 2, 1);");
              }) == "error",
              "a purchase with a split ratio is refused");
        check(attempt(ledger, [](Database& d) {
                  d.exec("INSERT INTO txn (id, account_id, date) VALUES (61, 3, '2024-03-20');"
                         "INSERT INTO invest (txn_id, action, security_id, ratio_new, ratio_old) VALUES (61, 'StkSplit', 1, 2, 1);");
              }) == "",
              "a stock split after a purchase is saved");
        check(core::holdings(db, 3, std::chrono::year{2024} / 12 / 31)[1] == 5'000'000,
              "the split doubles the 2.5 shares bought before it");

        // History.
        const auto group = db.queryInt("SELECT group_id FROM session_state");
        ledger.write([](Database& d) { d.exec("UPDATE txn SET payee = 'Corner Grocery' WHERE id = 1"); });
        check(db.queryInt("SELECT count(*) FROM change_log WHERE group_id = " + std::to_string(group + 1)
                          + " AND table_name = 'txn' AND action = 'update'") == 1,
              "an edit is recorded in the history");
        const auto logged = count(db, "change_log");
        ledger.write([](Database& d) { d.exec("UPDATE txn SET memo = 'quiet' WHERE id = 1"); }, Ledger::Mode::Bulk);
        check(count(db, "change_log") == logged, "history can be skipped for bulk work");
        check(db.queryInt("SELECT logging FROM session_state") == 1, "history is back on after that write");
        ledger.write([](Database& d) { d.exec("UPDATE txn SET payee = 'Hilltop Bakery' WHERE id = 1"); }, Ledger::Mode::Bulk);
        check(db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'hilltop'") == 1
                  && db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'corner'") == 0,
              "the search index is rebuilt after a bulk write");
        check(db.queryInt("SELECT indexing FROM session_state") == 1, "search indexing is back on after a bulk write");
        ledger.write([](Database& d) { d.exec("UPDATE txn SET payee = 'Corner Grocery' WHERE id = 1"); });
        try {
            ledger.write([](Database& d) {
                d.exec("UPDATE txn SET memo = 'lost' WHERE id = 1");
                throw std::runtime_error("the import failed half way");
            }, Ledger::Mode::Bulk);
        } catch (const std::exception&) {
        }
        check(db.queryInt("SELECT logging FROM session_state") == 1, "history is still on after a failed write that skipped it");
        check(db.queryInt("SELECT indexing FROM session_state") == 1, "search indexing is still on after a failed bulk write");

        // Prices you enter are in the history; imported and downloaded ones aren't.
        const auto priceGroup = db.queryInt("SELECT group_id FROM session_state") + 1;
        ledger.write([](Database& d) {
            d.exec("INSERT INTO price (security_id, date, price, source) VALUES (1, '2025-06-02', 41000000, 'manual'),"
                   "(1, '2025-06-03', 41500000, 'download'), (1, '2025-06-04', 42000000, 'import');"
                   "UPDATE price SET price = 41100000 WHERE date = '2025-06-02';"
                   "UPDATE price SET price = 41600000 WHERE date = '2025-06-03';");
        });
        check(db.queryInt("SELECT count(*) FROM change_log WHERE group_id = " + std::to_string(priceGroup)
                          + " AND table_name = 'price'") == 2
                  && db.queryInt("SELECT count(*) FROM change_log WHERE group_id = " + std::to_string(priceGroup)
                                 + " AND table_name = 'price' AND json_extract(coalesce(after, before), '$.source') <> 'manual'") == 0,
              "a price entered by hand and its correction are recorded; downloaded and imported ones aren't");
        ledger.write([](Database& d) {
            d.exec("UPDATE price SET price = 41700000, source = 'manual' WHERE date = '2025-06-03'");
        });
        check(db.queryInt("SELECT count(*) FROM change_log WHERE group_id = " + std::to_string(priceGroup + 1)
                          + " AND table_name = 'price'") == 1,
              "correcting a downloaded price by hand is recorded");

        // Tag assignments are in the history, so undo can restore them.
        db.exec("INSERT INTO tag (id, name) VALUES (1, 'Vacation'), (2, 'Gift')");
        const auto line = db.queryInt("SELECT id FROM split WHERE txn_id = 1 ORDER BY seq LIMIT 1");
        const auto tagGroup = db.queryInt("SELECT group_id FROM session_state") + 1;
        ledger.write([&](Database& d) {
            d.prepare("INSERT INTO split_tag (split_id, tag_id) VALUES (?1, 1), (?1, 2)").bind(1, line).run();
        });
        check(db.queryInt("SELECT count(*) FROM change_log WHERE group_id = " + std::to_string(tagGroup)
                          + " AND table_name = 'split_tag' AND action = 'insert'") == 2,
              "adding tags to a line is recorded");
        ledger.write([&](Database& d) { d.prepare("DELETE FROM split WHERE id = ?1").bind(1, line).run(); });
        check(db.queryInt("SELECT count(*) FROM change_log WHERE group_id = " + std::to_string(tagGroup + 1)
                          + " AND table_name = 'split_tag' AND action = 'delete' AND row_id = " + std::to_string(line)
                          + " AND json_extract(before, '$.tag_id') IN (1, 2)") == 2,
              "deleting a tagged line records each tag it had");

        // Search.
        check(db.queryInt("SELECT count(*) FROM txn_search WHERE txn_search MATCH 'corner'") == 1,
              "full-text search finds the edited payee");
    }

    // Upgrades.
    const auto path = std::filesystem::temp_directory_path() / "hasten-ledger-test.db";
    std::filesystem::remove(path);
    for (const int version : {0, 1, 2, 99}) {
        {
            Database db(path.string());
            db.exec("CREATE TABLE IF NOT EXISTS unrelated(value); PRAGMA user_version = " + std::to_string(version));
        }
        for (const auto mode : {Database::Mode::Inspect, Database::Mode::ReadWrite}) {
            Database db(path.string(), mode);
            try {
                Ledger ledger(db);
                check(false, "foreign database refused");
            } catch (const core::DatabaseError&) {
            }
            check(db.queryInt("SELECT count(*) FROM sqlite_schema") == 1
                      && db.queryInt("PRAGMA user_version") == version
                      && db.queryInt("SELECT journal_mode = 'delete' FROM pragma_journal_mode") == 1,
                  "foreign schema, version and journal mode untouched");
        }
    }
    std::filesystem::remove(path);
    const auto backup = path.string() + ".before-upgrade-1";
    std::filesystem::remove(backup);
    {
        Database db(path.string());
        db.exec(core::sql::kMigrations[0].text);
        db.exec(R"sql(
            PRAGMA user_version = 1;
            INSERT INTO account(name,kind) VALUES ('A','bank'),('B','bank');
            INSERT INTO import_file(name,sha256) VALUES ('example','abc');
            INSERT INTO source_line(file_id,line,text) VALUES (1,7,'original');
            INSERT INTO txn(account_id,date,source_id) VALUES (1,'2025-01-01',1);
            INSERT INTO split(txn_id,seq,transfer_account_id,amount) VALUES (1,1,2,42);
            INSERT INTO review(kind,txn_id,split_id,state,detail) VALUES ('unpaired_transfer',1,1,'2 42','original');
            INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,raw)
                VALUES (1,'test','abc','2025-01-01',42,'{}');
            INSERT INTO feed_match VALUES (1,1);
            INSERT INTO security(name) VALUES ('Fund');
            INSERT INTO price VALUES (1,'2025-01-01',123,'import');
        )sql");
    }
    {
        Database db(path.string(), Database::Mode::Inspect);
        Ledger ledger(db);
        check(ledger.violations().empty() && db.queryInt("PRAGMA user_version") == 1
                  && !std::filesystem::exists(backup), "inspection does not upgrade v1");
    }
    {
        Database db(path.string());
        Ledger ledger(db);
        check(db.queryInt("PRAGMA application_id") == 0x4873746e && std::filesystem::exists(backup),
              "upgrade marks the database and backs up v1");
        ledger.write([](Database& d) { d.exec("DELETE FROM txn; DELETE FROM security"); });
        check(db.queryInt("SELECT count(*) FROM change_log WHERE action='delete'") == 6,
              "delete logs transaction, split, review, match, security and imported price");
    }
    {
        Database db(path.string());
        Ledger ledger(db);
        // Replay the saved before-images newest first, as the register will.
        ledger.write([](Database& d) {
            Statement rows = d.prepare("SELECT table_name,before FROM change_log WHERE action='delete' ORDER BY id DESC");
            while (rows.step()) {
                Statement keys = d.prepare("SELECT group_concat(key),group_concat('json_extract(?1,''$.'||key||''')') "
                                           "FROM json_each(?1)");
                keys.bind(1, rows.text(1));
                keys.step();
                d.prepare("INSERT INTO " + rows.text(0) + "(" + keys.text(0) + ") SELECT " + keys.text(1))
                    .bind(1, rows.text(1)).run();
            }
        });
        check(ledger.violations().empty() && db.queryInt("SELECT source_id FROM txn") == 1
                  && db.queryInt("SELECT count(*) FROM review WHERE detail='original' AND resolved=0") == 1
                  && count(db, "feed_match") == 1 && db.queryInt("SELECT price FROM price") == 123,
              "replay restores imported state and exception after reopen");
        ledger.write([](Database& d) { d.exec("DELETE FROM txn; DELETE FROM security"); });
        check(count(db, "review") == 0 && count(db, "price") == 0, "redo removes dependent rows");
    }
    {
        Database original(backup, Database::Mode::Inspect);
        Ledger ledger(original);
        check(original.queryInt("PRAGMA user_version") == 1 && count(original, "review") == 1
                  && ledger.violations().empty(), "v1 backup is readable with its exception intact");
    }
    std::filesystem::remove(backup);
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

    // A backup left by a failed upgrade doesn't block the next attempt, and is kept.
    {
        const auto file = std::filesystem::temp_directory_path() / "hasten-retry-test.db";
        const std::string first = file.string() + ".before-upgrade-1", second = first + "-2";
        for (const std::string& name : {file.string(), first, second})
            std::filesystem::remove(name);
        {
            Database db(file.string());
            db.exec(core::sql::kMigrations[0].text);
            db.exec("PRAGMA user_version = 1");
        }
        std::ofstream(first) << "left by an earlier attempt";
        {
            Database db(file.string());
            Ledger ledger(db);
            check(db.queryInt("PRAGMA user_version") == core::kSchemaVersion, "upgrade succeeds beside an old backup");
        }
        check(std::filesystem::exists(second) && std::filesystem::file_size(first) == 26,
              "the new backup takes the next name and the old one is kept");
        for (const std::string& name : {file.string(), first, second, file.string() + "-wal", file.string() + "-shm"})
            std::filesystem::remove(name);
    }

    if (failures == 0)
        std::cout << "All ledger tests passed\n";
    return failures == 0 ? 0 : 1;
}

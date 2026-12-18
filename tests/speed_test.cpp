// SPDX-License-Identifier: GPL-3.0-or-later
// The speed budgets from the plan ("Speed"), measured on the real schema.
//
//   speed_test                 a generated file the size of the reference file
//   speed_test --scale 10      ten times the transactions
//   speed_test --db FILE       an existing file (a copy: the edit test writes to it)
//   speed_test --write-qif F   only write the generated QIF file, with --scale before it
//
// Fails if an operation takes longer than its budget, or twice its budget
// at --scale 10 or more. The budgets include drawing the screen, which this
// leaves out, so passing here is necessary but not enough.
#include "core/balances.h"
#include "core/reconcile.h"
#include "core/database.h"
#include "core/ledger.h"
#include "core/qif.h"
#include "core/qif_import.h"
#include "core/sha256.h"
#include "sample_qif.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

using namespace std::chrono;
using core::Database;
using core::Statement;

namespace {

struct Row { // What a register row shows.
    std::int64_t id = 0;
    std::string date, num, payee, memo, category;
    std::int64_t amount = 0, balance = 0;
    int cleared = 0;
};

double millisecondsOf(const std::function<void()>& work)
{
    const auto start = steady_clock::now();
    work();
    return duration<double, std::milli>(steady_clock::now() - start).count();
}

double median(const std::function<void()>& work, int runs = 9)
{
    work(); // Warm the cache, as a second look at a screen would.
    std::vector<double> times;
    for (int i = 0; i < runs; ++i)
        times.push_back(millisecondsOf(work));
    std::sort(times.begin(), times.end());
    return times[times.size() / 2];
}

class Speed {
public:
    Speed(Database& db, core::Ledger& ledger) : db_(db), ledger_(ledger)
    {
        largest_ = db.queryInt("SELECT account_id FROM txn GROUP BY account_id ORDER BY count(*) DESC LIMIT 1");
        for (Statement s = db.prepare("SELECT id, name FROM category"); s.step();)
            categories_[s.integer(0)] = s.text(1);
        for (Statement s = db.prepare("SELECT id, name FROM account"); s.step();)
            accounts_[s.integer(0)] = s.text(1);
        // A common word from payees, for the search.
        Statement p = db.prepare("SELECT payee FROM txn WHERE payee <> '' GROUP BY payee ORDER BY count(*) DESC LIMIT 1");
        if (p.step()) {
            const std::string payee = p.text(0);
            for (char c : payee) {
                if (!std::isalnum(static_cast<unsigned char>(c)))
                    break;
                term_ += c;
            }
        }
        term_ = term_.empty() ? "a*" : term_ + "*";
    }

    std::size_t registerSize() { return static_cast<std::size_t>(db_.queryInt("SELECT count(*) FROM txn WHERE account_id = " + std::to_string(largest_))); }

    // The newest 200 rows, with their running balances worked back from the account total.
    std::vector<Row> newest()
    {
        std::vector<Row> rows;
        Statement s = db_.prepare(
            "SELECT t.id, t.date, t.num, t.payee, t.memo, t.cleared, ifnull(sum(s.amount), 0), count(s.id), "
            "min(s.category_id), min(s.transfer_account_id) "
            "FROM (SELECT * FROM txn WHERE account_id = ?1 ORDER BY date DESC, id DESC LIMIT 200) t "
            "LEFT JOIN split s ON s.txn_id = t.id GROUP BY t.id ORDER BY t.date DESC, t.id DESC");
        s.bind(1, largest_);
        std::int64_t balance = core::cashBalance(db_, largest_, 2100y / January / 1);
        while (s.step()) {
            rows.push_back(read(s));
            rows.back().balance = balance;
            balance -= rows.back().amount;
        }
        return rows;
    }

    // Every row of the largest register, with its running balance.
    std::vector<Row> whole()
    {
        std::vector<Row> rows;
        // Grouped in the index's order, so SQLite doesn't sort; the running
        // balance is added up here rather than by a window function.
        Statement s = db_.prepare(
            "SELECT t.id, t.date, t.num, t.payee, t.memo, t.cleared, ifnull(sum(s.amount), 0), count(s.id), "
            "min(s.category_id), min(s.transfer_account_id) "
            "FROM txn t LEFT JOIN split s ON s.txn_id = t.id WHERE t.account_id = ?1 "
            "GROUP BY t.date, t.id ORDER BY t.date, t.id");
        s.bind(1, largest_);
        rows.reserve(registerSize());
        std::int64_t balance = 0;
        while (s.step()) {
            rows.push_back(read(s));
            balance += rows.back().amount;
            rows.back().balance = balance;
        }
        return rows;
    }

    // What the account list shows, investments at market value.
    std::int64_t balances()
    {
        std::int64_t total = 0;
        for (const auto& [id, cents] : core::accountBalances(db_, 2026y / December / 31))
            total += cents;
        return total;
    }

    std::size_t search()
    {
        Statement s = db_.prepare("SELECT t.id, t.date, t.payee, t.memo FROM txn_search JOIN txn t ON t.id = txn_search.rowid "
                                  "WHERE txn_search MATCH ?1 ORDER BY t.date DESC");
        s.bind(1, term_);
        std::size_t n = 0;
        while (s.step())
            n += s.text(2).size() > 0 ? 1 : 0;
        return n;
    }

    // Changes one line of an ordinary transaction, saves it through the
    // write path with the edit history on, and gets the new balance.
    void editLine()
    {
        if (!lineId_)
            lineId_ = db_.queryInt("SELECT s.id FROM split s JOIN txn t ON t.id = s.txn_id WHERE t.account_id = " + std::to_string(largest_)
                                   + " AND s.category_id IS NOT NULL ORDER BY t.date DESC LIMIT 1");
        step_ = -step_;
        ledger_.write([&](Database& db) {
            db.prepare("UPDATE split SET amount = amount + ?1 WHERE id = ?2").bind(1, step_).bind(2, lineId_).run();
            db.prepare("UPDATE txn SET memo = ?1 WHERE id = (SELECT txn_id FROM split WHERE id = ?2)")
                .bind(1, step_ > 0 ? "edited" : "edited again").bind(2, lineId_).run();
        });
        (void)core::cashBalance(db_, largest_, 2100y / January / 1);
    }

    // Changes the amount of a transfer, both sides, the same way.
    void editTransfer()
    {
        if (!transferId_)
            transferId_ = db_.queryInt("SELECT s.id FROM split s JOIN txn t ON t.id = s.txn_id WHERE t.account_id = " + std::to_string(largest_)
                                       + " AND s.partner_id IS NOT NULL ORDER BY t.date DESC LIMIT 1");
        step_ = -step_;
        ledger_.write([&](Database& db) {
            db.prepare("UPDATE split SET amount = amount + ?1 WHERE id = ?2").bind(1, step_).bind(2, transferId_).run();
            db.prepare("UPDATE split SET amount = amount - ?1 WHERE partner_id = ?2").bind(1, step_).bind(2, transferId_).run();
        });
        (void)core::cashBalance(db_, largest_, 2100y / January / 1);
    }

    // Spending and income by category and year, all history, rolled up to
    // parents. Each table is read straight through once, and the lines are
    // added up here: joining each line to its transaction meant a random
    // lookup per line, and having SQLite group them meant sorting them all.
    std::size_t categoryTotals()
    {
        std::vector<std::int64_t> parent;
        for (Statement c = db_.prepare("SELECT id, ifnull(parent_id, id) FROM category"); c.step();) {
            const auto id = static_cast<std::size_t>(c.integer(0));
            parent.resize(std::max(parent.size(), id + 1));
            parent[id] = c.integer(1);
        }
        std::vector<std::int16_t> year; // By transaction ID; 0 for a void transaction.
        for (Statement t = db_.prepare("SELECT id, CAST(substr(date, 1, 4) AS INTEGER) * (void = 0) FROM txn");
             t.step();) {
            const auto id = static_cast<std::size_t>(t.integer(0));
            if (id >= year.size())
                year.resize(std::max(id + 1, year.size() * 2));
            year[id] = static_cast<std::int16_t>(t.integer(1));
        }
        std::unordered_map<std::int64_t, std::int64_t> totals; // Parent category * 10000 + year
        // The unary plus keeps SQLite from using the category index, which
        // would visit the lines out of order.
        Statement s = db_.prepare("SELECT category_id, txn_id, amount FROM split WHERE +category_id IS NOT NULL");
        while (s.step()) {
            const auto when = year[static_cast<std::size_t>(s.integer(1))];
            if (when != 0)
                totals[parent[static_cast<std::size_t>(s.integer(0))] * 10000 + when] += s.integer(2);
        }
        return totals.size();
    }

private:
    Database& db_;
    core::Ledger& ledger_;
    std::int64_t largest_ = 0, lineId_ = 0, transferId_ = 0, step_ = 1;
    std::map<std::int64_t, std::string> categories_, accounts_;
    std::string term_;

    Row read(Statement& s)
    {
        Row r;
        r.id = s.integer(0);
        r.date = s.text(1);
        r.num = s.text(2);
        r.payee = s.text(3);
        r.memo = s.text(4);
        r.cleared = static_cast<int>(s.integer(5));
        r.amount = s.integer(6);
        if (s.integer(7) > 1)
            r.category = "--Split--";
        else if (!s.isNull(8))
            r.category = categories_[s.integer(8)];
        else if (!s.isNull(9))
            r.category = "[" + accounts_[s.integer(9)] + "]";
        return r;
    }
};

struct Result {
    const char* name;
    double ms;
    double budget;
};

} // namespace

namespace {
int run(int argc, char** argv);
}

int main(int argc, char** argv)
{
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "speed_test: " << e.what() << '\n';
        return 2;
    }
}

namespace {

int run(int argc, char** argv)
{
    int scale = 1;
    std::string existing;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--scale" && i + 1 < argc)
            scale = std::max(1, std::stoi(argv[++i]));
        else if (arg == "--db" && i + 1 < argc)
            existing = argv[++i];
        else if (arg == "--write-qif" && i + 1 < argc) { // For looking into a slow import.
            const std::string text = sample::generateQif(scale);
            std::ofstream out(argv[++i], std::ios::binary);
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            return out.good() ? 0 : 2;
        }
        else {
            std::cerr << "usage: speed_test [--scale N | --db FILE]\n";
            return 2;
        }
    }

    std::vector<Result> results;
    const auto dir = std::filesystem::temp_directory_path() / ("hasten-speed-" + std::to_string(scale));
    std::string path = existing;
    if (path.empty()) {
        const std::string qifText = sample::generateQif(scale);
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        path = (dir / "sample.hasten").string();
        const double ms = millisecondsOf([&] {
            const core::qif::File file = core::qif::parse(qifText);
            Database db(path);
            core::Ledger ledger(db);
            const auto r = core::importQif(ledger, file, "sample.qif", core::sha256Hex(qifText));
            std::cout << "Generated file: " << r.accounts << " accounts, " << r.transactions << " transactions, " << r.lines
                      << " lines, " << r.transferPairs << " transfer pairs, " << r.securities << " securities, " << r.prices
                      << " prices\n";
        });
        results.push_back({"Import everything from scratch", ms, 10'000});
    }

    {
        // Closed before the folder is removed: Windows won't delete an open file.
        Database db(path);
        core::Ledger ledger(db);
        Speed speed(db, ledger);
        std::cout << "Largest register: " << speed.registerSize() << " rows\n\n";

        const auto largest = db.queryInt("SELECT account_id FROM txn GROUP BY account_id ORDER BY count(*) DESC LIMIT 1");
        results.push_back({"Open reconciliation for largest register", median([&] { (void)core::openReconcile(db,largest); }), 100});
        results.push_back({"Newest 200 rows of the largest register", median([&] { (void)speed.newest(); }), 100});
        results.push_back({"Entire largest register with running balance", median([&] { (void)speed.whole(); }), 100});
        results.push_back({"Balances for every account, at market value", median([&] { (void)speed.balances(); }), 100});
        results.push_back({"Search payees and memos across all years", median([&] { (void)speed.search(); }), 100});
        results.push_back({"Save an edit and update the account balance", median([&] { speed.editLine(); }), 50});
        results.push_back({"Save a transfer edit (both sides)", median([&] { speed.editTransfer(); }), 50});
        results.push_back({"Category totals by year, all history", median([&] { (void)speed.categoryTotals(); }), 300});
        results.push_back({"Check every rule in the file (not on screen)", median([&] { (void)ledger.violations(); }, 3), 0});
    }

    const double allowance = scale >= 10 ? 2.0 : 1.0;
    int failed = 0;
    std::printf("%-48s %10s %10s\n", "Operation", "ms", allowance > 1 ? "2x budget" : "budget");
    for (const Result& r : results) {
        const bool over = r.budget > 0 && r.ms > r.budget * allowance;
        failed += over ? 1 : 0;
        if (r.budget > 0)
            std::printf("%-48s %10.1f %10.0f%s\n", r.name, r.ms, r.budget * allowance, over ? "  OVER" : "");
        else
            std::printf("%-48s %10.1f %10s\n", r.name, r.ms, "-");
    }
    if (existing.empty())
        std::filesystem::remove_all(dir);
    if (failed)
        std::cerr << failed << " operation(s) over budget\n";
    return failed ? 1 : 0;
}

} // namespace

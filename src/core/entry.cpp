// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/download.h"
#include "core/entry.h"
#include "core/dates.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace core {
namespace {
std::string accountName(Database& db, std::int64_t id)
{
    auto query = db.prepare("SELECT name FROM account WHERE id = ?1");
    query.bind(1, id);
    return query.step() ? query.text(0) : std::string("another account");
}

// A transfer line and where its other side is.
struct Line {
    std::int64_t id = 0;
    std::optional<std::int64_t> category, transfer, partner;
    std::int64_t amount = 0;
    std::string memo;
    // The other side's transaction, and whether it can follow this one: it
    // can't when it's one line of a split or an investment action.
    std::int64_t partnerTxn = 0;
    bool partnerFixed = false;
};

std::vector<Line> linesOf(Database& db, std::int64_t txn)
{
    auto query = db.prepare(
        "SELECT s.id, s.category_id, s.transfer_account_id, s.partner_id, s.amount, s.memo, p.txn_id, "
        "  (SELECT count(*) FROM split WHERE txn_id = p.txn_id) > 1 "
        "  OR EXISTS (SELECT 1 FROM invest WHERE txn_id = p.txn_id) "
        "FROM split s LEFT JOIN split p ON p.id = s.partner_id WHERE s.txn_id = ?1 ORDER BY s.seq");
    query.bind(1, txn);
    std::vector<Line> lines;
    while (query.step()) {
        Line line;
        line.id = query.integer(0);
        if (!query.isNull(1))
            line.category = query.integer(1);
        if (!query.isNull(2))
            line.transfer = query.integer(2);
        if (!query.isNull(3))
            line.partner = query.integer(3);
        line.amount = query.integer(4);
        line.memo = query.text(5);
        line.partnerTxn = query.isNull(6) ? 0 : query.integer(6);
        line.partnerFixed = query.integer(7) != 0;
        lines.push_back(line);
    }
    return lines;
}

std::runtime_error fixedPartner(Database& db, const Line& line)
{
    return std::runtime_error("The other side of this transfer is part of a split or an investment action in "
                              + accountName(db, *line.transfer) + ". Change it there.");
}

// A line's other side, when it carries a record of the other account's
// statement: cleared or reconciled there, or matched to a download. Moving
// or removing it from here would lose that record, so it's refused, and
// changed in that account instead. There's no override.
void checkStatementRecord(Database& db, const Line& line)
{
    auto query = db.prepare("SELECT cleared, EXISTS (SELECT 1 FROM feed_match WHERE txn_id = ?1) FROM txn WHERE id = ?1");
    query.bind(1, line.partnerTxn);
    if (!query.step())
        return;
    const std::string where = accountName(db, *line.transfer);
    if (query.integer(0))
        throw std::runtime_error("The other side of this transfer is " + std::string(query.integer(0) == 2 ? "reconciled" : "cleared")
                                 + " in " + where + ". Change it there first.");
    if (query.integer(1))
        throw std::runtime_error("The other side of this transfer is matched to a downloaded transaction in " + where
                                 + ". Change it there first.");
}

// Deletes a line's other side: its whole transaction, which is that one line.
void removePartner(Database& db, const Line& line)
{
    if (!line.partnerTxn)
        return;
    if (line.partnerFixed)
        throw fixedPartner(db, line);
    checkStatementRecord(db, line);
    db.prepare("DELETE FROM txn WHERE id = ?1").bind(1, line.partnerTxn).run();
}

// Creates the other side of a transfer line, in the other account.
void addPartner(Database& db, std::int64_t split, std::int64_t account, const Entry& entry, const EntryLine& line)
{
    db.prepare("INSERT INTO txn (account_id, date, payee, memo) VALUES (?1, ?2, ?3, ?4)")
        .bind(1, *line.transfer).bind(2, entry.date).bind(3, entry.payee).bind(4, entry.memo)
        .run();
    const auto txn = db.lastInsertId();
    db.prepare("INSERT INTO split (txn_id, seq, transfer_account_id, partner_id, memo, amount) "
               "VALUES (?1, 0, ?2, ?3, ?4, ?5)")
        .bind(1, txn).bind(2, account).bind(3, split).bind(4, line.memo).bind(5, -line.amount)
        .run();
    db.prepare("UPDATE split SET partner_id = ?2 WHERE id = ?1").bind(1, split).bind(2, db.lastInsertId()).run();
}

// An unpaired transfer that stops being one leaves the review list.
void resolveReview(Database& db, std::int64_t split)
{
    db.prepare("UPDATE review SET resolved = 1 WHERE split_id = ?1 AND kind = 'unpaired_transfer'")
        .bind(1, split).run();
}

// Changes an existing line to `line`, keeping its other side in step.
void updateLine(Database& db, const Entry& entry, Line& was, const EntryLine& line)
{
    const bool sameTransfer = line.transfer && was.transfer == line.transfer;
    if (sameTransfer) {
        if (was.partnerTxn && was.partnerFixed && line.amount != was.amount)
            throw fixedPartner(db, was);
        db.prepare("UPDATE split SET memo = ?2, amount = ?3 WHERE id = ?1")
            .bind(1, was.id).bind(2, line.memo).bind(3, line.amount).run();
        if (was.partnerTxn && !was.partnerFixed)
            db.prepare("UPDATE split SET amount = ?2 WHERE id = ?1").bind(1, *was.partner).bind(2, -line.amount).run();
    } else if (line.transfer && was.partnerTxn) {
        // To another account: the other side moves there, keeping its own
        // number, memo and tags.
        if (was.partnerFixed)
            throw fixedPartner(db, was);
        checkStatementRecord(db, was);
        db.prepare("UPDATE txn SET account_id = ?2 WHERE id = ?1").bind(1, was.partnerTxn).bind(2, *line.transfer).run();
        db.prepare("UPDATE split SET transfer_account_id = ?2, memo = ?3, amount = ?4 WHERE id = ?1")
            .bind(1, was.id).bind(2, *line.transfer).bind(3, line.memo).bind(4, line.amount).run();
        db.prepare("UPDATE split SET amount = ?2 WHERE id = ?1").bind(1, *was.partner).bind(2, -line.amount).run();
    } else {
        if (was.transfer && !was.partnerTxn)
            resolveReview(db, was.id);
        removePartner(db, was);
        was.partnerTxn = 0; // Gone, so the header changes skip it.
        db.prepare("UPDATE split SET category_id = ?2, transfer_account_id = ?3, partner_id = NULL, "
                   "memo = ?4, amount = ?5 WHERE id = ?1")
            .bind(1, was.id).bind(2, line.category).bind(3, line.transfer).bind(4, line.memo).bind(5, line.amount)
            .run();
        if (line.transfer)
            addPartner(db, was.id, entry.account, entry, line);
    }
}
// Memorizes a payee the first time it's saved: the transaction's memo, and
// its lines and their tags without amounts.
void memorize(Database& db, std::int64_t txn, const std::string& payee)
{
    if (payee.empty())
        return;
    db.prepare(R"(
        INSERT INTO memorized_payee (payee, memo)
        SELECT ?2, memo FROM txn WHERE id = ?1 AND NOT EXISTS (SELECT 1 FROM invest WHERE txn_id = ?1)
          AND NOT EXISTS (SELECT 1 FROM memorized_payee WHERE payee = ?2))")
        .bind(1, txn).bind(2, payee).run();
    if (db.changes() == 0)
        return;
    const std::int64_t memorized = db.lastInsertId();
    db.prepare(R"(
        INSERT INTO memorized_line (memorized_id, seq, category_id, transfer_account_id, memo)
        SELECT ?1, seq, category_id, transfer_account_id, memo FROM split WHERE txn_id = ?2 ORDER BY seq)")
        .bind(1, memorized).bind(2, txn).run();
    db.prepare(R"(
        INSERT INTO memorized_line_tag (line_id, tag_id)
        SELECT l.id, t.tag_id FROM memorized_line l JOIN split s ON s.txn_id = ?2 AND s.seq = l.seq
        JOIN split_tag t ON t.split_id = s.id WHERE l.memorized_id = ?1)")
        .bind(1, memorized).bind(2, txn).run();
}

} // namespace

std::int64_t saveEntry(Ledger& ledger, const Entry& entry)
{
    std::int64_t id = entry.id;
    ledger.write([&](Database& db) {
        if (!parseIsoDate(entry.date))
            throw std::invalid_argument("A transaction date must be a valid YYYY-MM-DD date.");
        if (entry.line && entry.lines)
            throw std::runtime_error("A transaction is saved with one line or with all its lines, not both.");
        std::vector<EntryLine> given = entry.lines ? *entry.lines : std::vector<EntryLine>{};
        if (entry.line)
            given.push_back(*entry.line);
        if ((entry.line || entry.lines) && given.empty())
            throw std::runtime_error("A transaction needs at least one line.");
        for (const EntryLine& line : given) {
            // The smallest amount there is has no opposite: it couldn't be
            // shown as a payment, or be a transfer's other side.
            if (line.amount == std::numeric_limits<std::int64_t>::min())
                throw std::runtime_error("That amount is too large.");
            if (line.transfer) {
                auto query = db.prepare("SELECT kind FROM account WHERE id = ?1");
                query.bind(1, *line.transfer);
                if (!query.step())
                    throw std::runtime_error("That account is no longer in the ledger.");
            }
        }
        // A transfer to its own account can't be made. Quicken's opening
        // balances are imported that way, and stay as they are.
        const auto selfTransfer = [&](const EntryLine& line) {
            if (line.transfer && *line.transfer == entry.account)
                throw std::runtime_error("A transfer has to go to another account.");
        };
        // A new line, with its other side if it's a transfer.
        const auto insertLine = [&](const EntryLine& line, int seq) {
            selfTransfer(line);
            db.prepare("INSERT INTO split (txn_id, seq, category_id, transfer_account_id, memo, amount) "
                       "VALUES (?1, ?2, ?3, ?4, ?5, ?6)")
                .bind(1, id).bind(2, seq).bind(3, line.category).bind(4, line.transfer).bind(5, line.memo)
                .bind(6, line.amount)
                .run();
            if (line.transfer)
                addPartner(db, db.lastInsertId(), entry.account, entry, line);
        };
        if (id == 0) {
            if (given.empty())
                throw std::runtime_error("A new transaction needs a line.");
            db.prepare("INSERT INTO txn (account_id, date, num, payee, memo) VALUES (?1, ?2, ?3, ?4, ?5)")
                .bind(1, entry.account).bind(2, entry.date).bind(3, entry.num).bind(4, entry.payee).bind(5, entry.memo)
                .run();
            id = db.lastInsertId();
            for (std::size_t i = 0; i < given.size(); ++i) {
                if (given[i].id)
                    throw std::runtime_error("A new transaction's lines are all new.");
                insertLine(given[i], static_cast<int>(i));
            }
            memorize(db, id, entry.payee);
            return;
        }

        auto old = db.prepare("SELECT account_id, date, payee, EXISTS (SELECT 1 FROM invest WHERE txn_id = ?1) "
                              "FROM txn WHERE id = ?1");
        old.bind(1, id);
        if (!old.step())
            throw std::runtime_error("That transaction is no longer in the ledger.");
        if (old.integer(0) != entry.account)
            throw std::runtime_error("That transaction belongs to another account.");
        if (old.integer(3))
            throw std::runtime_error("Investment transactions can't be changed yet.");
        const std::string oldDate = old.text(1), oldPayee = old.text(2);
        auto lines = linesOf(db, id);
        // One edit can also rewrite the far side of a transfer.
        const auto matchedTotal = [&](std::int64_t txn) -> std::optional<std::int64_t> {
            auto q = db.prepare("SELECT (SELECT coalesce(sum(amount),0) FROM split WHERE txn_id=?1) "
                                "FROM feed_match WHERE txn_id=?1");
            q.bind(1, txn);
            if (q.step())
                return q.integer(0);
            return {};
        };
        std::map<std::int64_t, std::int64_t> before;
        if (auto total = matchedTotal(id))
            before.emplace(id, *total);
        for (const auto& line : lines)
            if (line.partnerTxn)
                if (auto total = matchedTotal(line.partnerTxn))
                    before.emplace(line.partnerTxn, *total);
        if (entry.lines) {
            // Each line named is this transaction's, and named once: a line
            // named twice would leave out, and so delete, another.
            std::set<std::int64_t> named;
            for (const EntryLine& line : given) {
                if (!line.id)
                    continue;
                if (std::none_of(lines.begin(), lines.end(), [&](const Line& l) { return l.id == line.id; }))
                    throw std::runtime_error("A line of that transaction is no longer in the ledger.");
                if (!named.insert(line.id).second)
                    throw std::runtime_error("A line of that transaction is given twice.");
            }
        }

        db.prepare("UPDATE txn SET date = ?2, num = ?3, payee = ?4, memo = ?5 WHERE id = ?1")
            .bind(1, id).bind(2, entry.date).bind(3, entry.num).bind(4, entry.payee).bind(5, entry.memo)
            .run();

        if (entry.line) {
            // The one line of a simple transaction.
            if (lines.size() != 1)
                throw std::runtime_error("A split's lines change in its Split window.");
            if (lines.front().transfer != entry.line->transfer)
                selfTransfer(*entry.line);
            updateLine(db, entry, lines.front(), *entry.line);
        } else if (entry.lines) {
            // Every line, from the Split window: the ones left out go, with
            // their other sides; the others change or are added, in order.
            for (Line& was : lines) {
                if (std::any_of(given.begin(), given.end(), [&](const EntryLine& l) { return l.id == was.id; }))
                    continue;
                if (was.transfer && !was.partnerTxn)
                    resolveReview(db, was.id);
                removePartner(db, was);
                was.partnerTxn = 0;
                db.prepare("DELETE FROM split WHERE id = ?1").bind(1, was.id).run();
            }
            // Out of the way first, so the new order can't collide.
            db.prepare("UPDATE split SET seq = -1 - seq WHERE txn_id = ?1").bind(1, id).run();
            for (std::size_t i = 0; i < given.size(); ++i) {
                const EntryLine& line = given[i];
                const int seq = static_cast<int>(i);
                if (!line.id) {
                    insertLine(line, seq);
                    continue;
                }
                Line& was = *std::find_if(lines.begin(), lines.end(), [&](const Line& l) { return l.id == line.id; });
                if (was.transfer != line.transfer)
                    selfTransfer(line);
                db.prepare("UPDATE split SET seq = ?2 WHERE id = ?1").bind(1, was.id).bind(2, seq).run();
                updateLine(db, entry, was, line);
            }
        }

        // The other sides follow a changed date or payee, each on its own,
        // and only where they agreed with this side: a bank that posted the
        // transfer a day later, or named it its own way, keeps its record.
        // (A line added just now already has this side's date and payee.)
        for (const Line& each : lines) {
            if (!each.partnerTxn)
                continue;
            auto other = db.prepare("SELECT date, payee FROM txn WHERE id = ?1");
            other.bind(1, each.partnerTxn);
            if (!other.step())
                continue;
            const bool date = entry.date != oldDate && other.text(0) == oldDate;
            const bool payee = entry.payee != oldPayee && other.text(1) == oldPayee;
            if (each.partnerFixed) {
                if (date)
                    throw std::runtime_error("The other side of a transfer is part of a split or an investment "
                                             "action in " + accountName(db, *each.transfer)
                                             + ", so the date has to change there.");
                continue; // A split there has its own payee.
            }
            if (date)
                db.prepare("UPDATE txn SET date = ?2 WHERE id = ?1").bind(1, each.partnerTxn).bind(2, entry.date).run();
            if (payee)
                db.prepare("UPDATE txn SET payee = ?2 WHERE id = ?1").bind(1, each.partnerTxn).bind(2, entry.payee).run();
        }
        for (const auto& [txn, amount] : before)
            if (auto total = matchedTotal(txn); total && *total != amount)
                releaseMatch(db, txn);
        if (entry.payee != oldPayee)
            learnDownloadName(db, id, entry.payee);
        memorize(db, id, entry.payee);
    });
    return id;
}

std::optional<Recall> recallPayee(Database& db, std::int64_t account, const std::string& payee)
{
    if (payee.empty())
        return std::nullopt;
    Recall recall;
    auto latest = db.prepare(R"(
        SELECT t.id, t.memo FROM txn t
        WHERE t.payee = ?2 COLLATE NOCASE AND NOT EXISTS (SELECT 1 FROM invest WHERE txn_id = t.id)
          AND EXISTS (SELECT 1 FROM split WHERE txn_id = t.id)
        ORDER BY t.account_id = ?1 DESC, t.date > date('now', 'localtime'), t.date DESC, t.id DESC LIMIT 1)");
    latest.bind(1, account).bind(2, payee);
    std::optional<Statement> lines;
    if (latest.step()) {
        recall.memo = latest.text(1);
        lines.emplace(db.prepare("SELECT category_id, transfer_account_id, memo FROM split WHERE txn_id = ?1 ORDER BY seq"));
        lines->bind(1, latest.integer(0));
    } else {
        auto memorized = db.prepare("SELECT id, memo FROM memorized_payee WHERE payee = ?1 COLLATE NOCASE");
        memorized.bind(1, payee);
        if (!memorized.step())
            return std::nullopt;
        recall.memo = memorized.text(1);
        lines.emplace(db.prepare(
            "SELECT category_id, transfer_account_id, memo FROM memorized_line WHERE memorized_id = ?1 ORDER BY seq"));
        lines->bind(1, memorized.integer(0));
    }
    while (lines->step()) {
        RecalledLine line;
        if (!lines->isNull(0))
            line.category = lines->integer(0);
        // A transfer from the other account's side would come back as one
        // to this account itself, which can't be made.
        if (!lines->isNull(1) && lines->integer(1) != account)
            line.transfer = lines->integer(1);
        line.memo = lines->text(2);
        recall.lines.push_back(std::move(line));
    }
    return recall;
}

void deleteEntry(Ledger& ledger, std::int64_t id)
{
    ledger.write([&](Database& db) {
        auto query = db.prepare("SELECT EXISTS (SELECT 1 FROM invest WHERE txn_id = ?1) FROM txn WHERE id = ?1");
        query.bind(1, id);
        if (!query.step())
            throw std::runtime_error("That transaction is no longer in the ledger.");
        if (query.integer(0))
            throw std::runtime_error("Investment transactions can't be changed yet.");
        for (const Line& line : linesOf(db, id))
            removePartner(db, line);
        db.prepare("DELETE FROM txn WHERE id = ?1").bind(1, id).run();
    });
}

std::int64_t createCategory(Ledger& ledger, const std::string& path, const std::string& kind)
{
    std::int64_t id = 0;
    ledger.write([&](Database& db) {
        std::optional<std::int64_t> parent;
        std::size_t start = 0;
        while (true) {
            const auto end = path.find(':', start);
            const std::string name = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (name.empty())
                throw std::runtime_error("A category name can't be empty.");
            auto found = db.prepare("SELECT id FROM category WHERE ifnull(parent_id, 0) = ?1 AND name = ?2");
            found.bind(1, parent.value_or(0)).bind(2, name);
            if (found.step()) {
                id = found.integer(0);
            } else {
                db.prepare("INSERT INTO category (parent_id, name, kind) VALUES (?1, ?2, ?3)")
                    .bind(1, parent).bind(2, name).bind(3, kind).run();
                id = db.lastInsertId();
            }
            if (end == std::string::npos)
                break;
            parent = id;
            start = end + 1;
        }
    });
    return id;
}

} // namespace core

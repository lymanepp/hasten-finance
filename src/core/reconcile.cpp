// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/reconcile.h"
#include "core/balances.h"
#include "core/money.h"

#include <map>

namespace core {
namespace {

Statement latest(Database& db, std::int64_t account)
{
    auto q = db.prepare("SELECT id, statement_date, ending_balance, completed_at FROM reconciliation "
                        "WHERE account_id=?1 ORDER BY completed_at DESC,id DESC LIMIT 1");
    q.bind(1, account);
    return q;
}

void mark(Database& db, std::int64_t account, const std::set<std::int64_t>& checked, int status)
{
    auto row = db.prepare("SELECT cleared FROM txn WHERE id=?1 AND account_id=?2 AND void=0 AND cleared<>2");
    auto update = db.prepare("UPDATE txn SET cleared=?2 WHERE id=?1");
    for (auto id : checked) {
        row.bind(1,id).bind(2,account);
        if (!row.step())
            throw std::runtime_error("A checked transaction has changed. Refresh the statement.");
        if (row.integer(0) != status)
            update.bind(1,id).bind(2,status).run();
        row.reset();
    }
}

} // namespace

std::int64_t reconciledBalance(Database& db, std::int64_t account)
{
    auto q = db.prepare("SELECT coalesce(sum(s.amount),0) FROM txn t JOIN split s ON s.txn_id=t.id "
                        "WHERE t.account_id=?1 AND t.void=0 AND t.cleared=2");
    q.bind(1,account);
    q.step();
    return q.integer(0);
}

ReconcileStatement openReconcile(Database& db, std::int64_t account)
{
    auto today = db.prepare("SELECT date('now','localtime')");
    today.step();
    ReconcileStatement result{reconciledBalance(db,account),today.text(0),{}};
    auto last = latest(db,account);
    if (last.step()) {
        const Date context{std::chrono::year{2000}/1/1};
        auto day = parseDate(last.text(1),DateOrder::YearMonthDay,context,context);
        if (day)
            result.date = isoDate(addMonths(*day,1));
    }
    auto q = db.prepare("SELECT t.id,t.date,t.payee,coalesce(sum(s.amount),0),t.cleared FROM txn t "
                        "LEFT JOIN split s ON s.txn_id=t.id WHERE t.account_id=?1 AND t.void=0 AND t.cleared<>2 "
                        "GROUP BY t.id ORDER BY t.date,t.id");
    q.bind(1,account);
    while (q.step())
        result.candidates.push_back({q.integer(0),q.text(1),q.text(2),q.integer(3),q.integer(4)==1});
    return result;
}

void finish(Ledger& ledger, std::int64_t account, const std::string& date, std::int64_t ending,
            const std::set<std::int64_t>& checked, bool adjust, std::optional<std::int64_t> confirmedAdjustment)
{
    ledger.write([&](Database& db) {
        mark(db,account,checked,2);
        auto difference = Money::fromCents(ending) - Money::fromCents(reconciledBalance(db,account));
        if (confirmedAdjustment && difference.cents()!=*confirmedAdjustment)
            throw std::runtime_error("The adjustment amount changed. Review the statement again.");
        if (difference.cents()) {
            if (!adjust)
                throw std::runtime_error("The statement does not balance.");
            db.prepare("INSERT INTO txn(account_id,date,payee,cleared) VALUES(?1,?2,'Balance Adjustment',2)")
                .bind(1,account).bind(2,date).run();
            db.prepare("INSERT INTO split(txn_id,seq,amount) VALUES(?1,0,?2)")
                .bind(1,db.lastInsertId()).bind(2,difference.cents()).run();
        }
        db.prepare("INSERT INTO reconciliation(account_id,statement_date,ending_balance) VALUES(?1,?2,?3)")
            .bind(1,account).bind(2,date).bind(3,ending).run();
    });
}

void finishLater(Ledger& ledger, std::int64_t account, const std::set<std::int64_t>& checked)
{
    ledger.write([&](Database& db) { mark(db,account,checked,1); });
}

std::optional<UnbalancedStatement> unbalancedStatement(Database& db, std::int64_t account, bool includeChanges)
{
    auto last = latest(db,account);
    if (!last.step())
        return std::nullopt;
    const auto difference = Money::fromCents(reconciledBalance(db,account)) - Money::fromCents(last.integer(2));
    if (!difference.cents())
        return std::nullopt;
    UnbalancedStatement result{difference.cents(), {}};
    if (!includeChanges)
        return result;
    // Use the statement's history entry where available, to distinguish writes
    // completed in the same second. Ignore actions that have been undone.
    auto q = db.prepare(R"(
        WITH changes AS (
            SELECT *, coalesce(after,before) AS image FROM change_log
            WHERE group_id NOT IN (SELECT group_id FROM undo_state)
              AND id > coalesce(
                (SELECT max(id) FROM change_log WHERE table_name='reconciliation'
                  AND action='insert' AND row_id=?2 AND json_extract(after,'$.completed_at')=?3 AND group_id NOT IN (SELECT group_id FROM undo_state)),
                (SELECT coalesce(max(id),0) FROM change_log WHERE at < ?3))
        ), tx AS (
            SELECT DISTINCT row_id AS id FROM changes WHERE table_name='txn'
              AND ((json_extract(before,'$.account_id')=?1 AND json_extract(before,'$.cleared')=2)
                OR (json_extract(after,'$.account_id')=?1 AND json_extract(after,'$.cleared')=2))
            UNION SELECT id FROM txn WHERE account_id=?1 AND cleared=2
        )
        SELECT c.action, coalesce(t.payee,json_extract(c.image,'$.payee'),
              (SELECT json_extract(coalesce(after,before),'$.payee') FROM change_log
               WHERE table_name='txn' AND row_id=tx.id ORDER BY id DESC LIMIT 1),''),
              tx.id, c.at, c.table_name, json_extract(c.before,'$.amount'), json_extract(c.after,'$.amount')
        FROM changes c JOIN tx ON tx.id=CASE WHEN c.table_name='txn' THEN c.row_id
                                    ELSE json_extract(c.image,'$.txn_id') END
        LEFT JOIN txn t ON t.id=tx.id
        WHERE c.table_name IN ('txn','split','invest')
        ORDER BY c.id
    )");
    q.bind(1,account).bind(2,last.integer(0)).bind(3,last.text(3));
    while (q.step()) {
        std::string change = q.text(3) + " — " + q.text(0) + " "
            + (q.text(4) == "split" ? "line of " : q.text(4) == "invest" ? "investment action of " : "")
            + q.text(1) + " (transaction " + std::to_string(q.integer(2)) + ")";
        if (q.optionalInteger(5) != q.optionalInteger(6)) {
            change += " " + (q.isNull(5) ? std::string("—") : Money::fromCents(q.integer(5)).toString())
                + " → " + (q.isNull(6) ? std::string("—") : Money::fromCents(q.integer(6)).toString());
        }
        result.changes.push_back(std::move(change));
    }
    auto deleted = db.prepare(R"(
        SELECT DISTINCT json_extract(c.after,'$.payee'), c.row_id
        FROM outside_delete d JOIN change_log c ON c.table_name='txn' AND d.row_key=json_array(c.row_id)
        WHERE d.table_name='txn' AND d.group_id > c.group_id
          AND json_extract(c.after,'$.account_id')=?1 AND json_extract(c.after,'$.cleared')=2
          AND c.group_id NOT IN (SELECT group_id FROM undo_state)
          AND d.group_id > coalesce((SELECT max(group_id) FROM change_log
            WHERE table_name='reconciliation' AND action='insert' AND row_id=?2
            AND json_extract(after,'$.completed_at')=?3 AND group_id NOT IN (SELECT group_id FROM undo_state)),0)
    )");
    deleted.bind(1,account).bind(2,last.integer(0)).bind(3,last.text(3));
    while (deleted.step())
        result.changes.push_back("Deleted outside history: "+deleted.text(0)+" (transaction "+std::to_string(deleted.integer(1))+")");
    return result;
}

std::optional<std::int64_t> offeredBalance(Database& db, std::int64_t account, const std::string& date)
{
    auto q = db.prepare("SELECT b.balance FROM feed_balance b JOIN feed_link l USING(provider,external_account_id) "
                        "WHERE l.account_id=?1 AND b.balance_date=?2 ORDER BY b.provider");
    q.bind(1,account).bind(2,date);
    if (!q.step())
        return std::nullopt;
    auto balance = q.integer(0);
    while (q.step())
        if (q.integer(0)!=balance)
            return std::nullopt;
    return balance;
}

std::vector<BankBalanceCheck> bankBalanceChecks(Database& db, std::int64_t account, bool latestOnly)
{
    auto q = db.prepare(std::string(R"(
        SELECT b.balance_date,b.balance,l.start_date,b.provider,b.external_account_id,
           (SELECT coalesce(sum(s.amount),0) FROM txn t JOIN split s ON s.txn_id=t.id
            WHERE t.account_id=l.account_id AND t.void=0 AND t.date<=b.balance_date),
           (SELECT coalesce(sum(s.amount),0) FROM txn t JOIN split s ON s.txn_id=t.id
            WHERE t.account_id=l.account_id AND t.void=0 AND t.cleared<>0 AND t.date<=b.balance_date),
           (SELECT coalesce(sum(s.amount),0) FROM txn t JOIN split s ON s.txn_id=t.id
            WHERE t.account_id=l.account_id AND t.void=0 AND t.cleared=0 AND t.date<=b.balance_date)
        FROM feed_balance b JOIN feed_link l USING(provider,external_account_id)
        WHERE l.account_id=?1 ORDER BY b.balance_date DESC,b.provider
    )") + (latestOnly ? " LIMIT 1" : ""));
    q.bind(1,account);
    std::vector<BankBalanceCheck> result;
    while (q.step()) {
        BankBalanceCheck check;
        check.date = q.text(0);
        check.bank = q.integer(1);
        check.registerBalance = q.integer(5);
        check.cleared = q.integer(6);
        check.unclearedBalance = q.integer(7);
        auto uncleared = db.prepare("SELECT t.date,t.payee,coalesce(sum(s.amount),0) FROM txn t "
            "LEFT JOIN split s ON s.txn_id=t.id WHERE t.account_id=?1 AND t.void=0 AND t.cleared=0 "
            "AND t.date<=?2 GROUP BY t.id ORDER BY t.date,t.id");
        uncleared.bind(1, account).bind(2, check.date);
        while (uncleared.step())
            check.unclearedEntries.push_back({uncleared.text(0), uncleared.text(1), uncleared.integer(2)});

        struct Pair {
            std::int64_t txnId, itemId;
            BankBalanceCheck::TimingDifference difference;
        };
        std::vector<Pair> pairs;
        auto timing = db.prepare(R"sql(
            WITH reg AS (
                SELECT t.id,t.account_id,t.date,t.payee,coalesce(sum(s.amount),0) AS amount
                FROM txn t LEFT JOIN split s ON s.txn_id=t.id
                WHERE t.account_id=?1 AND t.void=0
                  AND t.date BETWEEN date(?2,'-5 days') AND date(?2,'+5 days')
                GROUP BY t.id
            )
            SELECT r.id,r.date,r.payee,r.amount,f.id,f.posted,f.description
            FROM reg r JOIN feed_match m ON m.txn_id=r.id
            JOIN feed_item f ON f.id=m.feed_item_id
            JOIN feed_link l ON l.account_id=r.account_id
                 AND l.provider=f.provider
                 AND (f.external_account_id=l.external_account_id OR f.external_account_id IS NULL)
            WHERE f.amount=r.amount
              AND ((r.date>?2 AND r.date<=date(?2,'+5 days') AND f.posted>=date(?2,'-5 days') AND f.posted<=?2)
                OR (r.date<=?2 AND r.date>=date(?2,'-5 days') AND f.posted>?2 AND f.posted<=date(?2,'+5 days')))
            ORDER BY r.date,f.posted,r.id,f.id
        )sql");
        timing.bind(1, account).bind(2, check.date);
        while (timing.step()) {
            const bool registerAfter = timing.text(1) > check.date;
            pairs.push_back({timing.integer(0), timing.integer(4),
                {{timing.text(1), timing.text(2), timing.integer(3)}, timing.text(5), timing.text(6), registerAfter}});
        }
        std::map<std::int64_t, std::size_t> txnCounts, itemCounts;
        for (const auto& pair : pairs) {
            ++txnCounts[pair.txnId];
            ++itemCounts[pair.itemId];
        }
        for (const auto& pair : pairs) {
            if (txnCounts[pair.txnId] != 1 || itemCounts[pair.itemId] != 1)
                continue;
            check.timingAdjustment += pair.difference.registerAfterBank
                ? pair.difference.entry.amount : -pair.difference.entry.amount;
            check.timingDifferences.push_back(pair.difference);
        }

        if (check.bank!=check.registerBalance) {
            auto pending = db.prepare("SELECT posted,description,amount FROM feed_item f WHERE account_id=?1 "
                "AND provider=?2 AND (external_account_id=?3 OR external_account_id IS NULL) AND posted BETWEEN ?4 AND ?5 "
                "AND NOT EXISTS(SELECT 1 FROM feed_match WHERE feed_item_id=f.id) "
                "AND NOT EXISTS(SELECT 1 FROM feed_ignore WHERE feed_item_id=f.id) ORDER BY posted,id");
            pending.bind(1,account).bind(2,q.text(3)).bind(3,q.text(4)).bind(4,q.text(2)).bind(5,check.date);
            while (pending.step())
                check.pending.push_back(pending.text(0)+" "+pending.text(1)+" "+Money::fromCents(pending.integer(2)).toString());
            auto unmatched = db.prepare("SELECT t.date,t.payee,coalesce(sum(s.amount),0) FROM txn t "
                "LEFT JOIN split s ON s.txn_id=t.id WHERE t.account_id=?1 AND t.void=0 AND t.cleared<>0 "
                "AND t.date BETWEEN ?2 AND ?3 AND NOT EXISTS(SELECT 1 FROM feed_match m JOIN feed_item f "
                "ON f.id=m.feed_item_id WHERE m.txn_id=t.id AND f.provider=?4 AND (f.external_account_id=?5 OR f.external_account_id IS NULL) AND f.posted BETWEEN ?2 AND ?3) "
                "GROUP BY t.id ORDER BY t.date,t.id");
            unmatched.bind(1,account).bind(2,q.text(2)).bind(3,check.date).bind(4,q.text(3)).bind(5,q.text(4));
            while (unmatched.step())
                check.unmatched.push_back(unmatched.text(0)+" "+unmatched.text(1)+" "+Money::fromCents(unmatched.integer(2)).toString());
        }
        result.push_back(std::move(check));
    }
    return result;
}

} // namespace core

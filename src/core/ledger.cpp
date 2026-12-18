// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ledger.h"

#include "core/schema.h"
#include "core/sql_files.h"

namespace core {
namespace {

std::vector<Violation> collect(Statement& query)
{
    std::vector<Violation> result;
    while (query.step())
        result.push_back({query.integer(0), query.text(1), query.text(2)});
    return result;
}

std::string describe(const std::vector<Violation>& violations)
{
    std::string text = "Change refused:";
    for (const Violation& v : violations)
        text += " " + v.kind + " (transaction " + std::to_string(v.txnId) + (v.detail.empty() ? "" : ", " + v.detail) + ");";
    return text;
}

} // namespace

RefusedChange::RefusedChange(std::vector<Violation> violations)
    : std::runtime_error(describe(violations)), violations_(std::move(violations))
{
}

Ledger::Ledger(Database& db)
    : db_(db)
{
    openSchema(db_);
    if (!db_.inspecting())
        db_.exec(sql::kConnection);
}

void Ledger::write(const std::function<void(Database&)>& change, Mode mode)
{
    if (db_.inspecting())
        throw DatabaseError("Cannot edit an inspection snapshot.");
    Transaction transaction(db_);
    db_.exec("DELETE FROM temp.touched; UPDATE session_state SET group_id = group_id + 1");
    if (mode == Mode::Bulk) {
        const std::int64_t logging = db_.queryInt("SELECT logging FROM session_state");
        db_.exec("UPDATE session_state SET logging = 0, indexing = 0");
        change(db_);
        db_.prepare("UPDATE session_state SET logging = ?1, indexing = 1").bind(1, logging).run();
        db_.exec("INSERT INTO txn_search (txn_search) VALUES ('rebuild')");
    } else if (mode == Mode::Replay) {
        const std::int64_t logging = db_.queryInt("SELECT logging FROM session_state");
        db_.exec("UPDATE session_state SET logging = 0");
        change(db_);
        db_.prepare("UPDATE session_state SET logging = ?1").bind(1, logging).run();
    } else {
        change(db_);
        // A new change: what was undone can't be redone after it.
        db_.exec("UPDATE undo_state SET state = 'abandoned' WHERE state = 'undone' AND EXISTS "
                 "(SELECT 1 FROM change_log WHERE group_id = (SELECT group_id FROM session_state))");
    }
    Statement check = db_.prepare(
        "SELECT txn_id, kind, detail FROM violations WHERE txn_id IN (SELECT id FROM temp.touched) "
        "ORDER BY txn_id, kind");
    std::vector<Violation> broken = collect(check);
    if (!broken.empty())
        throw RefusedChange(std::move(broken)); // The transaction rolls back.
    transaction.commit();
}

std::vector<Violation> Ledger::violations()
{
    Statement query = db_.prepare("SELECT txn_id, kind, detail FROM violations ORDER BY txn_id, kind");
    return collect(query);
}

} // namespace core

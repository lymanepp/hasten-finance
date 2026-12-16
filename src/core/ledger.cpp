// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ledger.h"

#include "core/schema.h"

namespace core {
namespace {

// Temporary triggers note every transaction a change touches, including the
// other side of a transfer, so only those are checked before committing.
const char* const kTracking = R"SQL(
CREATE TEMP TABLE IF NOT EXISTS touched (id INTEGER); -- Repeats are harmless.
CREATE TEMP TRIGGER IF NOT EXISTS touched_txn_insert AFTER INSERT ON main.txn BEGIN
    INSERT INTO touched VALUES (NEW.id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_txn_update AFTER UPDATE ON main.txn BEGIN
    INSERT INTO touched VALUES (OLD.id), (NEW.id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_split_insert AFTER INSERT ON main.split BEGIN
    INSERT INTO touched VALUES (NEW.txn_id);
    INSERT INTO touched SELECT txn_id FROM main.split WHERE id = NEW.partner_id;
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_split_update AFTER UPDATE ON main.split BEGIN
    INSERT INTO touched VALUES (OLD.txn_id), (NEW.txn_id);
    INSERT INTO touched SELECT txn_id FROM main.split WHERE id IN (OLD.partner_id, NEW.partner_id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_split_delete BEFORE DELETE ON main.split BEGIN
    INSERT INTO touched VALUES (OLD.txn_id);
    INSERT INTO touched SELECT txn_id FROM main.split WHERE id = OLD.partner_id OR partner_id = OLD.id;
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_invest_insert AFTER INSERT ON main.invest BEGIN
    INSERT INTO touched VALUES (NEW.txn_id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_invest_update AFTER UPDATE ON main.invest BEGIN
    INSERT INTO touched VALUES (OLD.txn_id), (NEW.txn_id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_review_update AFTER UPDATE ON main.review BEGIN
    INSERT INTO touched VALUES (OLD.txn_id), (NEW.txn_id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_review_delete AFTER DELETE ON main.review BEGIN
    INSERT INTO touched VALUES (OLD.txn_id);
END;
)SQL";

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
    db_.exec(kTracking);
}

void Ledger::write(const std::function<void(Database&)>& change)
{
    Transaction transaction(db_);
    db_.exec("DELETE FROM temp.touched; UPDATE session_state SET group_id = group_id + 1");
    change(db_);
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

void Ledger::setHistory(bool on)
{
    Statement update = db_.prepare("UPDATE session_state SET logging = ?1");
    update.bind(1, on ? 1 : 0);
    update.run();
}

} // namespace core

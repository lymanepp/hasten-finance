// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/entry.h"

#include <stdexcept>

namespace core {
namespace {
// What kind of lines an existing transaction has.
struct Shape {
    std::int64_t account = 0, lines = 0, transfers = 0, invest = 0;
};

Shape shapeOf(Database& db, std::int64_t id)
{
    auto query = db.prepare("SELECT t.account_id, "
                            "(SELECT count(*) FROM split WHERE txn_id = t.id), "
                            "(SELECT count(*) FROM split WHERE txn_id = t.id AND transfer_account_id IS NOT NULL), "
                            "(SELECT count(*) FROM invest WHERE txn_id = t.id) "
                            "FROM txn t WHERE t.id = ?1");
    query.bind(1, id);
    if (!query.step())
        throw std::runtime_error("That transaction is no longer in the ledger.");
    return {query.integer(0), query.integer(1), query.integer(2), query.integer(3)};
}
} // namespace

std::int64_t saveEntry(Ledger& ledger, const Entry& entry)
{
    std::int64_t id = entry.id;
    ledger.write([&](Database& db) {
        if (id == 0) {
            if (!entry.line)
                throw std::runtime_error("A new transaction needs a line.");
            db.prepare("INSERT INTO txn (account_id, date, num, payee, memo) VALUES (?1, ?2, ?3, ?4, ?5)")
                .bind(1, entry.account).bind(2, entry.date).bind(3, entry.num).bind(4, entry.payee).bind(5, entry.memo)
                .run();
            id = db.lastInsertId();
            db.prepare("INSERT INTO split (txn_id, seq, category_id, memo, amount) VALUES (?1, 0, ?2, ?3, ?4)")
                .bind(1, id).bind(2, entry.line->category).bind(3, entry.line->memo).bind(4, entry.line->amount)
                .run();
            return;
        }
        const Shape shape = shapeOf(db, id);
        if (shape.account != entry.account)
            throw std::runtime_error("That transaction belongs to another account.");
        if (shape.invest)
            throw std::runtime_error("Investment transactions can't be changed yet.");
        db.prepare("UPDATE txn SET date = ?2, num = ?3, payee = ?4, memo = ?5 WHERE id = ?1")
            .bind(1, id).bind(2, entry.date).bind(3, entry.num).bind(4, entry.payee).bind(5, entry.memo)
            .run();
        if (entry.line) {
            if (shape.lines != 1 || shape.transfers != 0)
                throw std::runtime_error("A split's or a transfer's lines can't be changed here.");
            db.prepare("UPDATE split SET category_id = ?2, memo = ?3, amount = ?4 WHERE txn_id = ?1")
                .bind(1, id).bind(2, entry.line->category).bind(3, entry.line->memo).bind(4, entry.line->amount)
                .run();
        }
    });
    return id;
}

void deleteEntry(Ledger& ledger, std::int64_t id)
{
    ledger.write([&](Database& db) {
        const Shape shape = shapeOf(db, id);
        if (shape.transfers)
            throw std::runtime_error("A transfer can't be deleted yet.");
        if (shape.invest)
            throw std::runtime_error("Investment transactions can't be changed yet.");
        db.prepare("DELETE FROM txn WHERE id = ?1").bind(1, id).run();
    });
}

} // namespace core

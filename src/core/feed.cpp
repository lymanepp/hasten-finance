// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/feed.h"

#include "core/database.h"

#include <stdexcept>

namespace core {

std::size_t storeFeed(Database& db, const FeedBatch& batch)
{
    if (batch.provider.empty())
        throw std::invalid_argument("Missing feed provider");

    Transaction transaction(db);
    auto insert = db.prepare(
        "INSERT INTO feed_item(account_id, provider, provider_txn_id, posted, amount, description, raw) "
        "VALUES (?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(account_id, provider, provider_txn_id) DO NOTHING");
    auto link = db.prepare("SELECT account_id, start_date FROM feed_link WHERE provider = ?1 AND external_account_id = ?2");
    std::size_t added = 0;
    for (const auto& account : batch.accounts) {
        if (account.externalId.empty())
            throw std::invalid_argument("Missing feed account ID");
        link.reset();
        link.bind(1, batch.provider).bind(2, account.externalId);
        if (!link.step())
            continue;
        const std::int64_t accountId = link.integer(0);
        const std::string start = link.text(1);
        link.reset();
        for (const auto& item : account.items) {
            if (item.transactionId.empty())
                throw std::invalid_argument("Missing feed transaction ID");
            if (item.posted.size() == start.size() && item.posted < start) // A malformed date reaches the CHECK.  Dates are YYYY-MM-DD, so text order is date order.
                continue;
            insert.bind(1, accountId).bind(2, batch.provider).bind(3, item.transactionId)
                .bind(4, item.posted).bind(5, item.amount.cents()).bind(6, item.description)
                .bind(7, item.raw).run();
            if (db.changes() != 0)
                ++added;
        }
    }
    transaction.commit();
    return added;
}

} // namespace core

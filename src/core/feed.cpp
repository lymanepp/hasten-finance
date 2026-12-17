// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/feed.h"

#include "core/database.h"

#include <stdexcept>

namespace core {

std::size_t storeFeed(Database& db, const FeedBatch& batch, const FeedBindings& bindings)
{
    if (batch.provider.empty())
        throw std::invalid_argument("Missing feed provider");

    Transaction transaction(db);
    auto insert = db.prepare(
        "INSERT INTO feed_item(account_id, provider, provider_txn_id, posted, amount, description, raw) "
        "VALUES (?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(account_id, provider, provider_txn_id) DO NOTHING");
    std::size_t added = 0;
    for (const auto& account : batch.accounts) {
        if (account.externalId.empty())
            throw std::invalid_argument("Missing feed account ID");
        const auto binding = bindings.find(account.externalId);
        if (binding == bindings.end())
            continue;
        for (const auto& item : account.items) {
            if (item.transactionId.empty())
                throw std::invalid_argument("Missing feed transaction ID");
            insert.bind(1, binding->second).bind(2, batch.provider).bind(3, item.transactionId)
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

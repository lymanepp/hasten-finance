// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/dates.h"
#include "core/money.h"

#include <string>
#include <vector>

namespace core {

class Database;

struct PostedItem {
    std::string transactionId;
    std::string posted; // YYYY-MM-DD in the bank's calendar
    Money amount; // Signed change to the account balance
    std::string description;
    std::string raw; // Original transaction only, never credentials or headers
};

struct FeedAccount {
    std::string externalId;
    std::string name;
    std::vector<PostedItem> items;
};

struct FeedBatch {
    std::string provider; // Stable identifier, independent of display name
    std::vector<FeedAccount> accounts;
};

// One authenticated connection. Adapters own credentials, protocol limits,
// pagination and pending-item filtering. Fetch on a worker before writing.
// Report failures by exception without including secrets in the message.
class FeedProvider {
public:
    virtual ~FeedProvider() = default;
    virtual FeedBatch fetchPosted(Date first, Date last) = 0; // Inclusive
};

// Stores the batch's items for the accounts linked in feed_link under the
// batch's provider; unlinked accounts stay out, and so do items posted
// before the link's start date. Returns newly stored items. Matching to
// ledger entries is a separate step.
std::size_t storeFeed(Database& db, const FeedBatch& batch);

} // namespace core

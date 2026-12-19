// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/rename.h"
#include <vector>

namespace core {
class Ledger;

struct ConflictVersion {
    std::int64_t id = 0;
    std::string posted, description, received;
    std::int64_t amount = 0;
    std::string externalAccountId;
};
struct DownloadConflict {
    std::int64_t feedItemId = 0;
    std::string posted, description;
    std::int64_t amount = 0;
    std::string sourceAccountId;
    std::vector<ConflictVersion> versions;
    std::optional<std::int64_t> matchedTxn;
    bool matchedReconciled = false;
};
struct DownloadListItem {
    std::int64_t id = 0;
    std::string posted, description;
    std::int64_t amount = 0;
    bool ignored = false;
};
std::vector<DownloadListItem> downloadedItems(Database& db, std::int64_t account);
struct AcceptanceDetails {
    std::string date, payee, memo;
    std::int64_t amount = 0;
    std::optional<std::int64_t> category;
    std::optional<std::int64_t> transfer;
};
AcceptanceDetails downloadAcceptanceDetails(Database& db, std::int64_t item);
std::vector<DownloadConflict> downloadConflicts(Database& db, std::int64_t account);
void keepCurrentDownload(Ledger& ledger, std::int64_t item, const std::vector<std::int64_t>& displayedVersions);
void useLatestDownload(Ledger& ledger, std::int64_t item, const std::vector<std::int64_t>& displayedVersions);

// Each call commits a single edit group or throws without changing the ledger.
std::int64_t accept(Ledger& ledger, std::int64_t item);
std::int64_t acceptReviewed(Ledger& ledger, std::int64_t item, std::optional<std::int64_t> partner);
std::int64_t acceptReviewed(Ledger& ledger, std::int64_t item, std::optional<std::int64_t> partner,
                            const AcceptanceDetails& details);
void rejectTransfer(Ledger& ledger, std::int64_t item, std::int64_t other);
void match(Ledger& ledger, std::int64_t item, std::int64_t txn);
void ignore(Ledger& ledger, std::int64_t item);
void restore(Ledger& ledger, std::int64_t item);
std::size_t acceptAll(Ledger& ledger, std::int64_t account);
void unmatch(Ledger& ledger, std::int64_t txn);
// Inside an existing write, with the same reconciliation guard as Unmatch.
void releaseMatch(Database& db, std::int64_t txn);
void editRule(Ledger& ledger, std::int64_t id, const RenameRule& rule);
void removeRule(Ledger& ledger, std::int64_t id);

// Inside saveEntry's write, after a payee edit.
void learnDownloadName(Database& db, std::int64_t txn, const std::string& payee);
} // namespace core

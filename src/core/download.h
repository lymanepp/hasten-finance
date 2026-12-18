// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/rename.h"

namespace core {
class Ledger;

// Each call commits a single edit group or throws without changing the ledger.
std::int64_t accept(Ledger& ledger, std::int64_t item);
std::int64_t acceptReviewed(Ledger& ledger, std::int64_t item, std::optional<std::int64_t> partner);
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

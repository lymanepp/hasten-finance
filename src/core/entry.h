// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/ledger.h"

#include <cstdint>
#include <optional>
#include <string>

namespace core {

// One line of a simple transaction: a category (or none) and an amount.
struct EntryLine {
    std::optional<std::int64_t> category; // Empty for an uncategorized line.
    std::string memo;
    std::int64_t amount = 0; // Cents; negative for a payment.
};

// A transaction as typed in the register. Saving goes through the ledger's
// write path, so the rules are checked and the change is logged for undo.
struct Entry {
    std::int64_t id = 0; // 0 for a new transaction.
    std::int64_t account = 0;
    std::string date;    // ISO, YYYY-MM-DD.
    std::string num, payee, memo;
    // The line of a simple transaction. Absent, an existing transaction's
    // lines are left as they are: a split's lines change in its Split window.
    std::optional<EntryLine> line;
};

// Saves a new or changed transaction and returns its ID. Throws
// RefusedChange or std::runtime_error with nothing saved. Changing the line
// of a transfer or a split isn't done here.
std::int64_t saveEntry(Ledger& ledger, const Entry& entry);

// Deletes a transaction. A transfer, or an investment action, is refused.
void deleteEntry(Ledger& ledger, std::int64_t id);

} // namespace core

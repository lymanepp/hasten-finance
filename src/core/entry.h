// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/ledger.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace core {

// One line of a simple transaction: a category, a transfer to another
// account, or neither.
struct EntryLine {
    std::optional<std::int64_t> category;
    std::optional<std::int64_t> transfer; // The other account.
    std::string memo;
    std::int64_t amount = 0; // Cents; negative for a payment.
    std::int64_t id = 0;     // The existing line, in `Entry::lines`; 0 for a new one.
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
    // Every line, in order, as the Split window gives them; set instead of
    // `line`. Each existing line is named by its ID; a line left out is
    // deleted, and one with ID 0 is added.
    std::optional<std::vector<EntryLine>> lines = std::nullopt;
};

// Saves a new or changed transaction and returns its ID. Throws
// RefusedChange or std::runtime_error with nothing saved.
//
// A transfer keeps its other side in step: created with it, given its date,
// payee and opposite amount, moved when the line goes to another account,
// and deleted when the line stops being a transfer, or is deleted. Each
// line of a split is its own transfer, with its own other side. When the other side is
// a line of a split, or an investment action, it isn't changed from here:
// only this side's number and memo, and the payee, can change.
//
// A payee not memorized yet is memorized, in the same change, with the
// transaction's memo and lines and their tags, without amounts. One already
// memorized is left as it is.
std::int64_t saveEntry(Ledger& ledger, const Entry& entry);

// What a payee fills in, for autofill: the memo and each line's category
// or transfer and memo. Never amounts: a payee's amount differs each time.
struct RecalledLine {
    std::optional<std::int64_t> category;
    std::optional<std::int64_t> transfer; // The other account.
    std::string memo;
};
struct Recall {
    std::string memo;
    std::vector<RecalledLine> lines;
};

// What `payee` (any case) filled in last: its most recent transaction,
// preferring one in `account`, and one dated through today to one dated
// later (a future one only when there's nothing else), or if it has none, its memorized payee, as
// imported from Quicken or memorized by saveEntry. A transfer to `account`
// itself is left without a category. Investment actions aren't recalled.
std::optional<Recall> recallPayee(Database& db, std::int64_t account, const std::string& payee);

// Deletes a transaction, and the other side of each of its transfers.
void deleteEntry(Ledger& ledger, std::int64_t id);

// Creates a category from a path such as "Auto:Fuel", adding any missing
// parent with the same kind, and returns its ID.
std::int64_t createCategory(Ledger& ledger, const std::string& path, const std::string& kind);

} // namespace core

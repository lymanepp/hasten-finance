// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/ledger.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace core {

// One user action in the edit history (decision 7): the changes of one
// ledger write, which undo takes back together and redo puts back.
struct HistoryStep {
    std::int64_t group = 0;
    // What it was, to name in the menu: "new transaction Market, 2024-06-01",
    // "deleted transaction …", "change to …", "new category Health" or
    // "change".
    std::string description;
    // The transactions it changed, the one acted on first, such as both
    // sides of a transfer: the screen shows where the change happened.
    std::vector<std::int64_t> transactions;
};

// What Undo would take back: the newest action not undone yet. Actions
// abandoned (undone, then followed by a new change) are passed over.
std::optional<HistoryStep> nextUndo(Database& db);
// What Redo would put back: the action undone last, until a new change.
std::optional<HistoryStep> nextRedo(Database& db);

// Take back, or put back, one action: every change in it, newest first for
// undo and oldest first for redo, as one write. The rules are checked as for
// any write, so the result is refused, with nothing changed, if it would
// break one. Not logged again, and kept across restarts. Throws
// std::runtime_error when there's nothing to undo or redo.
HistoryStep undo(Ledger& ledger);
HistoryStep redo(Ledger& ledger);

} // namespace core

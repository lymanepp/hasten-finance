// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/database.h"

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace core {

struct Violation {
    std::int64_t txnId = 0;
    std::string kind;
    std::string detail;
};

// A change that would break a rule in the `violations` view.
class RefusedChange : public std::runtime_error {
public:
    explicit RefusedChange(std::vector<Violation> violations);
    const std::vector<Violation>& violations() const { return violations_; }

private:
    std::vector<Violation> violations_;
};

// The single write path (docs/DATABASE.md, "How the rules are enforced").
// Every change runs inside one SQLite transaction; before it commits, the
// transactions it touched are checked against the `violations` view, and
// the whole change is rolled back if any rule is broken.
class Ledger {
public:
    explicit Ledger(Database& db); // Checks identity. Only writable connections create or upgrade.

    // A bulk write, such as an import, skips the edit history (change_log)
    // and the search index's row-by-row updates, and rebuilds the search
    // index once at the end. The settings are changed and put back inside
    // the write's own transaction, so a failure or a crash can't leave them
    // off.
    // A replay, undo or redo putting back changes already in the history,
    // isn't logged again, and leaves what can be redone as it is. A normal
    // write that changes anything logged abandons what was undone: it can
    // no longer be redone.
    enum class Mode { Normal, Bulk, Replay };

    // Runs `change`, then commits it, or throws RefusedChange or
    // DatabaseError with nothing saved.
    void write(const std::function<void(Database&)>& change, Mode mode = Mode::Normal);

    // Every broken rule in the file, for the validator and the daily check.
    std::vector<Violation> violations();

    Database& database() { return db_; }

private:
    Database& db_;
};

} // namespace core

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
    explicit Ledger(Database& db); // Creates or upgrades the schema.

    // Runs `change`, then commits it, or throws RefusedChange or
    // DatabaseError with nothing saved.
    void write(const std::function<void(Database&)>& change);

    // Every broken rule in the file, for the validator and the daily check.
    std::vector<Violation> violations();

    // Turns the edit history (change_log) off for bulk work such as an import.
    void setHistory(bool on);

    Database& database() { return db_; }

private:
    Database& db_;
};

} // namespace core

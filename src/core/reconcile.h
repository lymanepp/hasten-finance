// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/dates.h"
#include "core/ledger.h"
#include <set>

namespace core {

struct ReconcileCandidate {
    std::int64_t id;
    std::string date, payee;
    std::int64_t amount;
    bool cleared;
    bool operator==(const ReconcileCandidate&) const = default;
};

struct ReconcileStatement {
    std::int64_t opening;
    std::string date;
    std::vector<ReconcileCandidate> candidates;
};

std::int64_t reconciledBalance(Database& db, std::int64_t account);
ReconcileStatement openReconcile(Database& db, std::int64_t account);
// `date` is canonical YYYY-MM-DD; the UI formats and parses it by preference.
void finish(Ledger& ledger, std::int64_t account, const std::string& date, std::int64_t ending,
            const std::set<std::int64_t>& checked, bool adjust = false,
            std::optional<std::int64_t> confirmedAdjustment = std::nullopt);
void finishLater(Ledger& ledger, std::int64_t account, const std::set<std::int64_t>& checked);

struct UnbalancedStatement {
    std::int64_t difference; // Current reconciled balance minus statement ending.
    std::vector<std::string> changes;
};
std::optional<UnbalancedStatement> unbalancedStatement(Database& db, std::int64_t account, bool includeChanges = true);

struct BankBalanceCheck {
    std::string date;
    std::int64_t bank, registerBalance, cleared, unclearedBalance;
    struct Entry {
        std::string date, payee;
        std::int64_t amount = 0;
    };
    struct TimingDifference {
        Entry entry;
        std::string posted, description;
        bool registerAfterBank = false;
    };
    std::vector<Entry> unclearedEntries;
    std::vector<TimingDifference> timingDifferences;
    std::int64_t timingAdjustment = 0;
    std::vector<std::string> pending, unmatched;
};
std::vector<BankBalanceCheck> bankBalanceChecks(Database& db, std::int64_t account, bool latestOnly = false);
// `date` is canonical YYYY-MM-DD.
std::optional<std::int64_t> offeredBalance(Database& db, std::int64_t account, const std::string& date);

} // namespace core

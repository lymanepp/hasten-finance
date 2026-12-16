// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/dates.h"
#include "core/ledger.h"
#include "core/qif.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The import validator (docs/DATABASE.md, "The validator").
namespace core::validate {

// Quicken's Account Balances report, saved as CSV.
struct BalanceReport {
    Date asOf;
    std::vector<std::pair<std::string, std::int64_t>> accounts; // Name and balance in cents.
};
BalanceReport readBalanceReport(std::string_view csv);
std::vector<std::vector<std::string>> readCsv(std::string_view text);

struct Check {
    std::string name;
    bool passed = true;
    std::vector<std::string> summary; // Counts only; safe to show anywhere.
    std::vector<std::string> details; // Each failure, which names accounts and amounts.
};

// 1. Every QIF record is in the database or on the review list.
Check everyRecord(Database& db, const qif::File& file);
// 2. The database's own rules hold.
Check rulesHold(Ledger& ledger);
// 3. Account balances equal Quicken's report; accounts not in the report are zero.
Check balancesMatch(Database& db, const BalanceReport& report);

} // namespace core::validate

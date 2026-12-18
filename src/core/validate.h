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

// Quicken's Portfolio Value report, saved as tab-separated text.
struct PortfolioReport {
    struct Holding {
        std::string security;
        std::int64_t shares = 0; // Millionths, as shown: to 4 decimals.
        std::int64_t price = 0;  // Millionths, as shown: to 4 decimals.
    };
    struct Account {
        std::string name;
        std::optional<std::int64_t> cashCents;
        std::vector<Holding> holdings;
    };
    Date asOf;
    std::vector<Account> accounts;
};
PortfolioReport readPortfolioReport(std::string_view text);
std::vector<std::vector<std::string>> readCsv(std::string_view text);

struct Check {
    std::string name;
    bool passed = true;
    std::vector<std::string> summary; // Counts only; safe to show anywhere.
    std::vector<std::string> details; // Failures and review notes, which can name accounts and amounts.
};

Check sourceIdentity(Database& db, std::string_view bytes);
// 1. Every QIF record is in the database or on the review list.
Check everyRecord(Database& db, const qif::File& file);
// 2. The database's own rules hold.
Check rulesHold(Ledger& ledger);

inline constexpr char kDifferentDatePairs[] =
    "SELECT count(*) FROM split s JOIN split p ON p.id=s.partner_id "
    "JOIN txn t ON t.id=s.txn_id JOIN txn u ON u.id=p.txn_id WHERE s.id<p.id AND t.date<>u.date";
// 3. Account balances equal Quicken's report; accounts not in the report are zero.
Check balancesMatch(Database& db, const BalanceReport& report);
// 4. Shares and cash per investment account equal Quicken's Portfolio Value
// report; investment accounts not in it hold nothing. Prices that differ are
// counted and listed but don't fail the check: they come from Quicken's
// price history, not from the import.
Check holdingsMatch(Database& db, const PortfolioReport& report);

} // namespace core::validate

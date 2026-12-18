// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/database.h"
#include "core/dates.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace core {

// Keep original amounts for editing and history. Financial queries use only
// contributing transactions, including when replaying investment actions.
inline const std::string kContributes = "t.void = 0";

std::string isoDate(Date date); // "2026-12-16"

// The sum of an account's cash lines up to and including `asOf`, in cents.
std::int64_t cashBalance(Database& db, std::int64_t accountId, Date asOf);

// Shares held per security (millionths) on `asOf`, replaying the account's
// investment actions in date order, with stock splits applied as they come.
std::map<std::int64_t, std::int64_t> holdings(Database& db, std::int64_t accountId, Date asOf);

// The latest price on or before `asOf` (millionths): from price history, or
// failing that from the security's latest transaction.
std::optional<std::int64_t> priceOn(Database& db, std::int64_t securityId, Date asOf);

// The date of the price priceOn() gives.
std::optional<std::string> priceDate(Database& db, std::int64_t securityId, Date asOf);

// What Quicken's Account Balances report shows: cash, plus the market value
// of the holdings for an investment account. As in Quicken, the holdings'
// exact values are added and the total rounded to the cent once, and a
// holding below zero is worth nothing.
std::int64_t accountBalance(Database& db, std::int64_t accountId, Date asOf);

// accountBalance() for every account at once, as the account list needs:
// one pass over the file for cash, then holdings for investment accounts.
std::map<std::int64_t, std::int64_t> accountBalances(Database& db, Date asOf);

} // namespace core

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/ledger.h"
#include "core/qif.h"

#include <map>
#include <string>

namespace core {

// What an import did, as counts only, so it is safe to show or share.
struct ImportResult {
    int accounts = 0;
    int closedAccounts = 0; // Empty and quiet for a year before the file's newest transaction.
    int categories = 0; // Including any created because a transaction used them.
    int unlistedCategories = 0;
    int tags = 0;
    int securities = 0;
    int prices = 0;
    int duplicatePrices = 0; // Same security and date; the later one is kept.
    int transactions = 0;
    int lines = 0;
    int transferPairs = 0;
    int combinedTransfers = 0; // One line on one side for several on the other; split to match.
    int selfTransfers = 0; // Opening balances and cash moved inside an investment account.
    int memorized = 0;
    int sourceLines = 0;
    std::map<std::string, int> review; // Review items by kind.
};

// Imports a parsed QIF file into a new, empty database, in one change
// through the write path (docs/DATABASE.md, "Importing QIF"). Throws if the
// database already has accounts, or RefusedChange if the result would break
// a rule that isn't on the review list; either way nothing is saved.
ImportResult importQif(Ledger& ledger, const qif::File& file, const std::string& fileName,
                       const std::string& sha256);

} // namespace core

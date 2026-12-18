// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace core {

class Database;

// A suggestion at or above this confidence may be taken by Accept All; below
// it the item waits on the review list. Never accepted silently.
inline constexpr double kAutoAcceptConfidence = 0.75;

// One transaction that could be the item (decision 10, "Candidates").
struct Candidate {
    std::int64_t txnId = 0;
    std::string date;
    std::string payee;
    int gapDays = 0; // The item's posted date minus the transaction's date
    bool noAmount = false; // Entered with a zero amount; a match gives it the item's
    double cost = 0; // Lower is better; see matcher.cpp
};

enum class MatchOutcome {
    PossibleDuplicate,
    NoCandidate, // Accept only
    Review, // Candidates, but too uncertain to take without asking
    Suggested, // confidence >= kAutoAcceptConfidence
};

struct DownloadTransfer {
    std::int64_t item;
    std::string account, posted, description;
    bool outgoing;
};

struct ItemSuggestion {
    std::int64_t feedItemId = 0;
    std::string name; // downloadedName(description)
    std::string payee; // From a renaming rule, else a learned link, else name
    std::optional<std::int64_t> categoryId; // From a renaming rule
    std::vector<Candidate> candidates; // The suggestion first, then by cost
    std::optional<std::int64_t> suggestedTxnId; // Set for Review and Suggested
    std::optional<Candidate> duplicate; // Already matched, never selectable
    double confidence = 0; // 0..1
    MatchOutcome outcome = MatchOutcome::NoCandidate;
    std::optional<DownloadTransfer> transfer = std::nullopt;
};

// Read-only. Covers the account's feed items that are neither matched nor
// ignored, in posted-date order. The balance check of the plan (rule 4) is
// not done: feed data carries no balances yet.
std::vector<ItemSuggestion> suggestMatches(Database& db, std::int64_t accountId);

} // namespace core

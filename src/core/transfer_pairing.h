// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <optional>
#include <vector>

namespace core {
inline constexpr int kFeedTransferTolerance = 5;

enum class PairStatus { NoOpposite, Ambiguous, Superseded, Paired };
struct TransferLine {
    std::int64_t key, account;
    std::optional<std::int64_t> other;
    std::int64_t cents;
    int day;
    PairStatus status = PairStatus::NoOpposite;
    std::optional<std::int64_t> partner = std::nullopt;
};

// Input order breaks date ties. Supply either known destinations (QIF)
// or all unknown (downloads, requiring exactly one option on each side).
std::vector<TransferLine> pairTransfers(std::vector<TransferLine> lines, int tolerance);
} // namespace core

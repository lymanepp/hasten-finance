// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/transfer_pairing.h"
#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <map>
#include <tuple>

namespace core {
namespace {
using std::int64_t;
struct Transfer {
    int64_t account;
    std::optional<int64_t> other;
    int64_t cents;
    int day;
    Transfer* choice = nullptr;
    bool tie = false;
    bool hadCandidate = false;
};

using Lines = std::vector<Transfer*>;

// A path ends at a pair of positions in the two sorted lists. Maximize
// the number of pairs first, then minimize the sum of their date gaps.
// Keep only improvements to the best path for each prefix of the right
// list. This avoids a dense matrix for recurring transfers.
void orderedPairs(const Lines& left, const Lines& right, int tolerance)
{
    struct Path {
        Transfer* a;
        Transfer* b;
        std::size_t previous;
        int count;
        int64_t cost;
        bool better(const Path& other) const
        {
            return count != other.count ? count > other.count : cost < other.cost;
        }
    };
    std::vector<Path> paths{{nullptr, nullptr, 0, 0, 0}};
    std::map<std::size_t, std::size_t> best{{0, 0}}; // right prefix length -> path index
    for (Transfer* a : left) {
        // Descending positions prevent using this same left line twice.
        auto end = std::upper_bound(right.begin(), right.end(), a->day + tolerance,
                                    [](int day, const Transfer* b) { return day < b->day; });
        while (end != right.begin()) {
            Transfer* b = *--end;
            if (b->day < a->day - tolerance)
                break;
            a->hadCandidate = b->hadCandidate = true;
            const auto pos = static_cast<std::size_t>(end - right.begin()) + 1;
            auto at = best.lower_bound(pos);
            const auto prior = std::prev(at)->second;
            const Path next{a, b, prior, paths[prior].count + 1, paths[prior].cost + std::abs(a->day - b->day)};
            if (at != best.end() && at->first == pos && !next.better(paths[at->second]))
                continue;
            while (at != best.end() && !paths[at->second].better(next))
                at = best.erase(at);
            best.emplace_hint(at, pos, paths.size());
            paths.push_back(next);
        }
    }
    for (auto i = best.rbegin()->second; i; i = paths[i].previous) {
        const auto& path = paths[i];
        path.a->choice = path.b;
        path.b->choice = path.a;
    }
}

// An equal alternative is ambiguous even when file order broke the tie.
// A closer alternative matters if it remains available. Rejecting one
// pair can free an alternative to another, so check until stable.
bool rejectAmbiguous(const Lines& from, const Lines& to)
{
    bool changed = false;
    for (Transfer* a : from) {
        if (!a->choice)
            continue;
        const int gap = std::abs(a->day - a->choice->day);
        auto it = std::lower_bound(to.begin(), to.end(), a->day - gap,
                                   [](const Transfer* b, int day) { return b->day < day; });
        for (; it != to.end() && (*it)->day <= a->day + gap; ++it) {
            Transfer* b = *it;
            if (b == a->choice)
                continue;
            if (std::abs(a->day - b->day) == gap)
                a->tie = b->tie = a->choice->tie = true;
            else if (b->choice)
                continue;
            a->choice->choice = nullptr;
            a->choice = nullptr;
            changed = true;
            break;
        }
    }
    return changed;
}

// Resolve unknown destinations across the whole ledger before grouping.
// Count both directions before removing anything. Removing one ambiguous
// line must never make another look unique.
void inferAccounts(std::vector<Transfer>& nodes, int tolerance)
{
    std::multimap<int64_t, Transfer*> amounts;
    for (auto& t : nodes)
        amounts.emplace(t.cents, &t);
    for (auto& t : nodes) {
        if (t.cents == std::numeric_limits<int64_t>::min())
            continue;
        auto [it, end] = amounts.equal_range(-t.cents);
        for (; it != end; ++it) {
            auto* b = it->second;
            if (b->account == t.account || std::abs(b->day - t.day) > tolerance)
                continue;
            if (t.choice) {
                t.tie = true;
                break;
            }
            t.choice = b;
        }
    }
    for (auto& t : nodes) {
        if (t.choice && !t.tie && !t.choice->tie)
            t.other = t.choice->account;
        else if (t.choice)
            t.tie = true;
    }
    for (auto& t : nodes)
        t.choice = nullptr;
}
} // namespace

std::vector<TransferLine> pairTransfers(std::vector<TransferLine> lines, int tolerance)
{
    std::vector<Transfer> nodes;
    for (const auto& l : lines)
        nodes.push_back({l.account, l.other, l.cents, l.day});
    if (!lines.empty() && !lines.front().other)
        inferAccounts(nodes, tolerance);
    // Normalize the sign to the lower account ID, including zero amounts.
    std::map<std::tuple<int64_t, int64_t, int64_t>, std::pair<Lines, Lines>> groups;
    for (auto& t : nodes) {
        if (!t.other || t.cents == std::numeric_limits<int64_t>::min())
            continue;
        if (t.account < *t.other)
            groups[{t.account, *t.other, t.cents}].first.push_back(&t);
        else
            groups[{*t.other, t.account, -t.cents}].second.push_back(&t);
    }
    const auto byDay = [](const Transfer* a, const Transfer* b) { return a->day < b->day; };
    for (auto& [key, sides] : groups) {
        auto& [left, right] = sides;
        if (left.empty() || right.empty())
            continue;
        std::stable_sort(left.begin(), left.end(), byDay);
        std::stable_sort(right.begin(), right.end(), byDay);
        orderedPairs(left, right, tolerance);
        while (rejectAmbiguous(left, right) || rejectAmbiguous(right, left)) {
            // Each change removes at least one choice.
        }
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& t = nodes[i];
        if (t.choice) {
            lines[i].other = t.other;
            lines[i].partner = lines[static_cast<std::size_t>(t.choice - nodes.data())].key;
            lines[i].status = PairStatus::Paired;
        } else if (t.tie)
            lines[i].status = PairStatus::Ambiguous;
        else if (t.hadCandidate)
            lines[i].status = PairStatus::Superseded;
    }
    return lines;
}
} // namespace core

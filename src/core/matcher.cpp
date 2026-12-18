// SPDX-License-Identifier: GPL-3.0-or-later
// The matcher (docs/DATABASE.md "Matching downloads to your entries"; candidate
// rules in decision 10 of docs/DATABASE.md). All dates are day numbers; a
// "gap" is the item's posted day minus the transaction's day, so a mailed
// payment that clears later has a positive gap.
//
// Cost of pairing an item with a candidate, lower is better:
//   1 * |gap - E| / s     E: the payee's typical gap (median); s: half the
//                         spread of its gaps, at least 2. A payee with no
//                         history has E = 0 and s = 7.
//   + 4                   the gap runs the other way from a payee's typical one
//   + 6                   the item's payee is known and the transaction's differs
//   + 3                   the transaction has no amount yet
// A pair costs kUnmatched (30) if left out of the assignment.
//
// Confidence = exp(-cost/8)                        how well the pair fits
//            * 0.6 / 0.9 / 1 for 0 / 1 / 2+ earlier matched items of the payee
//            * (1 - exp(-delta/3))                 delta: how much worse the best
//              whole assignment gets if this pair is forbidden. A tie gives 0.
#include "core/matcher.h"
#include "core/transfer_pairing.h"
#include "core/balances.h"

#include "core/database.h"
#include "core/description.h"
#include "core/rename.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace core {
namespace {

constexpr int kDefaultAfter = 7; // Default window: transaction up to 7 days after posted...
constexpr int kDefaultBefore = 30; // ...and 30 days before it
constexpr int kWindowMargin = 3;
constexpr int kMaxHistoryGap = 90; // Matched pairs further apart are not evidence of a delay
constexpr double kDelayWeight = 1;
constexpr double kDefaultSpread = 7;
constexpr double kMinSpread = 2;
constexpr double kDirectionPenalty = 4;
constexpr double kPayeeMismatch = 6;
constexpr double kNoAmountPenalty = 3;
constexpr double kUnmatched = 30;
constexpr double kForbidden = 1e6;
constexpr std::size_t kMaxComponentItems = 150;
constexpr std::size_t kMaxComponentCandidates = 150;
constexpr std::size_t kMaxSensitivityItems = 50;
constexpr double kTieTolerance = 1e-8;

int dayNumber(const std::string& date)
{
    // The ledger stores dates as YYYY-MM-DD (checked by the schema).
    int y = 0, m = 0, d = 0;
    const auto part = [&](std::size_t at, std::size_t size, int& value) {
        const auto* first = date.data() + at;
        const auto result = std::from_chars(first, first + size, value);
        return result.ec == std::errc{} && result.ptr == first + size;
    };
    if (date.size() != 10 || date[4] != '-' || date[7] != '-' || !part(0, 4, y) || !part(5, 2, m) || !part(8, 2, d))
        return 0;
    const std::chrono::year_month_day ymd{std::chrono::year{y}, std::chrono::month{static_cast<unsigned>(m)},
                                          std::chrono::day{static_cast<unsigned>(d)}};
    return static_cast<int>(std::chrono::sys_days{ymd}.time_since_epoch().count());
}

std::string dateString(int day)
{
    const std::chrono::year_month_day ymd{std::chrono::sys_days{std::chrono::days{day}}};
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%04d-%02u-%02u", static_cast<int>(ymd.year()),
                  static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()));
    return buffer;
}

std::string lowerKey(const std::string& text)
{
    std::string out = text;
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return out;
}

struct Item {
    std::int64_t id;
    int day;
    std::int64_t cents;
    std::string name, nameKey;
};

struct Txn {
    std::int64_t id;
    int day;
    std::int64_t cents;
    std::string date, payee, key;
    bool blankAmount;
};

struct Delays {
    std::vector<int> gaps;
    double median = 0, halfRange = 0;
    void finish()
    {
        std::sort(gaps.begin(), gaps.end());
        const std::size_t n = gaps.size();
        median = n % 2 ? gaps[n / 2] : (gaps[n / 2 - 1] + gaps[n / 2]) / 2.0;
        halfRange = (gaps.back() - gaps.front()) / 2.0;
    }
    int low() const { return gaps.front() - kWindowMargin; }
    int high() const { return gaps.back() + kWindowMargin; }
};

// Min-cost assignment of every row to a distinct column (rows <= columns).
std::vector<int> hungarian(const std::vector<std::vector<double>>& a, double& total)
{
    const int n = static_cast<int>(a.size()), m = static_cast<int>(a[0].size());
    const double inf = 1e18;
    std::vector<double> u(n + 1), v(m + 1);
    std::vector<int> p(m + 1), way(m + 1);
    for (int i = 1; i <= n; ++i) {
        p[0] = i;
        int j0 = 0;
        std::vector<double> minv(m + 1, inf);
        std::vector<char> used(m + 1, 0);
        do {
            used[j0] = 1;
            const int i0 = p[j0];
            double delta = inf;
            int j1 = 0;
            for (int j = 1; j <= m; ++j) {
                if (used[j])
                    continue;
                const double cur = a[i0 - 1][j - 1] - u[i0] - v[j];
                if (cur < minv[j]) {
                    minv[j] = cur;
                    way[j] = j0;
                }
                if (minv[j] < delta) {
                    delta = minv[j];
                    j1 = j;
                }
            }
            for (int j = 0; j <= m; ++j) {
                if (used[j]) {
                    u[p[j]] += delta;
                    v[j] -= delta;
                } else {
                    minv[j] -= delta;
                }
            }
            j0 = j1;
        } while (p[j0] != 0);
        do {
            const int j1 = way[j0];
            p[j0] = p[j1];
            j0 = j1;
        } while (j0);
    }
    std::vector<int> column(n, -1);
    for (int j = 1; j <= m; ++j)
        if (p[j])
            column[p[j] - 1] = j - 1;
    total = 0;
    for (int i = 0; i < n; ++i)
        total += a[i][column[i]];
    return column;
}

struct Edge {
    int txn; // index into txns
    double cost;
    int gap;
};


std::vector<ItemSuggestion> accountMatches(Database& db, std::int64_t accountId)
{
    const std::vector<RenameRule> rules = loadRenameRules(db);

    // The items to suggest for.
    std::vector<Item> items;
    {
        Statement q = db.prepare("SELECT f.id, f.posted, f.amount, f.description FROM feed_item f "
                                 "WHERE f.account_id = ?1 AND NOT EXISTS (SELECT 1 FROM feed_match m WHERE m.feed_item_id = f.id) "
                                 "AND NOT EXISTS (SELECT 1 FROM feed_conflict c WHERE c.feed_item_id=f.id) "
                                 "AND NOT EXISTS (SELECT 1 FROM feed_ignore g WHERE g.feed_item_id = f.id) ORDER BY f.posted, f.id");
        q.bind(1, accountId);
        while (q.step()) {
            std::string name = downloadedName(q.text(3));
            items.push_back({q.integer(0), dayNumber(q.text(1)), q.integer(2), name, lowerKey(name)});
        }
    }
    if (items.empty())
        return {};

    // What earlier matches teach: which payee a description goes with, and
    // each payee's gaps.
    std::map<std::string, std::map<std::string, int>> links; // name key -> payee key -> count
    std::map<std::string, std::string> payeeNames; // payee key -> a spelling
    std::map<std::string, Delays> delays;
    std::map<std::string, int> matchedCount;
    std::vector<int> accountGaps;
    std::unordered_set<std::int64_t> taken;
    {
        Statement q = db.prepare("SELECT f.description, f.posted, t.payee, t.date, m.txn_id FROM feed_match m "
                                 "JOIN feed_item f ON f.id = m.feed_item_id JOIN txn t ON t.id = m.txn_id "
                                 "WHERE f.account_id = ?1 OR t.account_id = ?1");
        q.bind(1, accountId);
        while (q.step()) {
            taken.insert(q.integer(4));
            const std::string payee = q.text(2), key = lowerKey(payee);
            const int gap = dayNumber(q.text(1)) - dayNumber(q.text(3));
            if (std::abs(gap) > kMaxHistoryGap)
                continue;
            accountGaps.push_back(gap);
            if (key.empty())
                continue;
            payeeNames.emplace(key, payee);
            ++links[lowerKey(downloadedName(q.text(0)))][key];
            delays[key].gaps.push_back(gap);
            ++matchedCount[key];
        }
    }
    int accountLow = -kDefaultAfter, accountHigh = kDefaultBefore;
    if (accountGaps.size() >= 5) {
        accountLow = *std::min_element(accountGaps.begin(), accountGaps.end()) - kWindowMargin;
        accountHigh = *std::max_element(accountGaps.begin(), accountGaps.end()) + kWindowMargin;
    }

    // Transactions that could be anyone's candidate, one indexed range read.
    int firstDay = items.front().day, lastDay = items.back().day;
    std::vector<Txn> txns;
    {
        Statement q = db.prepare("SELECT t.id, t.date, t.payee, ifnull((SELECT sum(s.amount) FROM split s WHERE s.txn_id = t.id), 0) "
                                 "FROM txn t WHERE t.account_id = ?1 AND t.date BETWEEN ?2 AND ?3 AND " + kContributes + " AND t.cleared <> 2 "
                                 "ORDER BY t.date, t.id");
        q.bind(1, accountId).bind(2, dateString(firstDay - accountHigh)).bind(3, dateString(lastDay - accountLow));
        // A zero total on an allocation or investment is not an omitted amount.
        auto blank = db.prepare("SELECT count(*)=1 AND count(transfer_account_id)=0 "
                                "AND NOT EXISTS (SELECT 1 FROM invest WHERE txn_id=?1) FROM split WHERE txn_id=?1");
        while (q.step()) {
            if (taken.count(q.integer(0)))
                continue;
            std::string date = q.text(1), payee = q.text(2);
            bool fill = false;
            if (!q.integer(3)) {
                blank.bind(1, q.integer(0));
                fill = blank.step() && blank.integer(0);
                blank.reset();
            }
            txns.push_back({q.integer(0), dayNumber(date), q.integer(3), date, payee, lowerKey(payee), fill});
        }
    }
    std::map<std::int64_t, std::vector<int>> byAmount; // cents -> txn indices, date order
    for (int i = 0; i < static_cast<int>(txns.size()); ++i)
        byAmount[txns[i].cents].push_back(i);
    const auto inWindow = [&](const Item& item, std::int64_t cents, int low, int high) {
        std::vector<int> found;
        const auto it = byAmount.find(cents);
        if (it == byAmount.end())
            return found;
        const std::vector<int>& list = it->second;
        // gap in [low, high]  <=>  day in [posted - high, posted - low]
        auto first = std::lower_bound(list.begin(), list.end(), item.day - high,
                                      [&](int idx, int day) { return txns[idx].day < day; });
        for (; first != list.end() && txns[*first].day <= item.day - low; ++first)
            found.push_back(*first);
        return found;
    };
    const auto candidatesOf = [&](const Item& item, int low, int high) {
        std::vector<int> found = inWindow(item, item.cents, low, high);
        if (item.cents != 0) {
            const std::vector<int> zero = inWindow(item, 0, low, high);
            for (int t : zero)
                if (txns[t].blankAmount)
                    found.push_back(t);
        }
        return found;
    };

    // Freeze independent evidence before this run adds guesses for ranking.
    std::map<std::string, std::string> confirmed;
    for (const auto& [name, pairs] : links)
        if (!name.empty() && pairs.size() == 1)
            confirmed.emplace(name, pairs.begin()->first);

    // Pass 1: in the account-wide window, a pair that is the only one for both
    // sides teaches a link and a gap.
    std::vector<std::vector<int>> wide(items.size());
    std::unordered_map<int, int> uses; // txn index -> items that could take it
    for (std::size_t i = 0; i < items.size(); ++i) {
        wide[i] = candidatesOf(items[i], accountLow, accountHigh);
        for (int t : wide[i])
            ++uses[t];
    }
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (wide[i].size() != 1 || uses[wide[i][0]] != 1)
            continue;
        const Txn& t = txns[wide[i][0]];
        if (t.key.empty() || t.cents == 0)
            continue;
        payeeNames.emplace(t.key, t.payee);
        ++links[items[i].nameKey][t.key];
        delays[t.key].gaps.push_back(items[i].day - t.day);
    }
    for (auto& entry : delays)
        entry.second.finish();

    // Pass 2: each item's payee, window, candidates and costs.
    struct Prepared {
        bool evidence = false;
        std::string payeeKey; // empty: unknown
        std::string payee;
        std::optional<std::int64_t> categoryId;
        std::vector<Edge> edges;
    };
    std::vector<Prepared> prepared(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        const Item& item = items[i];
        Prepared& prep = prepared[i];
        const Renamed renamed = renameDownload(rules, item.name);
        prep.categoryId = renamed.categoryId;
        if (renamed.byRule) {
            prep.payee = renamed.payee;
            prep.payeeKey = lowerKey(renamed.payee);
        } else if (const auto link = links.find(item.nameKey); link != links.end()) {
            int best = 0;
            bool tie = false;
            for (const auto& [key, count] : link->second) {
                if (count > best) {
                    best = count;
                    prep.payeeKey = key;
                    tie = false;
                } else if (count == best) {
                    tie = true;
                }
            }
            if (tie)
                prep.payeeKey.clear();
            else
                prep.payee = payeeNames[prep.payeeKey];
        }
        if (prep.payeeKey.empty())
            prep.payee = item.name;
        const auto stats = prep.payeeKey.empty() ? delays.end() : delays.find(prep.payeeKey);
        const bool hasStats = stats != delays.end();
        const int low = hasStats ? stats->second.low() : accountLow;
        const int high = hasStats ? stats->second.high() : accountHigh;
        const bool known = !prep.payeeKey.empty();
        const auto prior = confirmed.find(item.nameKey);
        prep.evidence = known && !item.nameKey.empty() &&
                        (renamed.byRule || (prior != confirmed.end() && prior->second == prep.payeeKey));
        for (int t : candidatesOf(item, low, high)) {
            const int gap = item.day - txns[t].day;
            double cost = kDelayWeight * std::abs(gap - (hasStats ? stats->second.median : 0.0)) /
                          (hasStats ? std::max(kMinSpread, stats->second.halfRange) : kDefaultSpread);
            if (hasStats && ((stats->second.median >= 1 && gap < 0) || (stats->second.median <= -1 && gap > 0)))
                cost += kDirectionPenalty;
            if (known && !txns[t].key.empty() && txns[t].key != prep.payeeKey)
                cost += kPayeeMismatch;
            if (txns[t].cents == 0 && item.cents != 0)
                cost += kNoAmountPenalty;
            prep.edges.push_back({t, cost, gap});
        }
    }

    // Components of items that compete for the same transactions.
    std::vector<int> parent(items.size());
    std::iota(parent.begin(), parent.end(), 0);
    const auto find = [&](int x) {
        while (parent[x] != x)
            x = parent[x] = parent[parent[x]];
        return x;
    };
    std::unordered_map<int, int> owner; // txn index -> an item that can take it
    for (std::size_t i = 0; i < items.size(); ++i)
        for (const Edge& e : prepared[i].edges) {
            const auto [it, fresh] = owner.emplace(e.txn, static_cast<int>(i));
            if (!fresh)
                parent[find(static_cast<int>(i))] = find(it->second);
        }
    std::map<int, std::vector<int>> components;
    for (std::size_t i = 0; i < items.size(); ++i)
        components[find(static_cast<int>(i))].push_back(static_cast<int>(i));

    std::vector<int> chosen(items.size(), -1); // txn index
    std::vector<double> delta(items.size(), 0);
    for (const auto& [root, members] : components) {
        std::vector<int> cols; // txn indices of the component
        std::unordered_map<int, std::size_t> position;
        for (int i : members)
            for (const Edge& e : prepared[i].edges)
                if (position.emplace(e.txn, cols.size()).second)
                    cols.push_back(e.txn);
        if (cols.empty())
            continue;
        const int n = static_cast<int>(members.size());
        if (members.size() > kMaxComponentItems || cols.size() > kMaxComponentCandidates) {
            // Too many to solve exactly: take the cheapest edges greedily, and
            // leave every one of them for review (delta stays 0).
            std::unordered_set<int> used;
            for (int i : members) {
                const Edge* best = nullptr;
                for (const Edge& e : prepared[i].edges)
                    if (!used.count(e.txn) && (!best || e.cost < best->cost))
                        best = &e;
                if (best) {
                    used.insert(best->txn);
                    chosen[i] = best->txn;
                }
            }
            continue;
        }
        const int k = static_cast<int>(cols.size());
        std::vector<std::vector<double>> matrix(n, std::vector<double>(k + n, kForbidden));
        for (int r = 0; r < n; ++r) {
            for (int d = 0; d < n; ++d)
                matrix[r][k + d] = kUnmatched;
            for (const Edge& e : prepared[members[r]].edges)
                matrix[r][position.at(e.txn)] = e.cost;
        }
        double total = 0;
        const std::vector<int> column = hungarian(matrix, total);
        for (int r = 0; r < n; ++r) {
            if (column[r] >= k)
                continue;
            chosen[members[r]] = cols[column[r]];
            const double saved = matrix[r][column[r]];
            // Interchangeable entries require human review. A forbidden-edge
            // solve for each member of a tie adds no usable confidence.
            const int selected = cols[column[r]];
            const auto& edges = prepared[members[r]].edges;
            const bool tied = std::any_of(edges.begin(), edges.end(), [&](const Edge& edge) {
                return edge.txn != selected && txns[edge.txn].cents == txns[selected].cents &&
                       txns[edge.txn].key == txns[selected].key && std::abs(edge.cost - saved) <= kTieTolerance;
            });
            // Bound repeated sensitivity solves even for large, untied sets.
            if (tied || members.size() > kMaxSensitivityItems)
                continue;
            matrix[r][column[r]] = kForbidden;
            double other = 0;
            hungarian(matrix, other);
            matrix[r][column[r]] = saved;
            delta[members[r]] = other - total;
        }
    }

    // Another item in this account necessarily has a different connection
    // or transaction ID (the inbox unique key). Compare bank dates.
    std::map<std::pair<std::int64_t, int>, Candidate> previous;
    if (std::any_of(prepared.begin(), prepared.end(), [](const auto& p) { return p.edges.empty(); })) {
        auto q = db.prepare("SELECT t.id,t.date,t.payee,f.posted,(SELECT sum(amount) FROM split WHERE txn_id=t.id) "
                            "FROM feed_item f JOIN feed_match m ON m.feed_item_id=f.id JOIN txn t ON t.id=m.txn_id "
                            "WHERE t.account_id=?1 AND f.account_id=?1 AND " + kContributes +
                            " AND f.posted BETWEEN ?2 AND ?3 ORDER BY t.id");
        q.bind(1, accountId).bind(2, dateString(firstDay - 3)).bind(3, dateString(lastDay + 3));
        while (q.step())
            previous.try_emplace(std::make_pair(q.integer(4), dayNumber(q.text(3))),
                                 Candidate{q.integer(0), q.text(1), q.text(2)});
    }

    std::vector<ItemSuggestion> result;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const Prepared& prep = prepared[i];
        ItemSuggestion out;
        out.feedItemId = items[i].id;
        out.name = items[i].name;
        out.payee = prep.payee;
        out.categoryId = prep.categoryId;
        std::vector<const Edge*> order;
        for (const Edge& e : prep.edges)
            order.push_back(&e);
        std::sort(order.begin(), order.end(), [&](const Edge* a, const Edge* b) {
            const bool ac = a->txn == chosen[i], bc = b->txn == chosen[i];
            if (ac != bc)
                return ac;
            if (a->cost != b->cost)
                return a->cost < b->cost;
            return txns[a->txn].id < txns[b->txn].id;
        });
        for (const Edge* e : order) {
            const Txn& t = txns[e->txn];
            out.candidates.push_back({t.id, t.date, t.payee, e->gap, t.cents == 0 && items[i].cents != 0, e->cost});
        }
        if (out.candidates.empty()) {
            for (int offset : {0, -1, 1, -2, 2, -3, 3}) {
                auto found = previous.find({items[i].cents, items[i].day + offset});
                if (found != previous.end()) {
                    out.duplicate = found->second;
                    out.outcome = MatchOutcome::PossibleDuplicate;
                    break;
                }
            }
        } else {
            const Edge* pick = order.front(); // The chosen one; or, if none, the cheapest
            out.suggestedTxnId = txns[pick->txn].id;
            const int matched = !prep.payeeKey.empty() && matchedCount.count(prep.payeeKey) ? matchedCount.at(prep.payeeKey) : 0;
            const double history = !prep.evidence ? 0.6 : matched >= 2 ? 1.0 : matched == 1 ? 0.9 : 0.6;
            out.confidence = chosen[i] < 0 ? 0.0
                                           : std::exp(-pick->cost / 8) * history * (1 - std::exp(-delta[i] / 3));
            out.outcome = out.confidence >= kAutoAcceptConfidence ? MatchOutcome::Suggested : MatchOutcome::Review;
        }
        result.push_back(std::move(out));
    }
    return result;
}

} // namespace

std::vector<ItemSuggestion> suggestMatches(Database& db, std::int64_t accountId)
{
    auto result = accountMatches(db, accountId);
    if (std::none_of(result.begin(), result.end(), [](const auto& s) {
            return s.outcome == MatchOutcome::NoCandidate;
        }))
        return result;

    // Only current links count. Older inbox rows may lack a source ID.
    // A reconciled transfer cannot be matched again or recreated.
    auto q = db.prepare(R"(
        SELECT f.id,f.account_id,a.name,f.posted,f.description,f.amount
        FROM feed_item f JOIN account a ON a.id=f.account_id
        JOIN feed_link l ON l.provider=f.provider AND l.account_id=f.account_id
            AND (f.external_account_id IS NULL OR f.external_account_id=l.external_account_id)
        WHERE f.amount<>0 AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=f.id)
          AND NOT EXISTS (SELECT 1 FROM feed_ignore WHERE feed_item_id=f.id)
          AND NOT EXISTS (SELECT 1 FROM feed_conflict WHERE feed_item_id=f.id)
          AND NOT EXISTS (SELECT 1 FROM review WHERE kind='not_transfer' AND state=CAST(f.id AS TEXT))
          AND NOT EXISTS (SELECT 1 FROM txn t JOIN split s ON s.txn_id=t.id
              WHERE t.account_id=f.account_id AND t.cleared=2 AND t.void=0
                AND t.date BETWEEN date(f.posted,'-'||?1||' days') AND date(f.posted,'+'||?1||' days')
                AND s.partner_id IS NOT NULL AND s.amount=f.amount)
        ORDER BY f.id
    )");
    q.bind(1, kFeedTransferTolerance);
    using Id = std::int64_t;
    std::map<Id, DownloadTransfer> details;
    std::map<Id, std::vector<TransferLine>> accounts;
    while (q.step()) {
        const auto id = q.integer(0), account = q.integer(1), amount = q.integer(5);
        accounts[account].push_back({id, account, std::nullopt, amount, dayNumber(q.text(3))});
        details.emplace(id, DownloadTransfer{id, q.text(2), q.text(3), q.text(4), amount > 0});
    }
    if (!accounts.count(accountId) || accounts.size() < 2)
        return result;

    std::vector<TransferLine> lines;
    for (const auto& [account, rows] : accounts) {
        std::unordered_set<Id> eligible;
        auto collect = [&](const auto& suggestions) {
            for (const auto& s : suggestions)
                if (s.outcome == MatchOutcome::NoCandidate)
                    eligible.insert(s.feedItemId);
        };
        if (account == accountId)
            collect(result);
        else
            collect(accountMatches(db, account));
        for (const auto& row : rows)
            if (eligible.count(row.key))
                lines.push_back(row);
    }
    std::map<Id, ItemSuggestion*> current;
    for (auto& s : result)
        current.emplace(s.feedItemId, &s);
    for (const auto& line : pairTransfers(std::move(lines), kFeedTransferTolerance)) {
        if (line.account != accountId)
            continue;
        auto& s = *current.at(line.key);
        if (line.partner)
            s.transfer = details.at(*line.partner);
        else if (line.status == PairStatus::Ambiguous)
            s.outcome = MatchOutcome::Review;
    }
    return result;
}
} // namespace core

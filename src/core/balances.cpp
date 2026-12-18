// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/balances.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace core {

std::string isoDate(Date date)
{
    char text[16];
    std::snprintf(text, sizeof text, "%04d-%02u-%02u", static_cast<int>(date.year()),
                  static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()));
    return text;
}

std::int64_t cashBalance(Database& db, std::int64_t accountId, Date asOf)
{
    Statement query = db.prepare("SELECT ifnull(sum(s.amount), 0) FROM split s JOIN txn t ON t.id = s.txn_id "
                                 "WHERE " + kContributes + " AND t.account_id = ?1 AND t.date <= ?2");
    query.bind(1, accountId).bind(2, isoDate(asOf));
    query.step();
    return query.integer(0);
}

namespace {

// Share arithmetic that throws std::overflow_error rather than wrapping,
// in plain C++ so it behaves the same with every compiler.
std::int64_t checkedAdd(std::int64_t a, std::int64_t b)
{
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max(), kMin = std::numeric_limits<std::int64_t>::min();
    if ((b > 0 && a > kMax - b) || (b < 0 && a < kMin - b))
        throw std::overflow_error("Amount out of range");
    return a + b;
}

std::int64_t checkedMultiply(std::int64_t a, std::int64_t b)
{
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max(), kMin = std::numeric_limits<std::int64_t>::min();
    if (a != 0 && b != 0) {
        const bool overflow = a > 0 ? (b > 0 ? a > kMax / b : b < kMin / a) : (b > 0 ? a < kMin / b : a < kMax / b);
        if (overflow)
            throw std::overflow_error("Share count out of range");
    }
    return a * b;
}

// held * ratioNew / ratioOld, rounded to the nearest millionth with halves
// away from zero, so a negative holding rounds as its positive would.
std::int64_t scaleShares(std::int64_t held, std::int64_t ratioNew, std::int64_t ratioOld)
{
    const std::int64_t whole = held / ratioOld, rest = held % ratioOld; // rest has held's sign
    const std::int64_t part = checkedMultiply(rest, ratioNew);
    std::int64_t scaled = part / ratioOld;
    const std::int64_t left = part % ratioOld;
    const std::int64_t size = left < 0 ? -left : left; // |left| < ratioOld, so this can't overflow
    if (size >= ratioOld - size)
        scaled += part < 0 ? -1 : 1;
    return checkedAdd(checkedMultiply(whole, ratioNew), scaled);
}

// Columns 1 to 5 of a holdings query, in date order, applied to `held`.
void applyShares(std::int64_t& held, const Statement& row)
{
    if (row.integer(5) != 0) {
        if (row.isNull(3) || row.isNull(4))
            return; // An incomplete split is on the review list; it changes nothing.
        held = scaleShares(held, row.integer(3), row.integer(4));
    } else {
        held = checkedAdd(held, checkedMultiply(row.integer(1), row.optionalInteger(2).value_or(0)));
    }
}

constexpr const char* kHoldingRows =
    "SELECT i.security_id, a.shares_sign, i.quantity, i.ratio_new, i.ratio_old, i.action = 'StkSplit', t.account_id "
    "FROM txn t JOIN invest i ON i.txn_id = t.id JOIN invest_action a ON a.name = i.action ";

} // namespace

std::map<std::int64_t, std::int64_t> holdings(Database& db, std::int64_t accountId, Date asOf)
{
    Statement query = db.prepare(std::string(kHoldingRows)
                                 + "WHERE " + kContributes + " AND t.account_id = ?1 AND t.date <= ?2 AND i.security_id IS NOT NULL "
                                   "ORDER BY t.date, t.id");
    query.bind(1, accountId).bind(2, isoDate(asOf));
    std::map<std::int64_t, std::int64_t> shares;
    while (query.step())
        applyShares(shares[query.integer(0)], query);
    std::erase_if(shares, [](const auto& entry) { return entry.second == 0; });
    return shares;
}

namespace {

Statement latestPrice(Database& db, std::int64_t securityId, Date asOf)
{
    Statement query = db.prepare(
        "SELECT price, date FROM ("
        "  SELECT * FROM (SELECT price, date, 1 AS rank FROM price WHERE security_id = ?1 AND date <= ?2 "
        "                 ORDER BY date DESC LIMIT 1) "
        "  UNION ALL "
        "  SELECT * FROM (SELECT i.price, t.date, 2 FROM invest i JOIN txn t ON t.id = i.txn_id "
        "                 WHERE " + kContributes + " AND i.security_id = ?1 AND t.date <= ?2 AND i.price > 0 ORDER BY t.date DESC LIMIT 1)) "
        "ORDER BY rank LIMIT 1"); // Each side takes only its newest row, so only two rows are sorted.
    query.bind(1, securityId).bind(2, isoDate(asOf));
    return query;
}

} // namespace

std::optional<std::int64_t> priceOn(Database& db, std::int64_t securityId, Date asOf)
{
    Statement query = latestPrice(db, securityId, asOf);
    return query.step() ? std::optional(query.integer(0)) : std::nullopt;
}

std::optional<std::string> priceDate(Database& db, std::int64_t securityId, Date asOf)
{
    Statement query = latestPrice(db, securityId, asOf);
    return query.step() ? std::optional(query.text(1)) : std::nullopt;
}

namespace {

// The market value of some holdings, in cents. Each security's price is
// looked up once, with one prepared statement, however many accounts hold it.
std::int64_t holdingsValue(const std::map<std::int64_t, std::int64_t>& shares,
                           const std::function<std::int64_t(std::int64_t)>& price)
{
    // Shares and price are both millionths, so their product is in 1e-12
    // dollars; a cent is 1e10 of those.
    long double value = 0;
    for (const auto& [security, held] : shares) {
        if (held > 0)
            value += static_cast<long double>(held) * static_cast<long double>(price(security));
    }
    const long double cents = std::round(value / 1e10L);
    // Cents must fit in 64 bits. 2^63 is exact in every floating-point type,
    // so this is the precise limit: about $92 quadrillion.
    constexpr long double kLimit = 9223372036854775808.0L;
    if (!(cents < kLimit && cents >= -kLimit))
        throw std::overflow_error("Market value out of range");
    return static_cast<std::int64_t>(cents);
}

// Each security's latest price on a date, looked up once. The query is
// prepared once; reset() clears every parameter, so each lookup binds both.
class Prices {
public:
    Prices(Database& db, Date asOf)
        : query_(latestPrice(db, 0, asOf)), date_(isoDate(asOf))
    {
    }
    std::int64_t operator()(std::int64_t security)
    {
        const auto [found, added] = cache_.try_emplace(security, 0);
        if (added) {
            query_.bind(1, security).bind(2, date_);
            if (query_.step())
                found->second = query_.integer(0);
            query_.reset();
        }
        return found->second;
    }

private:
    Statement query_;
    std::string date_;
    std::map<std::int64_t, std::int64_t> cache_;
};

} // namespace

std::int64_t accountBalance(Database& db, std::int64_t accountId, Date asOf)
{
    Prices prices(db, asOf);
    return checkedAdd(cashBalance(db, accountId, asOf), holdingsValue(holdings(db, accountId, asOf), std::ref(prices)));
}

std::map<std::int64_t, std::int64_t> accountBalances(Database& db, Date asOf)
{
    std::map<std::int64_t, std::int64_t> result;
    std::vector<std::int64_t> investment;
    for (Statement accounts = db.prepare("SELECT id, kind = 'investment' FROM account"); accounts.step();) {
        result[accounts.integer(0)] = 0;
        if (accounts.integer(1) != 0)
            investment.push_back(accounts.integer(0));
    }
    // Cash: each table read straight through once. Joining every line to its
    // transaction meant a random lookup per line. The unary plus keeps SQLite
    // from reading transactions through the date index, out of order.
    std::vector<std::int64_t> accountOf; // By transaction ID; 0 if after asOf.
    Statement txns = db.prepare("SELECT id, account_id FROM txn t WHERE " + kContributes + " AND +date <= ?1");
    txns.bind(1, isoDate(asOf));
    while (txns.step()) {
        const auto id = static_cast<std::size_t>(txns.integer(0));
        if (id >= accountOf.size())
            accountOf.resize(std::max(id + 1, accountOf.size() * 2));
        accountOf[id] = txns.integer(1);
    }
    std::vector<std::int64_t> cash(result.empty() ? 0 : static_cast<std::size_t>(result.rbegin()->first) + 1);
    for (Statement lines = db.prepare("SELECT txn_id, amount FROM split"); lines.step();) {
        const auto txn = static_cast<std::size_t>(lines.integer(0));
        if (txn < accountOf.size() && accountOf[txn] != 0) {
            auto& total = cash[static_cast<std::size_t>(accountOf[txn])];
            total = checkedAdd(total, lines.integer(1));
        }
    }
    for (auto& [account, cents] : result)
        cents = cash[static_cast<std::size_t>(account)];
    // Every investment account's holdings in one pass, in each account's date order.
    std::map<std::int64_t, std::map<std::int64_t, std::int64_t>> shares; // Account, security, shares.
    Statement rows = db.prepare(std::string(kHoldingRows)
                                + "WHERE " + kContributes + " AND t.account_id IN (SELECT id FROM account WHERE kind = 'investment') "
                                  "AND t.date <= ?1 AND i.security_id IS NOT NULL ORDER BY t.account_id, t.date, t.id");
    rows.bind(1, isoDate(asOf));
    while (rows.step())
        applyShares(shares[rows.integer(6)][rows.integer(0)], rows);
    Prices prices(db, asOf);
    for (const std::int64_t id : investment)
        result[id] = checkedAdd(result[id], holdingsValue(shares[id], std::ref(prices)));
    return result;
}

} // namespace core

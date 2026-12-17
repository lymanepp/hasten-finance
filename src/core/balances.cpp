// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/balances.h"

#include <functional>
#include <string>
#include <vector>

#include <cmath>
#include <cstdio>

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
                                 "WHERE t.account_id = ?1 AND t.date <= ?2");
    query.bind(1, accountId).bind(2, isoDate(asOf));
    query.step();
    return query.integer(0);
}

namespace {

// Columns 1 to 5 of a holdings query, in date order, applied to `held`.
void applyShares(std::int64_t& held, const Statement& row)
{
    if (row.integer(5) != 0) {
        if (row.isNull(3) || row.isNull(4))
            return; // An incomplete split is on the review list; it changes nothing.
        // held * new / old, without overflowing.
        const std::int64_t ratioNew = row.integer(3), ratioOld = row.integer(4);
        const std::int64_t whole = held / ratioOld, rest = held % ratioOld;
        held = whole * ratioNew + (rest * ratioNew + ratioOld / 2) / ratioOld;
    } else {
        held += row.integer(1) * row.optionalInteger(2).value_or(0);
    }
}

constexpr const char* kHoldingRows =
    "SELECT i.security_id, a.shares_sign, i.quantity, i.ratio_new, i.ratio_old, i.action = 'StkSplit', t.account_id "
    "FROM txn t JOIN invest i ON i.txn_id = t.id JOIN invest_action a ON a.name = i.action ";

} // namespace

std::map<std::int64_t, std::int64_t> holdings(Database& db, std::int64_t accountId, Date asOf)
{
    Statement query = db.prepare(std::string(kHoldingRows)
                                 + "WHERE t.account_id = ?1 AND t.date <= ?2 AND i.security_id IS NOT NULL "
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
        "                 WHERE i.security_id = ?1 AND t.date <= ?2 AND i.price > 0 ORDER BY t.date DESC LIMIT 1)) "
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
    return static_cast<std::int64_t>(std::llround(value / 1e10L));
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
    return cashBalance(db, accountId, asOf) + holdingsValue(holdings(db, accountId, asOf), std::ref(prices));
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
    Statement cash = db.prepare("SELECT t.account_id, sum(s.amount) FROM txn t JOIN split s ON s.txn_id = t.id "
                                "WHERE t.date <= ?1 GROUP BY t.account_id");
    cash.bind(1, isoDate(asOf));
    while (cash.step())
        result[cash.integer(0)] = cash.integer(1);
    // Every investment account's holdings in one pass, in each account's date order.
    std::map<std::int64_t, std::map<std::int64_t, std::int64_t>> shares; // Account, security, shares.
    Statement rows = db.prepare(std::string(kHoldingRows)
                                + "WHERE t.account_id IN (SELECT id FROM account WHERE kind = 'investment') "
                                  "AND t.date <= ?1 AND i.security_id IS NOT NULL ORDER BY t.account_id, t.date, t.id");
    rows.bind(1, isoDate(asOf));
    while (rows.step())
        applyShares(shares[rows.integer(6)][rows.integer(0)], rows);
    Prices prices(db, asOf);
    for (const std::int64_t id : investment)
        result[id] += holdingsValue(shares[id], std::ref(prices));
    return result;
}

} // namespace core

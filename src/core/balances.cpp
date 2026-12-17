// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/balances.h"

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

std::map<std::int64_t, std::int64_t> holdings(Database& db, std::int64_t accountId, Date asOf)
{
    Statement query = db.prepare(
        "SELECT i.security_id, a.shares_sign, i.quantity, i.ratio_new, i.ratio_old, i.action = 'StkSplit' "
        "FROM invest i JOIN txn t ON t.id = i.txn_id JOIN invest_action a ON a.name = i.action "
        "WHERE t.account_id = ?1 AND t.date <= ?2 AND i.security_id IS NOT NULL ORDER BY t.date, t.id");
    query.bind(1, accountId).bind(2, isoDate(asOf));
    std::map<std::int64_t, std::int64_t> shares;
    while (query.step()) {
        std::int64_t& held = shares[query.integer(0)];
        if (query.integer(5) != 0) {
            if (query.isNull(3) || query.isNull(4))
                continue; // An incomplete split is on the review list; it changes nothing.
            // held * new / old, without overflowing.
            const std::int64_t ratioNew = query.integer(3), ratioOld = query.integer(4);
            const std::int64_t whole = held / ratioOld, rest = held % ratioOld;
            held = whole * ratioNew + (rest * ratioNew + ratioOld / 2) / ratioOld;
        } else {
            held += query.integer(1) * query.optionalInteger(2).value_or(0);
        }
    }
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

// The market value of an account's holdings, in cents.
std::int64_t holdingsValue(Database& db, std::int64_t accountId, Date asOf)
{
    // Shares and price are both millionths, so their product is in 1e-12
    // dollars; a cent is 1e10 of those.
    long double value = 0;
    for (const auto& [security, shares] : holdings(db, accountId, asOf)) {
        if (shares > 0)
            value += static_cast<long double>(shares) * static_cast<long double>(priceOn(db, security, asOf).value_or(0));
    }
    return static_cast<std::int64_t>(std::llround(value / 1e10L));
}

} // namespace

std::int64_t accountBalance(Database& db, std::int64_t accountId, Date asOf)
{
    return cashBalance(db, accountId, asOf) + holdingsValue(db, accountId, asOf);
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
    for (const std::int64_t id : investment)
        result[id] += holdingsValue(db, id, asOf);
    return result;
}

} // namespace core

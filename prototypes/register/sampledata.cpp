// SPDX-License-Identifier: GPL-3.0-or-later
#include "sampledata.h"

#include <QDate>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringView>
#include <QVariant>

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

using namespace Qt::StringLiterals;

namespace sample {
namespace {

struct Line {
    QString category;
    std::int64_t cents = 0;
};

struct Txn {
    QDate date;
    QString payee;
    QString memo;
    bool check = false;
    std::vector<Line> lines;
};

// std::mt19937 gives the same numbers everywhere; the standard distributions
// do not, so ranges are computed here.
class Rng {
public:
    int between(int low, int high)
    {
        return low + static_cast<int>(engine_() % static_cast<std::uint32_t>(high - low + 1));
    }
    bool chance(int percent) { return between(1, 100) <= percent; }

private:
    std::mt19937 engine_{19920101u};
};

const QDate kStart(1992, 1, 1);
const QDate kEnd(2026, 12, 12);

// Prices rise about 3% a year from 1992, not compounded.
std::int64_t inflate(std::int64_t cents, QDate date)
{
    return cents * (100 + 3 * (date.year() - 1992)) / 100;
}

std::int64_t dollars(Rng& rng, int low, int high)
{
    return rng.between(low * 100, high * 100);
}

struct Shop {
    QStringView payee;
    QStringView category;
    int low;
    int high;
    int weight;
    bool deposit;
};

constexpr Shop kShops[] = {
    {u"Corner Grocery", u"Groceries", 25, 180, 22, false},
    {u"Maple Street Market", u"Groceries", 15, 120, 14, false},
    {u"Fuel Stop", u"Auto:Fuel", 20, 70, 14, false},
    {u"Golden Spoon Diner", u"Dining", 12, 65, 9, false},
    {u"Cash withdrawal", u"Cash", 20, 200, 8, false},
    {u"Pine Hardware", u"Home:Repairs", 8, 240, 6, false},
    {u"Riverbend Pharmacy", u"Medical:Pharmacy", 5, 90, 5, false},
    {u"Greenleaf Garden Center", u"Home:Garden", 10, 150, 3, false},
    {u"Oakwood Books", u"Entertainment:Books", 8, 60, 3, false},
    {u"Starlight Cinema", u"Entertainment", 10, 45, 3, false},
    {u"Summit Auto Service", u"Auto:Service", 40, 900, 3, false},
    {u"Elm Street Dental", u"Medical:Dental", 80, 450, 2, false},
    {u"Hilltop Community Fund", u"Gifts:Charity", 20, 200, 2, false},
    {u"Valley Mutual Insurance", u"Insurance:Auto", 300, 900, 1, false},
    {u"County Tax Collector", u"Taxes:Property", 400, 1800, 1, false},
    {u"Deposit", u"Gifts received", 25, 500, 2, true},
    {u"Refund", u"Refunds", 5, 120, 2, true},
};

constexpr QStringView kMemos[] = {u"Birthday", u"Reimbursable", u"Weekly shop",
                                  u"Returned item", u"Holiday", u"Split with roommate"};

const Shop& pickShop(Rng& rng)
{
    int total = 0;
    for (const Shop& shop : kShops)
        total += shop.weight;
    int pick = rng.between(1, total);
    for (const Shop& shop : kShops) {
        pick -= shop.weight;
        if (pick <= 0)
            return shop;
    }
    return kShops[0];
}

std::vector<Txn> makeTransactions(int count)
{
    Rng rng;
    std::vector<Txn> txns;
    txns.push_back({kStart, u"Opening balance"_s, {}, false, {{u"[Opening balance]"_s, 250000}}});

    // Paychecks every other Friday, with taxes and a retirement transfer.
    for (QDate d(1992, 1, 3); d <= kEnd; d = d.addDays(14)) {
        const std::int64_t gross = inflate(250000, d);
        txns.push_back({d, u"Harborview Engineering"_s, u"Payroll"_s, false,
                        {{u"Salary"_s, gross},
                         {u"Taxes:Federal"_s, -gross * 14 / 100},
                         {u"Taxes:State"_s, -gross * 5 / 100},
                         {u"Taxes:Social Security"_s, -gross * 62 / 1000},
                         {u"Taxes:Medicare"_s, -gross * 145 / 10000},
                         {u"[401(k)]"_s, -gross * 6 / 100}}});
    }

    int month = 0;
    for (QDate m = kStart; m <= kEnd; m = m.addMonths(1), ++month) {
        const auto add = [&](int day, QString payee, std::vector<Line> lines) {
            const QDate d = m.addDays(day);
            if (d <= kEnd)
                txns.push_back({d, std::move(payee), {}, false, std::move(lines)});
        };
        const std::int64_t interest = 90000 - month * 170;
        add(0, u"Lakeside Home Loans"_s,
            {{u"Mortgage:Interest"_s, -interest},
             {u"[Mortgage]"_s, -(115000 - interest)},
             {u"Mortgage:Escrow"_s, -inflate(22000, m)}});
        add(rng.between(4, 9), u"City Power & Light"_s,
            {{u"Utilities:Electric"_s, -inflate(dollars(rng, 60, 180), m)}});
        add(rng.between(10, 14), u"Riverside Water"_s,
            {{u"Utilities:Water"_s, -inflate(dollars(rng, 25, 60), m)}});
        add(rng.between(15, 18), u"Bluewave Telecom"_s,
            {{u"Utilities:Phone"_s, -inflate(dollars(rng, 45, 90), m)}});
        add(rng.between(20, 24), u"Payment - credit card"_s,
            {{u"[Credit card]"_s, -inflate(dollars(rng, 300, 1800), m)}});
        add(rng.between(25, 27), u"Transfer to savings"_s,
            {{u"[Savings]"_s, -inflate(40000, m)}});
    }

    // Everyday spending fills the rest, on random days.
    const int days = static_cast<int>(kStart.daysTo(kEnd));
    while (static_cast<int>(txns.size()) < count) {
        const QDate d = kStart.addDays(rng.between(0, days));
        const Shop& shop = pickShop(rng);
        const std::int64_t cents = inflate(dollars(rng, shop.low, shop.high), d);
        Txn txn{d, shop.payee.toString(), {}, false, {}};
        if (shop.deposit) {
            txn.lines.push_back({shop.category.toString(), cents});
        } else if (shop.category == u"Groceries" && rng.chance(12)) {
            const std::int64_t household = cents * rng.between(10, 40) / 100;
            txn.lines.push_back({u"Groceries"_s, -(cents - household)});
            txn.lines.push_back({u"Household"_s, -household});
        } else {
            txn.lines.push_back({shop.category.toString(), -cents});
        }
        txn.check = !shop.deposit && d.year() < 2005 && rng.chance(30);
        if (rng.chance(12))
            txn.memo = kMemos[static_cast<std::size_t>(rng.between(0, static_cast<int>(std::size(kMemos)) - 1))].toString();
        txns.push_back(std::move(txn));
    }

    std::stable_sort(txns.begin(), txns.end(),
                     [](const Txn& a, const Txn& b) { return a.date < b.date; });
    return txns;
}

// An empty QString can be null, which SQLite would store as NULL.
QString text(const QString& value) { return value.isNull() ? u""_s : value; }

bool run(QSqlQuery& query)
{
    if (query.exec())
        return true;
    qWarning("Sample data: %s", qPrintable(query.lastError().text()));
    return false;
}

bool run(QSqlDatabase& db, const QString& sql)
{
    QSqlQuery query(db);
    query.prepare(sql);
    return run(query);
}

} // namespace

bool generate(QSqlDatabase& db, int count)
{
    const bool schemaOk =
        run(db, u"CREATE TABLE txn ("
                "id INTEGER PRIMARY KEY, date TEXT NOT NULL, num TEXT NOT NULL DEFAULT '', "
                "payee TEXT NOT NULL DEFAULT '', memo TEXT NOT NULL DEFAULT '', "
                "cleared INTEGER NOT NULL DEFAULT 0)"_s)
        && run(db, u"CREATE TABLE split ("
                   "id INTEGER PRIMARY KEY, "
                   "txn_id INTEGER NOT NULL REFERENCES txn(id) ON DELETE CASCADE, "
                   "category TEXT NOT NULL DEFAULT '', memo TEXT NOT NULL DEFAULT '', "
                   "amount INTEGER NOT NULL)"_s)
        && run(db, u"CREATE INDEX split_by_txn ON split(txn_id)"_s)
        && run(db, u"CREATE INDEX txn_by_date ON txn(date, id)"_s);
    if (!schemaOk)
        return false;

    const std::vector<Txn> txns = makeTransactions(count);
    const QDate recent = kEnd.addDays(-45);
    Rng rng;
    int checkNumber = 1001;

    if (!db.transaction())
        return false;
    QSqlQuery insertTxn(db);
    insertTxn.prepare(u"INSERT INTO txn (date, num, payee, memo, cleared) VALUES (?, ?, ?, ?, ?)"_s);
    QSqlQuery insertSplit(db);
    insertSplit.prepare(u"INSERT INTO split (txn_id, category, amount) VALUES (?, ?, ?)"_s);

    for (const Txn& txn : txns) {
        const int cleared = txn.date < recent ? 2 : (rng.chance(70) ? 1 : 0);
        insertTxn.bindValue(0, txn.date.toString(Qt::ISODate));
        insertTxn.bindValue(1, txn.check ? QString::number(checkNumber++) : u""_s);
        insertTxn.bindValue(2, text(txn.payee));
        insertTxn.bindValue(3, text(txn.memo));
        insertTxn.bindValue(4, cleared);
        if (!run(insertTxn)) {
            db.rollback();
            return false;
        }
        const QVariant id = insertTxn.lastInsertId();
        for (const Line& line : txn.lines) {
            insertSplit.bindValue(0, id);
            insertSplit.bindValue(1, text(line.category));
            insertSplit.bindValue(2, QVariant::fromValue<qint64>(line.cents));
            if (!run(insertSplit)) {
                db.rollback();
                return false;
            }
        }
    }
    return db.commit();
}

} // namespace sample

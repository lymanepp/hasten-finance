// SPDX-License-Identifier: GPL-3.0-or-later
#include "registermodel.h"
#include "core/database.h"
#include "core/money.h"

#include <algorithm>

void RegisterModel::load(core::Database& db, qint64 account)
{
    // One result row per split line, in register order; consecutive lines
    // of a transaction become one register row. Categories show their full
    // path, such as "Auto:Fuel".
    auto query = db.prepare(R"(
        WITH RECURSIVE path(id, name) AS (
            SELECT id, name FROM category WHERE parent_id IS NULL
            UNION ALL SELECT c.id, p.name || ':' || c.name FROM category c JOIN path p ON c.parent_id = p.id
        )
        SELECT t.id, coalesce(s.id, -t.id), p.id, dest.account_id, t.date,
               coalesce(nullif(t.payee,''), sec.name, i.action, ''),
               coalesce('[' || a.name || ']', c.name, i.action, ''),
               ifnull(s.memo, ''), t.memo, s.amount,
               s.transfer_account_id IS NOT NULL AND dest.account_id IS NULL
        FROM txn t LEFT JOIN split s ON s.txn_id=t.id
        LEFT JOIN invest i ON i.txn_id=t.id
        LEFT JOIN security sec ON sec.id=i.security_id
        LEFT JOIN path c ON c.id=s.category_id
        LEFT JOIN account a ON a.id=s.transfer_account_id
        LEFT JOIN split p ON p.id=s.partner_id AND p.partner_id=s.id
        LEFT JOIN txn dest ON dest.id=p.txn_id AND dest.account_id=a.id
        WHERE t.account_id=? ORDER BY t.date,t.id,s.seq
    )");
    query.bind(1, static_cast<std::int64_t>(account));
    const auto text = [](const core::Money& money) { return QString::fromStdString(money.toString()); };
    std::vector<Row> rows;
    core::Money cash, total;
    bool anyAmount = false;
    std::int64_t txn = 0;
    QString txnMemo;
    // Fills in the finished row's summary columns.
    const auto finish = [&] {
        if (rows.empty())
            return;
        Row& row = rows.back();
        const Part& only = row.parts.front();
        row.category = row.isSplit() ? tr("--Split--") : only.category;
        row.memo = !row.isSplit() && !only.memo.isEmpty() ? only.memo : txnMemo;
        row.amount = anyAmount ? text(total) : QString{};
        cash += total;
        row.balance = text(cash);
    };
    while (query.step()) {
        if (rows.empty() || query.integer(0) != txn) {
            finish();
            txn = query.integer(0);
            txnMemo = QString::fromStdString(query.text(8));
            total = core::Money{};
            anyAmount = false;
            rows.push_back({{}, QString::fromStdString(query.text(4)), QString::fromStdString(query.text(5)),
                            {}, {}, {}, {}});
        }
        const auto amount = core::Money::fromCents(query.integer(9));
        if (!query.isNull(9)) {
            total += amount;
            anyAmount = true;
        }
        rows.back().parts.push_back({query.integer(1), query.integer(2), query.integer(3),
                                     QString::fromStdString(query.text(6)), QString::fromStdString(query.text(7)),
                                     query.isNull(9) ? QString{} : text(amount), query.integer(10) != 0});
    }
    finish();
    beginResetModel();
    rows_.swap(rows);
    endResetModel();
}

int RegisterModel::Row::transfers() const
{
    return static_cast<int>(std::count_if(parts.begin(), parts.end(), [](const Part& part) { return part.destination != 0; }));
}

bool RegisterModel::Row::unpaired() const
{
    return std::any_of(parts.begin(), parts.end(), [](const Part& part) { return part.unpaired; });
}

int RegisterModel::find(qint64 split) const
{
    for (int i = 0; i < rowCount(); ++i) {
        for (const Part& part : line(i).parts) {
            if (part.split == split)
                return i;
        }
    }
    return -1;
}

int RegisterModel::firstOnOrAfter(const QString& isoDate) const
{
    // Lines are in date order, so a binary search finds the first one.
    const auto found = std::lower_bound(rows_.begin(), rows_.end(), isoDate,
                                        [](const Row& row, const QString& date) { return row.date < date; });
    if (found == rows_.end())
        return rowCount() - 1;
    return static_cast<int>(found - rows_.begin());
}

bool RegisterModel::matches(int row, const QString& text) const
{
    const Row& item = line(row);
    const auto has = [&](const QString& field) { return field.contains(text, Qt::CaseInsensitive); };
    QString plain = text;
    plain.remove(QLatin1Char(','));
    const auto hasAmount = [&](QString amount) {
        amount.remove(QLatin1Char(','));
        return !plain.isEmpty() && amount.contains(plain);
    };
    if (has(item.date) || has(item.payee) || has(item.category) || has(item.memo) || hasAmount(item.amount))
        return true;
    return std::any_of(item.parts.begin(), item.parts.end(), [&](const Part& part) {
        return has(part.category) || has(part.memo) || hasAmount(part.amount);
    });
}

QVariant RegisterModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid())
        return {};
    if (role == Qt::TextAlignmentRole && index.column() >= 4)
        return int(Qt::AlignRight | Qt::AlignVCenter);
    if (role != Qt::DisplayRole && role != Qt::ToolTipRole)
        return {};
    const auto& item = line(index.row());
    switch (index.column()) {
    case 0: return item.date;
    case 1: return item.payee;
    case 2: return item.category;
    case 3: return item.memo;
    case 4: return item.amount;
    case 5: return item.balance;
    default: return {};
    }
}

QVariant RegisterModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    static const QStringList labels{tr("Date"), tr("Payee"), tr("Category / Transfer"),
                                    tr("Memo"), tr("Amount"), tr("Cash balance")};
    return labels.value(section);
}

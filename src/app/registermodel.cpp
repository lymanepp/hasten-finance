// SPDX-License-Identifier: GPL-3.0-or-later
#include "registermodel.h"
#include "core/database.h"
#include "core/money.h"

#include <algorithm>

void RegisterModel::load(core::Database& db, qint64 account)
{
    // Categories show their full path, such as "Auto:Fuel".
    auto query = db.prepare(R"(
        WITH RECURSIVE path(id, name) AS (
            SELECT id, name FROM category WHERE parent_id IS NULL
            UNION ALL SELECT c.id, p.name || ':' || c.name FROM category c JOIN path p ON c.parent_id = p.id
        )
        SELECT coalesce(s.id, -t.id), p.id, dest.account_id, t.date,
               coalesce(nullif(t.payee,''), sec.name, i.action, ''),
               coalesce('[' || a.name || ']', c.name, i.action, ''),
               coalesce(nullif(s.memo,''), t.memo), s.amount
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
    std::vector<Line> rows;
    core::Money cash;
    while (query.step()) {
        const auto amount = core::Money::fromCents(query.integer(7));
        cash += amount;
        rows.push_back({query.integer(0), query.integer(1), query.integer(2),
            QString::fromStdString(query.text(3)), QString::fromStdString(query.text(4)),
            QString::fromStdString(query.text(5)), QString::fromStdString(query.text(6)),
            query.isNull(7) ? QString{} : QString::fromStdString(amount.toString()), QString::fromStdString(cash.toString())});
    }
    beginResetModel();
    lines_.swap(rows);
    endResetModel();
}

int RegisterModel::find(qint64 id) const
{
    for (int i = 0; i < rowCount(); ++i)
        if (line(i).id == id)
            return i;
    return -1;
}

int RegisterModel::firstOnOrAfter(const QString& isoDate) const
{
    // Lines are in date order, so a binary search finds the first one.
    const auto found = std::lower_bound(lines_.begin(), lines_.end(), isoDate,
                                        [](const Line& line, const QString& date) { return line.date < date; });
    if (found == lines_.end())
        return rowCount() - 1;
    return static_cast<int>(found - lines_.begin());
}

bool RegisterModel::matches(int row, const QString& text) const
{
    const Line& item = line(row);
    const auto has = [&](const QString& field) { return field.contains(text, Qt::CaseInsensitive); };
    QString plain = text;
    plain.remove(QLatin1Char(','));
    QString amount = item.amount;
    amount.remove(QLatin1Char(','));
    return has(item.date) || has(item.payee) || has(item.category) || has(item.memo)
           || (!plain.isEmpty() && amount.contains(plain));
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

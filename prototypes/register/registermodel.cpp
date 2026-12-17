// SPDX-License-Identifier: GPL-3.0-or-later
#include "registermodel.h"

#include "core/money.h"

#include <QLocale>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimer>

#include <algorithm>
#include <initializer_list>

using namespace Qt::StringLiterals;

namespace {

bool run(QSqlQuery& query)
{
    if (query.exec())
        return true;
    qWarning("Register: %s", qPrintable(query.lastError().text()));
    return false;
}

bool run(QSqlDatabase db, const QString& sql, std::initializer_list<QVariant> values)
{
    QSqlQuery query(db);
    query.prepare(sql);
    int i = 0;
    for (const QVariant& value : values) {
        // An empty QString can be null, which SQLite would store as NULL.
        const bool nullText = value.typeId() == QMetaType::QString && value.toString().isNull();
        query.bindValue(i++, nullText ? QVariant(u""_s) : value);
    }
    return run(query);
}

QVariant cents(std::int64_t value) { return QVariant::fromValue<qint64>(value); }

} // namespace

RegisterModel::RegisterModel(QSqlDatabase db, QObject* parent)
    : QAbstractTableModel(parent), db_(std::move(db))
{
}

bool RegisterModel::load()
{
    QSqlQuery query(db_);
    query.setForwardOnly(true);
    query.prepare(u"SELECT t.id, t.date, t.num, t.payee, t.memo, t.cleared, "
                  "count(s.id), coalesce(sum(s.amount), 0), coalesce(min(s.category), '') "
                  "FROM txn t LEFT JOIN split s ON s.txn_id = t.id "
                  "GROUP BY t.id ORDER BY t.date, t.id"_s);
    if (!run(query))
        return false;

    beginResetModel();
    rows_.clear();
    std::int64_t balance = 0;
    while (query.next()) {
        Row row;
        row.id = query.value(0).toLongLong();
        row.date = QDate::fromString(query.value(1).toString(), Qt::ISODate);
        row.num = query.value(2).toString();
        row.payee = query.value(3).toString();
        row.memo = query.value(4).toString();
        row.cleared = query.value(5).toInt();
        row.splitCount = query.value(6).toInt();
        row.amount = query.value(7).toLongLong();
        row.category = query.value(8).toString();
        balance += row.amount;
        row.balance = balance;
        rows_.push_back(std::move(row));
    }
    endResetModel();
    return true;
}

int RegisterModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

int RegisterModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant RegisterModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid())
        return {};
    const Row& r = at(index.row());
    const int column = index.column();

    switch (role) {
    case Qt::DisplayRole:
    case Qt::EditRole:
        switch (column) {
        case Date:
            return role == Qt::EditRole ? QVariant(r.date) : QVariant(r.date.toString(dateFormat()));
        case Num: return r.num;
        case Payee: return r.payee;
        case Category:
            if (r.splitCount > 1)
                return role == Qt::EditRole ? QString() : tr("Split (%n lines)", nullptr, r.splitCount);
            return r.category;
        case Memo: return r.memo;
        case Cleared: return r.cleared == 2 ? u"R"_s : r.cleared == 1 ? u"c"_s : QString();
        case Payment: return r.amount < 0 ? formatCents(-r.amount) : QString();
        case Deposit: return r.amount > 0 ? formatCents(r.amount) : QString();
        case Balance: return formatCents(r.balance);
        }
        break;
    case Qt::TextAlignmentRole:
        if (column == Payment || column == Deposit || column == Balance)
            return QVariant::fromValue(Qt::AlignRight | Qt::AlignVCenter);
        if (column == Cleared)
            return QVariant::fromValue(Qt::AlignCenter);
        return QVariant::fromValue(Qt::AlignLeft | Qt::AlignVCenter);
    case IdRole: return r.id;
    case CentsRole:
        if (column == Balance)
            return cents(r.balance);
        return cents(r.amount);
    case SplitCountRole: return r.splitCount;
    }
    return {};
}

QVariant RegisterModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal)
        return {};
    if (role == Qt::TextAlignmentRole)
        return data(index(0, section), role);
    if (role != Qt::DisplayRole)
        return {};
    switch (section) {
    case Date: return tr("Date");
    case Num: return tr("Num");
    case Payee: return tr("Payee");
    case Category: return tr("Category");
    case Memo: return tr("Memo");
    case Cleared: return tr("Clr");
    case Payment: return tr("Payment");
    case Deposit: return tr("Deposit");
    case Balance: return tr("Balance");
    }
    return {};
}

Qt::ItemFlags RegisterModel::flags(const QModelIndex& index) const
{
    if (!index.isValid())
        return Qt::NoItemFlags;
    Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    switch (index.column()) {
    case Date:
    case Num:
    case Payee:
    case Memo:
        return flags | Qt::ItemIsEditable;
    case Category:
    case Payment:
    case Deposit:
        // A split transaction is edited in the split window.
        return at(index.row()).splitCount <= 1 ? flags | Qt::ItemIsEditable : flags;
    }
    return flags;
}

bool RegisterModel::setData(const QModelIndex& index, const QVariant& value, int role)
{
    if (!index.isValid() || role != Qt::EditRole || !(flags(index) & Qt::ItemIsEditable))
        return false;
    const int row = index.row();
    Row& r = at(row);
    const QString text = value.toString().trimmed();

    switch (index.column()) {
    case Date: {
        const QDate date = value.toDate();
        if (!date.isValid())
            return false;
        if (date == r.date)
            return true;
        if (!run(db_, u"UPDATE txn SET date = ? WHERE id = ?"_s, {date.toString(Qt::ISODate), r.id}))
            return false;
        // Re-sort after the editor has closed, not while it is still open.
        const qint64 id = r.id;
        QTimer::singleShot(0, this, [this, id] {
            if (load())
                emit transactionMoved(id);
        });
        return true;
    }
    case Num:
        if (!run(db_, u"UPDATE txn SET num = ? WHERE id = ?"_s, {text, r.id}))
            return false;
        r.num = text;
        break;
    case Payee:
        if (!run(db_, u"UPDATE txn SET payee = ? WHERE id = ?"_s, {text, r.id}))
            return false;
        r.payee = text;
        if (r.amount == 0 && r.category.isEmpty() && r.splitCount <= 1 && !text.isEmpty())
            autofill(row);
        break;
    case Memo:
        if (!run(db_, u"UPDATE txn SET memo = ? WHERE id = ?"_s, {text, r.id}))
            return false;
        r.memo = text;
        break;
    case Category:
        if (!run(db_, u"UPDATE split SET category = ? WHERE txn_id = ?"_s, {text, r.id}))
            return false;
        r.category = text;
        break;
    case Payment:
    case Deposit:
        if (!setAmount(row, index.column(), text))
            return false;
        break;
    default:
        return false;
    }
    rowChanged(row);
    return true;
}

bool RegisterModel::setAmount(int row, int column, const QString& text)
{
    Row& r = at(row);
    QString cleaned = text;
    cleaned.remove(u'$').remove(u' ');
    std::int64_t value = 0;
    if (!cleaned.isEmpty()) {
        const auto parsed = core::Money::parse(cleaned.toStdString());
        if (!parsed || parsed->cents() < 0)
            return false;
        value = parsed->cents();
    }

    std::int64_t amount = r.amount;
    if (column == Payment)
        amount = value != 0 ? -value : (r.amount < 0 ? 0 : r.amount);
    else
        amount = value != 0 ? value : (r.amount > 0 ? 0 : r.amount);
    if (amount == r.amount)
        return true;

    if (!run(db_, u"UPDATE split SET amount = ? WHERE txn_id = ?"_s, {cents(amount), r.id}))
        return false;
    r.amount = amount;
    updateBalances(row);
    return true;
}

// Copies the splits of the newest other transaction with the same payee.
bool RegisterModel::autofill(int row)
{
    const Row& r = at(row);
    for (int i = rowCount() - 1; i >= 0; --i) {
        const Row& source = at(i);
        if (i == row || source.payee.compare(r.payee, Qt::CaseInsensitive) != 0)
            continue;
        // Without a transaction the delete could stand without its inserts.
        if (!db_.transaction())
            return false;
        const bool ok =
            run(db_, u"DELETE FROM split WHERE txn_id = ?"_s, {r.id})
            && run(db_, u"INSERT INTO split (txn_id, category, memo, amount) "
                        "SELECT ?, category, memo, amount FROM split WHERE txn_id = ? ORDER BY id"_s,
                   {r.id, source.id});
        if (!ok || !db_.commit()) {
            db_.rollback();
            return false;
        }
        refreshRow(row);
        updateBalances(row);
        return true;
    }
    return false;
}

bool RegisterModel::refreshRow(int row)
{
    Row& r = at(row);
    QSqlQuery query(db_);
    query.prepare(u"SELECT count(*), coalesce(sum(amount), 0), coalesce(min(category), '') "
                  "FROM split WHERE txn_id = ?"_s);
    query.bindValue(0, r.id);
    if (!run(query) || !query.next())
        return false;
    r.splitCount = query.value(0).toInt();
    r.amount = query.value(1).toLongLong();
    r.category = query.value(2).toString();
    return true;
}

void RegisterModel::updateBalances(int fromRow)
{
    if (fromRow >= rowCount())
        return;
    std::int64_t balance = fromRow > 0 ? at(fromRow - 1).balance : 0;
    for (auto it = rows_.begin() + fromRow; it != rows_.end(); ++it) {
        balance += it->amount;
        it->balance = balance;
    }
    emit dataChanged(index(fromRow, Balance), index(rowCount() - 1, Balance));
}

void RegisterModel::rowChanged(int row)
{
    emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
}

int RegisterModel::rowForId(qint64 id) const
{
    const auto it = std::find_if(rows_.begin(), rows_.end(), [id](const Row& r) { return r.id == id; });
    return it == rows_.end() ? -1 : static_cast<int>(it - rows_.begin());
}

int RegisterModel::addTransaction()
{
    const QDate today = QDate::currentDate();
    QSqlQuery insert(db_);
    insert.prepare(u"INSERT INTO txn (date) VALUES (?)"_s);
    insert.bindValue(0, today.toString(Qt::ISODate));
    if (!db_.transaction())
        return -1;
    if (!run(insert)) {
        db_.rollback();
        return -1;
    }
    const qint64 id = insert.lastInsertId().toLongLong();
    if (!run(db_, u"INSERT INTO split (txn_id, amount) VALUES (?, 0)"_s, {id}) || !db_.commit()) {
        db_.rollback();
        return -1;
    }

    const auto it = std::upper_bound(rows_.begin(), rows_.end(), today,
                                     [](QDate date, const Row& r) { return date < r.date; });
    const int row = static_cast<int>(it - rows_.begin());
    Row r;
    r.id = id;
    r.date = today;
    r.splitCount = 1;
    beginInsertRows({}, row, row);
    rows_.insert(it, std::move(r));
    endInsertRows();
    updateBalances(row);
    return row;
}

bool RegisterModel::deleteTransaction(int row)
{
    const qint64 id = at(row).id;
    if (!db_.transaction())
        return false;
    if (!run(db_, u"DELETE FROM split WHERE txn_id = ?"_s, {id})
        || !run(db_, u"DELETE FROM txn WHERE id = ?"_s, {id}) || !db_.commit()) {
        db_.rollback();
        return false;
    }
    beginRemoveRows({}, row, row);
    rows_.erase(rows_.begin() + row);
    endRemoveRows();
    updateBalances(row);
    return true;
}

bool RegisterModel::toggleCleared(int row)
{
    Row& r = at(row);
    if (r.cleared == 2)
        return false; // Reconciled; only reconciliation may change it.
    const int cleared = r.cleared == 1 ? 0 : 1;
    if (!run(db_, u"UPDATE txn SET cleared = ? WHERE id = ?"_s, {cleared, r.id}))
        return false;
    r.cleared = cleared;
    rowChanged(row);
    return true;
}

std::vector<SplitLine> RegisterModel::splits(int row) const
{
    std::vector<SplitLine> lines;
    QSqlQuery query(db_);
    query.prepare(u"SELECT category, memo, amount FROM split WHERE txn_id = ? ORDER BY id"_s);
    query.bindValue(0, at(row).id);
    if (run(query)) {
        while (query.next())
            lines.push_back({query.value(0).toString(), query.value(1).toString(),
                             query.value(2).toLongLong()});
    }
    return lines;
}

bool RegisterModel::setSplits(int row, const std::vector<SplitLine>& lines)
{
    if (lines.empty())
        return false;
    const qint64 id = at(row).id;
    if (!db_.transaction())
        return false;
    bool ok = run(db_, u"DELETE FROM split WHERE txn_id = ?"_s, {id});
    for (const SplitLine& line : lines) {
        ok = ok && run(db_, u"INSERT INTO split (txn_id, category, memo, amount) VALUES (?, ?, ?, ?)"_s,
                       {id, line.category, line.memo, cents(line.cents)});
    }
    if (!ok || !db_.commit()) {
        db_.rollback();
        return false;
    }
    refreshRow(row);
    updateBalances(row);
    rowChanged(row);
    return true;
}

QStringList RegisterModel::payees() const
{
    QStringList names;
    QSqlQuery query(db_);
    query.prepare(u"SELECT DISTINCT payee FROM txn WHERE payee <> '' ORDER BY payee COLLATE NOCASE"_s);
    if (run(query)) {
        while (query.next())
            names << query.value(0).toString();
    }
    return names;
}

QStringList RegisterModel::categories() const
{
    QStringList names;
    QSqlQuery query(db_);
    query.prepare(u"SELECT DISTINCT category FROM split WHERE category <> '' ORDER BY category COLLATE NOCASE"_s);
    if (run(query)) {
        while (query.next())
            names << query.value(0).toString();
    }
    return names;
}

QString RegisterModel::dateFormat()
{
    static const QString format = [] {
        const QLocale locale;
        if (locale.language() == QLocale::C)
            return u"yyyy-MM-dd"_s; // No real locale is set, so use ISO dates.
        QString f = locale.dateFormat(QLocale::ShortFormat);
        if (!f.contains(u"yyyy"_s))
            f.replace(u"yy"_s, u"yyyy"_s);
        return f;
    }();
    return format;
}

QString RegisterModel::formatCents(std::int64_t value)
{
    return QString::fromStdString(core::Money::fromCents(value).toString());
}

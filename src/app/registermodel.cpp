// SPDX-License-Identifier: GPL-3.0-or-later
#include "registermodel.h"
#include "dateedit.h"
#include "core/database.h"
#include "core/balances.h"
#include "core/entry.h"
#include "core/ledger.h"
#include "core/money.h"

#include <QGuiApplication>
#include <QPalette>
#include <QRegularExpression>

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace {
QString money(qint64 cents) { return QString::fromStdString(core::Money::fromCents(cents).toString()); }
// A payment's size, without negating it: a total read from the ledger can
// be the smallest amount there is, which has no opposite.
QString payment(qint64 cents)
{
    QString text = money(cents);
    if (text.startsWith(u'-'))
        text.remove(0, 1);
    return text;
}
} // namespace

std::pair<QStringList, QHash<QString, qint64>> RegisterModel::categoriesOf(core::Database& db)
{
    // Every category by its full path, such as "Auto:Fuel".
    QStringList names;
    QHash<QString, qint64> ids;
    auto categories = db.prepare(R"(
        WITH RECURSIVE path(id, name) AS (
            SELECT id, name FROM category WHERE parent_id IS NULL
            UNION ALL SELECT c.id, p.name || ':' || c.name FROM category c JOIN path p ON c.parent_id = p.id
        )
        SELECT id, name FROM path ORDER BY name COLLATE NOCASE)");
    while (categories.step()) {
        const auto name = QString::fromStdString(categories.text(1));
        names << name;
        ids.insert(name.toCaseFolded(), categories.integer(0));
    }
    return {std::move(names), std::move(ids)};
}

void RegisterModel::load(core::Ledger& ledger, qint64 account)
{
    core::Database& db = ledger.database();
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
               s.transfer_account_id IS NOT NULL AND dest.account_id IS NULL,
               t.num, t.cleared, ifnull(s.category_id, 0), i.txn_id IS NOT NULL, s.transfer_account_id IS NOT NULL,
               p.id IS NOT NULL AND ((SELECT count(*) FROM split WHERE txn_id = p.txn_id) > 1
                                     OR EXISTS (SELECT 1 FROM invest WHERE txn_id = p.txn_id)),
               EXISTS (SELECT 1 FROM feed_match WHERE txn_id=t.id), )" + core::kContributes + R"(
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
    std::vector<Row> rows;
    core::Money cash, total;
    bool anyAmount = false, contributes = false;
    // Fills in the finished row's summary columns.
    const auto finish = [&] {
        if (rows.empty())
            return;
        Row& row = rows.back();
        const Part& only = row.parts.front();
        row.category = row.isSplit() ? tr("--Split--") : only.category;
        row.memoOnLine = !row.isSplit() && !only.memo.isEmpty();
        row.memo = row.memoOnLine ? only.memo : row.txnMemo;
        row.cents = total.cents();
        row.hasAmount = anyAmount;
        row.amount = anyAmount ? money(total.cents()) : QString{};
        if (contributes)
            cash += total;
        row.balance = QString::fromStdString(cash.toString());
    };
    while (query.step()) {
        if (rows.empty() || query.integer(0) != rows.back().txn) {
            finish();
            total = core::Money{};
            anyAmount = false;
            Row row;
            row.txn = query.integer(0);
            row.date = QString::fromStdString(query.text(4));
            row.payee = QString::fromStdString(query.text(5));
            row.txnMemo = QString::fromStdString(query.text(8));
            row.num = QString::fromStdString(query.text(11));
            row.cleared = static_cast<int>(query.integer(12));
            row.invest = query.integer(14) != 0;
            row.matched = query.integer(17) != 0;
            contributes = query.integer(18) != 0;
            rows.push_back(std::move(row));
        }
        const auto amount = core::Money::fromCents(query.integer(9));
        if (!query.isNull(9)) {
            total += amount;
            anyAmount = true;
        }
        rows.back().parts.push_back({query.integer(1), query.integer(2), query.integer(3),
                                     QString::fromStdString(query.text(6)), QString::fromStdString(query.text(7)),
                                     query.isNull(9) ? QString{} : money(amount.cents()), query.integer(10) != 0,
                                     query.integer(13), query.integer(15) != 0, query.integer(16) != 0,
                                     query.isNull(9) ? 0 : amount.cents()});
    }
    finish();

    auto [names, ids] = categoriesOf(db);
    // Transfers go to any account but this one; closed ones aren't offered.
    QHash<QString, qint64> accounts;
    QHash<QString, QString> spelled;
    QStringList transfers;
    auto list = db.prepare("SELECT id, name, closed FROM account ORDER BY name COLLATE NOCASE");
    while (list.step()) {
        const auto name = QString::fromStdString(list.text(1));
        accounts.insert(name.toCaseFolded(), list.integer(0));
        spelled.insert(name.toCaseFolded(), name);
        if (list.integer(0) != account && !list.integer(2))
            transfers << name;
    }

    // Payees used in the last 12 months, spelled as most recently used.
    QStringList payees;
    // Through today: a payee only on a future date hasn't been used yet.
    auto recent = db.prepare("SELECT payee, max(date) FROM txn WHERE payee <> '' AND date BETWEEN ?1 AND ?2 "
                             "GROUP BY payee COLLATE NOCASE ORDER BY payee COLLATE NOCASE");
    const QDate today = QDate::currentDate();
    recent.bind(1, today.addYears(-1).toString(Qt::ISODate).toStdString())
        .bind(2, today.toString(Qt::ISODate).toStdString());
    while (recent.step())
        payees << QString::fromStdString(recent.text(0));

    beginResetModel();
    ledger_ = &ledger;
    account_ = account;
    rows_.swap(rows);
    categoryNames_ = std::move(names);
    categoryIds_ = std::move(ids);
    accountIds_ = std::move(accounts);
    accountNames_ = std::move(spelled);
    transferNames_ = std::move(transfers);
    payees_ = std::move(payees);
    draft_.reset();
    endResetModel();
}

void RegisterModel::reload()
{
    if (ledger_)
        load(*ledger_, account_);
}

int RegisterModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid())
        return 0;
    // The blank row for a new transaction, once an account is open.
    return transactions() + (ledger_ && account_ ? 1 : 0);
}

int RegisterModel::Row::transfers() const
{
    return static_cast<int>(std::count_if(parts.begin(), parts.end(), [](const Part& part) { return part.destination != 0; }));
}

bool RegisterModel::Row::unpaired() const
{
    return std::any_of(parts.begin(), parts.end(), [](const Part& part) { return part.unpaired; });
}

bool RegisterModel::Row::anyTransfer() const
{
    return std::any_of(parts.begin(), parts.end(), [](const Part& part) { return part.transfer; });
}

int RegisterModel::find(qint64 split) const
{
    for (int i = 0; i < transactions(); ++i) {
        for (const Part& part : line(i).parts) {
            if (part.split == split)
                return i;
        }
    }
    return -1;
}

int RegisterModel::findTransaction(qint64 txn) const
{
    for (int i = 0; i < transactions(); ++i)
        if (line(i).txn == txn)
            return i;
    return -1;
}

int RegisterModel::firstOnOrAfter(const QString& isoDate) const
{
    // Lines are in date order, so a binary search finds the first one.
    const auto found = std::lower_bound(rows_.begin(), rows_.end(), isoDate,
                                        [](const Row& row, const QString& date) { return row.date < date; });
    if (found == rows_.end())
        return transactions() - 1;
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
    if (has(item.date) || has(shownDate(item.date)) || has(item.payee) || has(item.category) || has(item.memo) || hasAmount(item.amount)
        || has(item.num))
        return true;
    return std::any_of(item.parts.begin(), item.parts.end(), [&](const Part& part) {
        return has(part.category) || has(part.memo) || hasAmount(part.amount);
    });
}

QString RegisterModel::shownDate(const QString& iso)
{
    const QDate day = QDate::fromString(iso, Qt::ISODate);
    return day.isValid() ? day.toString(DateEdit::format()) : iso;
}

void RegisterModel::refreshShown()
{
    if (rowCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, ColumnCount - 1), {Qt::DisplayRole});
}

QVariant RegisterModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid())
        return {};
    const int column = index.column();
    if (role == Qt::TextAlignmentRole) {
        if (column >= Payment)
            return int(Qt::AlignRight | Qt::AlignVCenter);
        if (column == Cleared)
            return int(Qt::AlignCenter);
        return {};
    }
    if (role == Qt::ForegroundRole) {
        // Reconciled transactions are grey, in the system's colors, until
        // they're being changed.
        const int at = index.row();
        if (isBlank(at) || (draft_ && draft_->row == at) || line(at).cleared != 2)
            return {};
        return QGuiApplication::palette().brush(QPalette::Disabled, QPalette::Text);
    }
    if (role != Qt::DisplayRole && role != Qt::ToolTipRole && role != Qt::EditRole)
        return {};
    const int row = index.row();
    const bool drafted = draft_ && draft_->row == row;
    if (isBlank(row) && !drafted) {
        if (role == Qt::EditRole && column == Date)
            return newDate();
        return {};
    }
    // What's shown: the draft's values where the row is being edited.
    const Row* item = isBlank(row) ? nullptr : &line(row);
    const QString date = drafted ? draft_->date : item->date;
    const qint64 cents = drafted ? draft_->cents : item->cents;
    const bool hasAmount = drafted || item->hasAmount;
    switch (column) {
    case Date:
        if (role == Qt::EditRole)
            return QDate::fromString(date, Qt::ISODate);
        return shownDate(date);
    case Num: return drafted ? draft_->num : item->num;
    case Payee: return drafted ? draft_->payee : item->payee;
    case Category: return drafted ? draft_->category : item->category;
    case Memo: return drafted ? draft_->memo : item->memo;
    case Cleared: {
        if (!item)
            return {};
        if (role == Qt::ToolTipRole && item->matched)
            return tr("Linked to a download");
        const QString marker = item->matched ? QStringLiteral("↓") : QString{};
        return marker + (item->cleared == 2 ? QStringLiteral("R") : item->cleared == 1 ? QStringLiteral("c") : QString{});
    }
    case Payment: return hasAmount && cents < 0 ? payment(cents) : QString{};
    case Deposit: return hasAmount && cents > 0 ? money(cents) : QString{};
    case Amount: return hasAmount ? money(cents) : QString{};
    case Balance: return item && !drafted ? item->balance : QString{};
    default: return {};
    }
}

QVariant RegisterModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    static const QStringList labels{tr("Date"), tr("Num"), tr("Payee"), tr("Category / Transfer"), tr("Memo"),
                                    tr("Clr"), tr("Payment"), tr("Deposit"), tr("Amount"), tr("Balance")};
    return labels.value(section);
}

Qt::ItemFlags RegisterModel::flags(const QModelIndex& index) const
{
    if (!index.isValid())
        return Qt::NoItemFlags;
    const Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    const int column = index.column();
    const bool lineField = column == Category || column == Payment || column == Deposit || column == Amount;
    const bool headerField = column == Date || column == Num || column == Payee || column == Memo;
    // Lines from the Split window change there until they're recorded. Lines
    // a payee filled in have no amounts yet: the amount is typed here.
    if (draft_ && draft_->row == index.row() && draft_->lines)
        return headerField || (draft_->divide && lineField && column != Category) ? flags | Qt::ItemIsEditable : flags;
    if (isBlank(index.row()))
        return lineField || headerField ? flags | Qt::ItemIsEditable : flags;
    const Row& item = line(index.row());
    if (item.invest)
        return flags; // Investment actions wait for phase 6.
    // A transfer whose other side is a split's line or an investment action
    // changes its amount and date there.
    const bool fixed = std::any_of(item.parts.begin(), item.parts.end(), [](const Part& p) { return p.partnerFixed; });
    if (column == Date && fixed)
        return flags;
    if (item.isSplit())
        // A split's lines change in its Split window.
        return headerField ? flags | Qt::ItemIsEditable : flags;
    if (lineField && column != Category && (fixed || item.unpaired()))
        // An unpaired transfer's amount is checked against the review list;
        // it can be given a category or another account instead.
        return flags;
    if (column == Category && fixed)
        return flags;
    return lineField || headerField ? flags | Qt::ItemIsEditable : flags;
}

RegisterModel::Draft& RegisterModel::draftFor(int row)
{
    if (!draft_ || draft_->row != row) {
        Draft draft;
        draft.row = row;
        if (isBlank(row)) {
            draft.date = newDate().toString(Qt::ISODate);
        } else {
            const Row& item = line(row);
            draft = {row, item.date, item.num, item.payee, item.category, item.memo, item.cents};
        }
        draft_ = draft;
    }
    return *draft_;
}

bool RegisterModel::setData(const QModelIndex& index, const QVariant& value, int role)
{
    if (!index.isValid() || role != Qt::EditRole || !(flags(index) & Qt::ItemIsEditable))
        return false;
    const int row = index.row();
    const int column = index.column();
    // Amounts: "12" means 12.00. Payment and Deposit are positive; the
    // single Amount column is signed.
    std::optional<qint64> parsed;
    if (column == Payment || column == Deposit || column == Amount) {
        QString text = value.toString().trimmed();
        text.remove(QLatin1Char('$')).remove(QLatin1Char(' '));
        if (text.isEmpty()) {
            parsed = 0;
        } else {
            const auto money = core::Money::parse(text.toStdString());
            // The smallest amount there is has no opposite, so it couldn't be
            // shown as a payment, or be a transfer's other side.
            if (!money || (column != Amount && money->cents() < 0)
                || money->cents() == std::numeric_limits<std::int64_t>::min())
                return false;
            parsed = money->cents();
        }
    }
    if (column == Date && !value.toDate().isValid())
        return false;
    Draft& draft = draftFor(row);
    switch (column) {
    case Date: draft.date = value.toDate().toString(Qt::ISODate); break;
    case Num: draft.num = value.toString().trimmed(); break;
    case Payee: {
        // Spelled as listed when it's a payee used before: completing keeps
        // the case typed.
        draft.payee = value.toString().trimmed();
        const auto known = std::find_if(payees_.begin(), payees_.end(), [&](const QString& payee) {
            return payee.compare(draft.payee, Qt::CaseInsensitive) == 0;
        });
        if (known != payees_.end())
            draft.payee = *known;
        if (isBlank(row))
            autofill(draft);
        break;
    }
    case Category: draft.category = canonicalCategory(value.toString()); break;
    case Memo: draft.memo = value.toString().trimmed(); break;
    case Payment:
        // Clearing the payment leaves a deposit alone, and the reverse.
        draft.cents = *parsed ? -*parsed : (draft.cents < 0 ? 0 : draft.cents);
        break;
    case Deposit: draft.cents = *parsed ? *parsed : (draft.cents > 0 ? 0 : draft.cents); break;
    case Amount: draft.cents = *parsed; break;
    default: return false;
    }
    emit dataChanged(this->index(row, 0), this->index(row, ColumnCount - 1));
    return true;
}

namespace {

// A category path as stored: each level trimmed, so "Home: Repairs" is
// "Home:Repairs" whether it's looked up or created.
QString categoryPath(const QString& text)
{
    QStringList parts = text.split(QLatin1Char(':'));
    for (QString& part : parts)
        part = part.trimmed();
    return parts.join(QLatin1Char(':'));
}

} // namespace

QString RegisterModel::canonicalCategory(const QString& typed) const
{
    // A category comes first; then an account, with or without its
    // brackets: "card" and "[card]" become "[Card]".
    const QString text = typed.trimmed();
    const QString path = categoryPath(text);
    const auto found = std::find_if(categoryNames_.begin(), categoryNames_.end(),
                                    [&](const QString& name) { return name.compare(path, Qt::CaseInsensitive) == 0; });
    if (found != categoryNames_.end())
        return *found;
    QString name = text;
    if (name.startsWith(QLatin1Char('[')))
        name.remove(0, 1);
    if (name.endsWith(QLatin1Char(']')))
        name.chop(1);
    const auto account = accountNames_.constFind(name.trimmed().toCaseFolded());
    if (account != accountNames_.constEnd())
        return QLatin1Char('[') + *account + QLatin1Char(']');
    return text.startsWith(QLatin1Char('[')) ? text : path;
}

bool RegisterModel::splitEditable(int row) const
{
    return ledger_ && row >= 0 && row <= transactions() && (isBlank(row) || !line(row).invest);
}

std::vector<RegisterModel::SplitLine> RegisterModel::splitLines(int row) const
{
    const bool drafted = draft_ && draft_->row == row;
    if (drafted && draft_->lines)
        return *draft_->lines;
    std::vector<SplitLine> lines;
    if (isBlank(row)) {
        // A new transaction: what's been typed, if anything.
        if (drafted && (!draft_->category.isEmpty() || draft_->cents))
            lines.push_back({0, draft_->category, {}, draft_->cents});
        return lines;
    }
    const Row& item = line(row);
    if (item.isSplit()) {
        for (const Part& part : item.parts)
            lines.push_back({part.split, part.category, part.memo, part.cents, part.partnerFixed,
                             part.transfer && part.unpaired});
        return lines;
    }
    // A simple transaction: its line, as the register shows it now.
    const Part& part = item.parts.front();
    SplitLine only{part.split, drafted ? draft_->category : part.category, part.memo,
                   drafted ? draft_->cents : part.cents, part.partnerFixed, part.transfer && part.unpaired};
    if (item.memoOnLine)
        only.memo = drafted ? draft_->memo : item.memo;
    lines.push_back(only);
    return lines;
}

qint64 RegisterModel::splitAmount(int row) const
{
    if (draft_ && draft_->row == row)
        return draft_->cents;
    return isBlank(row) ? 0 : line(row).cents;
}

void RegisterModel::autofill(Draft& draft)
{
    // Take back what the previous payee filled in, where it's untouched:
    // its lines while still undivided, its category and memo while as filled.
    if (draft.filledLines && draft.divide) {
        draft.lines.reset();
        draft.category.clear();
        draft.divide = false;
    } else if (draft.filledCategory && !draft.lines && draft.category == *draft.filledCategory) {
        draft.category.clear();
    }
    if (draft.filledMemo && draft.memo == *draft.filledMemo)
        draft.memo.clear();
    draft.filledCategory.reset();
    draft.filledMemo.reset();
    draft.filledLines = false;

    if (!ledger_ || draft.payee.isEmpty())
        return;
    const auto recall = core::recallPayee(ledger_->database(), account_, draft.payee.toStdString());
    if (!recall)
        return;
    // Names by ID, as the lists spell them. Only accounts a transfer can be
    // typed to are filled: not a closed one, nor this one.
    QHash<qint64, QString> categories, accounts;
    for (const QString& path : categoryNames_)
        categories.insert(categoryIds_.value(path.toCaseFolded()), path);
    for (const QString& name : transferNames_)
        accounts.insert(accountIds_.value(name.toCaseFolded()), name);
    std::vector<SplitLine> lines;
    for (const core::RecalledLine& each : recall->lines) {
        SplitLine line;
        if (each.category)
            line.category = categories.value(*each.category);
        else if (each.transfer && accounts.contains(*each.transfer))
            line.category = QLatin1Char('[') + accounts.value(*each.transfer) + QLatin1Char(']');
        line.memo = QString::fromStdString(each.memo);
        lines.push_back(line);
    }
    const QString memo = QString::fromStdString(recall->memo);
    // Each field only while it's empty: what was typed stays.
    if (lines.size() > 1) {
        // A split: its lines, to divide the amount among.
        if (!draft.category.isEmpty() || draft.lines)
            return;
        for (SplitLine& line : lines)
            line.cents = 0;
        draft.category = tr("--Split--");
        draft.lines = lines;
        draft.divide = true;
        draft.filledLines = true;
        if (draft.memo.isEmpty() && !memo.isEmpty()) {
            draft.memo = memo;
            draft.filledMemo = memo;
        }
        return;
    }
    // A simple transaction: its category, and its line's memo or its own.
    const QString category = lines.empty() ? QString{} : lines.front().category;
    const QString lineMemo = !lines.empty() && !lines.front().memo.isEmpty() ? lines.front().memo : memo;
    if (draft.category.isEmpty() && !draft.lines && !category.isEmpty()) {
        draft.category = category;
        draft.filledCategory = category;
    }
    if (draft.memo.isEmpty() && !lineMemo.isEmpty()) {
        draft.memo = lineMemo;
        draft.filledMemo = lineMemo;
    }
}

void RegisterModel::setSplitLines(int row, const std::vector<SplitLine>& lines)
{
    if (!splitEditable(row) || lines == splitLines(row))
        return;
    core::Money total; // Throws, rather than wrapping, past what fits.
    for (const SplitLine& each : lines)
        total += core::Money::fromCents(each.cents);
    Draft& draft = draftFor(row);
    draft.cents = total.cents();
    // A simple transaction's memo shown on its line moves into the line;
    // the register shows the transaction's own.
    if (!draft.lines && !isBlank(row) && line(row).memoOnLine)
        draft.memo = line(row).txnMemo;
    draft.lines = lines;
    draft.divide = false; // The window divided the amount: they're the lines typed now.
    draft.filledLines = false;
    draft.category = lines.size() > 1 ? tr("--Split--") : lines.empty() ? QString{} : lines.front().category;
    emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
}

bool RegisterModel::draftIsIncome(const QString& category) const
{
    if (!draft_)
        return false;
    if (draft_->lines) {
        for (const SplitLine& line : *draft_->lines)
            if (line.category.compare(category, Qt::CaseInsensitive) == 0)
                return line.cents > 0;
    }
    return draft_->cents > 0;
}

void RegisterModel::resolve(const QString& text, core::EntryLine& part) const
{
    if (text.startsWith(QLatin1Char('['))) {
        QString name = text.mid(1);
        if (name.endsWith(QLatin1Char(']')))
            name.chop(1);
        const auto found = accountIds_.constFind(name.trimmed().toCaseFolded());
        if (found == accountIds_.constEnd())
            throw std::runtime_error(tr("There's no account named “%1”.").arg(name.trimmed()).toStdString());
        part.transfer = *found;
    } else if (!text.isEmpty()) {
        const QString path = categoryPath(text);
        const auto found = categoryIds_.constFind(path.toCaseFolded());
        if (found == categoryIds_.constEnd())
            throw UnknownCategory(path);
        part.category = *found;
    }
}

qint64 RegisterModel::transferTarget(const QString& text) const
{
    QString name = text.trimmed();
    const bool bracketed = name.startsWith(QLatin1Char('[')) && name.endsWith(QLatin1Char(']'));
    if (bracketed)
        name = name.mid(1, name.size() - 2);
    else if (categoryIds_.contains(categoryPath(name).toCaseFolded()))
        return 0; // A category wins when names collide.
    const auto found = accountIds_.constFind(name.trimmed().toCaseFolded());
    return found == accountIds_.constEnd() ? 0 : *found;
}

QStringList RegisterModel::partnerWarnings(const Draft& draft, const Row& item) const
{
    QStringList result;
    for (const Part& part : item.parts) {
        if (!part.partner || !part.transfer)
            continue;
        auto query = ledger_->database().prepare(
            "SELECT t.cleared, t.date, t.payee, a.name FROM split s JOIN txn t ON t.id = s.txn_id "
            "JOIN account a ON a.id = t.account_id WHERE s.id = ?1");
        query.bind(1, static_cast<std::int64_t>(part.partner));
        if (!query.step())
            continue;
        const bool reconciled = query.integer(0) == 2;
        const QString where = QString::fromStdString(query.text(3));
        // This line as the write leaves it: gone, or its amount and category.
        bool kept = true;
        qint64 cents = part.cents;
        QString category = part.category;
        if (draft.lines) {
            const auto line = std::find_if(draft.lines->begin(), draft.lines->end(),
                                           [&](const SplitLine& each) { return each.split == part.split; });
            kept = line != draft.lines->end();
            if (kept) {
                cents = line->cents;
                category = line->category;
            }
        } else if (!item.isSplit()) {
            cents = draft.cents;
            category = draft.category;
        }
        const qint64 target = kept ? transferTarget(category) : 0;
        const bool moved = kept && target && target != part.destination;
        const bool removed = !kept || !target;
        const bool changed = removed || moved || cents != part.cents
                             // A date or payee the sides shared follows, unless the other
                             // side is one line of a split or an investment action: it keeps
                             // its own payee, and a date change there is refused.
                             || (!part.partnerFixed && draft.date != item.date
                                 && QString::fromStdString(query.text(1)) == item.date)
                             || (!part.partnerFixed && draft.payee != item.payee
                                 && QString::fromStdString(query.text(2)) == item.payee);
        if (!changed)
            continue;
        if (reconciled)
            result << tr("The other side of this transfer, in %1, has been reconciled: changing it can make the "
                         "statement it was reconciled against no longer add up.").arg(where);
        if (moved) {
            auto name = ledger_->database().prepare("SELECT name FROM account WHERE id = ?1");
            name.bind(1, static_cast<std::int64_t>(target));
            result << tr("This moves the other side of the transfer from %1 to %2.")
                          .arg(where, name.step() ? QString::fromStdString(name.text(0)) : QString());
        }
        else if (removed)
            result << tr("This deletes the other side of the transfer, in %1.").arg(where);
    }
    return result;
}

QStringList RegisterModel::warnings() const
{
    QStringList result;
    if (!draft_ || !ledger_)
        return result;
    const Draft& draft = *draft_;
    const Row* item = isBlank(draft.row) ? nullptr : &line(draft.row);
    if (item && item->cleared == 2)
        result << tr("This transaction has been reconciled: changing it can make the statement it was reconciled "
                     "against no longer add up.");
    const QDate date = QDate::fromString(draft.date, Qt::ISODate);
    const QDate today = QDate::currentDate();
    if (date.isValid() && (!item || item->date != draft.date)) {
        if (date < today.addYears(-1))
            result << tr("The date, %1, is more than a year ago.").arg(date.toString(DateEdit::format()));
        else if (date > today.addMonths(3))
            result << tr("The date, %1, is more than three months ahead.").arg(date.toString(DateEdit::format()));
    }
    // The other sides of transfers the write changes: a reconciled one, one
    // moved to another account, or one deleted. A memo is this side's own.
    if (item)
        result << partnerWarnings(draft, *item);
    // A check number: digits only. Words such as ATM or EFT repeat.
    const QString num = draft.num.trimmed();
    static const QRegularExpression digits(QStringLiteral("^[0-9]+$"));
    if (digits.match(num).hasMatch() && (!item || item->num != draft.num)) {
        auto query = ledger_->database().prepare(
            "SELECT count(*) FROM txn WHERE account_id = ?1 AND num = ?2 AND id <> ?3");
        query.bind(1, static_cast<std::int64_t>(account_))
            .bind(2, num.toStdString())
            .bind(3, static_cast<std::int64_t>(item ? item->txn : 0));
        if (query.step() && query.integer(0) > 0)
            result << tr("Check number %1 is already used in this account.").arg(num);
    }
    return result;
}

qint64 RegisterModel::record()
{
    if (!draft_ || !ledger_)
        return 0;
    const Draft draft = *draft_;
    const bool blank = isBlank(draft.row);
    if (blank && draft.num.isEmpty() && draft.payee.isEmpty() && draft.category.isEmpty() && draft.memo.isEmpty()
        && draft.cents == 0 && (!draft.lines || draft.lines->empty())) {
        discard(); // Nothing was typed.
        return 0;
    }
    core::Entry entry;
    entry.account = account_;
    entry.date = draft.date.toStdString();
    entry.num = draft.num.toStdString();
    entry.payee = draft.payee.toStdString();
    const Row* item = blank ? nullptr : &line(draft.row);
    entry.id = item ? item->txn : 0;
    // The memo goes back where it came from: a simple transaction's line, or
    // the transaction itself.
    const bool onLine = item && item->memoOnLine;
    entry.memo = (onLine ? item->txnMemo : draft.memo).toStdString();
    const bool fixed = item && std::any_of(item->parts.begin(), item->parts.end(),
                                           [](const Part& p) { return p.partnerFixed; });
    if (draft.lines) {
        // Every line, from the Split window; the memo is the transaction's.
        entry.memo = draft.memo.toStdString();
        std::vector<core::EntryLine> lines;
        for (const SplitLine& each : *draft.lines) {
            core::EntryLine part;
            part.id = each.split;
            part.amount = each.cents;
            part.memo = each.memo.toStdString();
            resolve(each.category, part);
            lines.push_back(part);
        }
        if (lines.empty())
            throw std::runtime_error(tr("A transaction needs at least one line.").toStdString());
        if (draft.divide) {
            core::Money total;
            for (const SplitLine& each : *draft.lines)
                total += core::Money::fromCents(each.cents);
            if (total.cents() != draft.cents)
                throw Undivided();
        }
        entry.lines = lines;
    } else if (blank || (!item->isSplit() && !item->invest && !fixed)) {
        core::EntryLine part;
        part.amount = draft.cents;
        part.memo = onLine ? draft.memo.toStdString() : (item ? item->parts.front().memo.toStdString() : std::string{});
        resolve(draft.category, part);
        entry.line = part;
    }
    const qint64 id = core::saveEntry(*ledger_, entry);
    lastDate_ = QDate::fromString(draft.date, Qt::ISODate);
    reload();
    return id;
}

RegisterModel::Undivided::Undivided()
    : std::runtime_error(tr("Divide the amount among the split's lines.").toStdString())
{
}

RegisterModel::UnknownCategory::UnknownCategory(const QString& name)
    : std::runtime_error(tr("There's no category named “%1”.").arg(name).toStdString()), path(name)
{
}

void RegisterModel::createCategory(const QString& path, bool income)
{
    if (!ledger_)
        return;
    core::createCategory(*ledger_, categoryPath(path).toStdString(), income ? "income" : "expense");
    // Only the names change: reloading the rows would reset the register
    // under the transaction being recorded, moving its current row.
    auto [names, ids] = categoriesOf(ledger_->database());
    categoryNames_ = std::move(names);
    categoryIds_ = std::move(ids);
}

void RegisterModel::discard()
{
    if (!draft_)
        return;
    const int row = draft_->row;
    draft_.reset();
    if (row < rowCount())
        emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
}

void RegisterModel::remove(int row)
{
    if (!ledger_ || row < 0 || row >= transactions())
        return;
    core::deleteEntry(*ledger_, line(row).txn);
    reload();
}

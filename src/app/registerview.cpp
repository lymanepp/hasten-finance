// SPDX-License-Identifier: GPL-3.0-or-later
#include "registerview.h"

#include "categoryfield.h"
#include "dateedit.h"
#include "registermodel.h"

#include <QAction>
#include <QActionGroup>
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QApplication>
#include <QCompleter>
#include <QHeaderView>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardItemModel>
#include <QStyle>
#include <QTimer>

#include <memory>

namespace {
// The columns that can be hidden, by the names kept in the settings.
const std::pair<int, const char*> kOptional[] = {
    {RegisterModel::Num, "Num"}, {RegisterModel::Memo, "Memo"},
    {RegisterModel::Cleared, "Clr"}, {RegisterModel::Balance, "Balance"}};

// Every column's name in the settings, for the widths the user sets.
const char* const kNames[RegisterModel::ColumnCount] = {"Date", "Num", "Payee", "Category", "Memo",
                                                         "Clr", "Payment", "Deposit", "Amount", "Balance"};

bool isAmount(int column)
{
    return column == RegisterModel::Payment || column == RegisterModel::Deposit || column == RegisterModel::Amount;
}
} // namespace

RegisterView::RegisterView(RegisterModel* model, QWidget* parent)
    : QTableView(parent), model_(model)
{
    setModel(model);
    delegate_ = new RegisterDelegate(model, this);
    setItemDelegate(delegate_);
    setSelectionBehavior(SelectRows);
    setSelectionMode(SingleSelection);
    setAlternatingRowColors(true);
    setShowGrid(false);
    setWordWrap(false); // One line a row; what doesn't fit ends in "…".
    // The current field is always ready to type into, as in Quicken.
    setEditTriggers(CurrentChanged | SelectedClicked | DoubleClicked | EditKeyPressed | AnyKeyPressed);
    verticalHeader()->hide();
    auto* header = horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(false);
    header->setTextElideMode(Qt::ElideRight); // A narrow column's title ends in "…".
    header->setMinimumSectionSize(fontMetrics().averageCharWidth() * 3);
    connect(header, &QHeaderView::sectionResized, this, [this](int column, int, int width) {
        if (laying_ || width == 0)
            return; // Laid out here, or hidden.
        rememberWidth(column, width);
        layoutColumns();
    });
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header, &QHeaderView::customContextMenuRequested, this, &RegisterView::chooseColumns);
    applyColumns();
}

void RegisterView::applyColumns()
{
    const QSettings settings;
    const auto hidden = settings.value(QStringLiteral("hiddenColumns")).toStringList();
    for (const auto& [column, name] : kOptional)
        setColumnHidden(column, hidden.contains(QLatin1String(name)));
    const bool one = settings.value(QStringLiteral("amountColumn"), false).toBool();
    setColumnHidden(RegisterModel::Payment, one);
    setColumnHidden(RegisterModel::Deposit, one);
    setColumnHidden(RegisterModel::Amount, !one);
    layoutColumns();
}

int RegisterView::naturalWidth(int column) const
{
    const QFontMetrics metrics = fontMetrics();
    const auto wide = [&](const QString& text) { return metrics.horizontalAdvance(text); };
    QString sample;
    switch (column) {
    case RegisterModel::Date: sample = QDate(2028, 12, 28).toString(DateEdit::format()); break;
    case RegisterModel::Num: sample = QStringLiteral("88888"); break;
    case RegisterModel::Payee: sample = QStringLiteral("Corner cafe & bak"); break; // Its least.
    case RegisterModel::Category: sample = QStringLiteral("Household:Groceries"); break;
    case RegisterModel::Memo: sample = QStringLiteral("Memo text"); break;           // Its least.
    case RegisterModel::Cleared: sample = QStringLiteral("R"); break;
    case RegisterModel::Balance: sample = QStringLiteral("-888,888.88"); break;
    default: sample = QStringLiteral("88,888.88"); break; // A payment shows without its sign.
    }
    const QString title = model_->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString();
    const int margin = metrics.averageCharWidth() + 2 * style()->pixelMetric(QStyle::PM_HeaderMargin, nullptr, this);
    return std::max(wide(sample), horizontalHeader()->fontMetrics().horizontalAdvance(title)) + margin;
}

void RegisterView::rememberWidth(int column, int width)
{
    QSettings settings;
    if (column == RegisterModel::Payee || column == RegisterModel::Memo) {
        // The share of the spare width Payee takes.
        int fixed = 0;
        for (int each = 0; each < RegisterModel::ColumnCount; ++each)
            if (each != RegisterModel::Payee && each != RegisterModel::Memo && !isColumnHidden(each))
                fixed += columnWidth(each);
        const int spare = viewport()->width() - fixed;
        if (spare <= 0 || isColumnHidden(RegisterModel::Memo))
            return;
        const double payee = column == RegisterModel::Payee ? width : spare - width;
        settings.setValue(QStringLiteral("payeeShare"), std::clamp(payee / spare, 0.15, 0.85));
        return;
    }
    auto widths = settings.value(QStringLiteral("columnWidths")).toMap();
    widths.insert(QLatin1String(kNames[column]), width);
    settings.setValue(QStringLiteral("columnWidths"), widths);
}

void RegisterView::layoutColumns()
{
    if (laying_)
        return;
    laying_ = true;
    const QSettings settings;
    const auto saved = settings.value(QStringLiteral("columnWidths")).toMap();
    int fixed = 0;
    for (int column = 0; column < RegisterModel::ColumnCount; ++column) {
        if (column == RegisterModel::Payee || column == RegisterModel::Memo || isColumnHidden(column))
            continue;
        const int width = saved.value(QLatin1String(kNames[column]), naturalWidth(column)).toInt();
        setColumnWidth(column, width);
        fixed += width;
    }
    int spare = viewport()->width() - fixed;
    const int leastPayee = naturalWidth(RegisterModel::Payee);
    const int leastMemo = isColumnHidden(RegisterModel::Memo) ? 0 : naturalWidth(RegisterModel::Memo);
    // Short of room, Category gives way first, down to a short name, unless
    // the user set its width.
    if (const int missing = leastPayee + leastMemo - spare;
        missing > 0 && !isColumnHidden(RegisterModel::Category) && !saved.contains(QLatin1String(kNames[RegisterModel::Category]))) {
        const int now = columnWidth(RegisterModel::Category);
        const int least = fontMetrics().horizontalAdvance(QStringLiteral("Groceries")) + fontMetrics().averageCharWidth();
        const int width = std::max(least, now - missing);
        setColumnWidth(RegisterModel::Category, width);
        spare += now - width;
    }
    if (isColumnHidden(RegisterModel::Memo)) {
        setColumnWidth(RegisterModel::Payee, std::max(leastPayee, spare));
    } else {
        const double share = std::clamp(settings.value(QStringLiteral("payeeShare"), 0.55).toDouble(), 0.15, 0.85);
        // Payee leaves Memo its least, where both fit.
        int payee = std::max(leastPayee, int(spare * share));
        if (spare >= leastPayee + leastMemo)
            payee = std::min(payee, spare - leastMemo);
        setColumnWidth(RegisterModel::Payee, payee);
        setColumnWidth(RegisterModel::Memo, std::max(leastMemo, spare - payee));
    }
    laying_ = false;
}

void RegisterView::resizeEvent(QResizeEvent* event)
{
    QTableView::resizeEvent(event);
    layoutColumns();
}

// Right-clicking the header: tick columns on or off, and choose one Amount
// column or Payment and Deposit.
void RegisterView::chooseColumns(const QPoint& at)
{
    std::unique_ptr<QMenu> menu(columnMenu());
    menu->exec(horizontalHeader()->viewport()->mapToGlobal(at));
}

QMenu* RegisterView::columnMenu()
{
    auto* chooser = new QMenu(this);
    QMenu& menu = *chooser;
    menu.setObjectName(QStringLiteral("columnChooser"));
    QSettings settings;
    const auto hidden = settings.value(QStringLiteral("hiddenColumns")).toStringList();
    for (const auto& [column, name] : kOptional) {
        auto* action = menu.addAction(model_->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString());
        action->setObjectName(QStringLiteral("column%1").arg(QLatin1String(name)));
        action->setCheckable(true);
        action->setChecked(!hidden.contains(QLatin1String(name)));
        connect(action, &QAction::toggled, this, [this, name](bool shown) {
            QSettings saved;
            auto list = saved.value(QStringLiteral("hiddenColumns")).toStringList();
            list.removeAll(QLatin1String(name));
            if (!shown)
                list << QLatin1String(name);
            saved.setValue(QStringLiteral("hiddenColumns"), list);
            applyColumns();
        });
    }
    menu.addSeparator();
    auto* group = new QActionGroup(&menu);
    const bool one = settings.value(QStringLiteral("amountColumn"), false).toBool();
    for (bool single : {false, true}) {
        auto* action = menu.addAction(single ? tr("One Amount column") : tr("Payment and Deposit"));
        action->setObjectName(single ? QStringLiteral("oneAmountColumn") : QStringLiteral("paymentDeposit"));
        action->setCheckable(true);
        action->setChecked(single == one);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, single] {
            QSettings().setValue(QStringLiteral("amountColumn"), single);
            applyColumns();
        });
    }
    menu.addSeparator();
    auto* reset = menu.addAction(tr("Reset Column Widths"));
    reset->setObjectName(QStringLiteral("resetWidths"));
    connect(reset, &QAction::triggered, this, [this] {
        QSettings saved;
        saved.remove(QStringLiteral("columnWidths"));
        saved.remove(QStringLiteral("payeeShare"));
        layoutColumns();
    });
    return chooser;
}

bool RegisterView::opensSplits(const QModelIndex& index) const
{
    if (!index.isValid() || model_->isBlank(index.row()))
        return false;
    const int column = index.column();
    return model_->line(index.row()).isSplit() && (column == RegisterModel::Category || isAmount(column));
}

// The next editable, visible field of the same row, wrapping around; the
// field itself if there's no other.
int RegisterView::nextField(int row, int column, int step) const
{
    const int count = RegisterModel::ColumnCount;
    for (int i = 1; i < count; ++i) {
        const int next = ((column + step * i) % count + count) % count;
        if (!isColumnHidden(next) && (model_->flags(model_->index(row, next)) & Qt::ItemIsEditable))
            return next;
    }
    return column;
}

bool RegisterView::record()
{
    const int row = model_->draftRow();
    if (row < 0) {
        rejected_.reset();
        return true;
    }
    if (rejected_) {
        QApplication::beep();
        reopenRejected();
        return false;
    }
    if (const QStringList warnings = model_->warnings(); !warnings.isEmpty()) {
        QMessageBox box(QMessageBox::Warning, tr("Record this transaction?"),
                        warnings.join(QStringLiteral("\n\n")) + QStringLiteral("\n\n") + tr("Record it anyway?"),
                        QMessageBox::Cancel, this);
        box.setObjectName(QStringLiteral("recordWarning"));
        auto* go = box.addButton(tr("&Record"), QMessageBox::AcceptRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() != go)
            return false; // The changes stay, to correct.
    }
    const bool added = model_->isBlank(row);
    const int column = currentIndex().isValid() ? currentIndex().column() : int(RegisterModel::Date);
    qint64 id = 0;
    try {
        // Each category that isn't one yet is offered in turn: a split's
        // lines can name several. Each is offered once; one still unknown
        // after it's created is an error, not another offer.
        QStringList offered;
        for (;;) try {
            id = model_->record();
            break;
        } catch (const RegisterModel::UnknownCategory& unknown) {
            if (offered.contains(unknown.path, Qt::CaseInsensitive))
                throw;
            offered << unknown.path;
            // Offer to create it, as income or an expense by which way the
            // money on its line goes: in a paycheck's split, withholding is
            // an expense though the paycheck is a deposit.
            const bool income = model_->draftIsIncome(unknown.path);
            QMessageBox box(QMessageBox::Question, tr("New category"),
                            income ? tr("“%1” isn't a category yet. Create it as an income category?").arg(unknown.path)
                                   : tr("“%1” isn't a category yet. Create it as an expense category?").arg(unknown.path),
                            QMessageBox::Yes | QMessageBox::Cancel, this);
            box.setObjectName(QStringLiteral("newCategory"));
            box.button(QMessageBox::Yes)->setText(tr("&Create"));
            if (box.exec() != QMessageBox::Yes)
                return false;
            model_->createCategory(unknown.path, income);
        }
    } catch (const RegisterModel::Undivided&) {
        // A payee's split lines, without amounts: divide the amount typed
        // among them in the Split window, then record.
        emit splitsRequested(row);
        return false;
    } catch (const std::exception& error) {
        QMessageBox::warning(this, tr("Can't record this transaction"), QString::fromUtf8(error.what()));
        return false;
    }
    // A new transaction leaves the blank row ready for the next; a changed
    // one stays current, wherever its date has moved it.
    const int at = added || id == 0 ? model_->transactions() : model_->findTransaction(id);
    if (at >= 0) {
        setCurrentIndex(model_->index(at, added ? int(RegisterModel::Date) : column));
        scrollTo(currentIndex());
    }
    if (id)
        emit recorded();
    return true;
}

bool RegisterView::settle()
{
    // What's being typed in the open field counts, even before it's become
    // a change to the row: commit it first, so it's asked about, not lost.
    // That checks it again too: a value corrected since it was refused
    // becomes a change.
    QWidget* open = state() == EditingState ? delegate_->editor() : nullptr;
    if (open)
        commitData(open);
    const int row = model_->draftRow();
    if (row < 0) {
        // Nothing changed but a field that still isn't valid: correct it,
        // or discard it.
        auto* line = qobject_cast<QLineEdit*>(open);
        if (!line || !line->property("rejected").toBool())
            return true;
        // The field closes when the box takes the focus, so keep its text,
        // and on Cancel open it again with that text, to correct.
        const QString text = line->text();
        const QModelIndex at = currentIndex();
        QTableView::closeEditor(line, QAbstractItemDelegate::NoHint);
        QMessageBox box(QMessageBox::Question, tr("Unrecorded changes"),
                        text.trimmed().isEmpty() ? tr("This field can't be left empty. Correct it, or discard the change.")
                                                 : tr("“%1” isn't valid there. Correct it, or discard it.").arg(text),
                        QMessageBox::Discard | QMessageBox::Cancel, this);
        box.setObjectName(QStringLiteral("unrecorded"));
        box.setDefaultButton(QMessageBox::Cancel);
        if (box.exec() == QMessageBox::Discard) {
            rejected_.reset();
            return true;
        }
        setCurrentIndex(at);
        if (!indexWidget(at))
            QTableView::edit(at, EditKeyPressed, nullptr);
        if (auto* again = qobject_cast<QLineEdit*>(indexWidget(at))) {
            again->setText(text);
            again->selectAll();
            again->setProperty("rejected", true);
            again->setFocus();
        }
        return false;
    }
    if (auto* editor = QApplication::focusWidget(); state() == EditingState && editor) {
        // Keep what's being typed in the open field.
        commitData(editor);
        closeEditor(editor, QAbstractItemDelegate::NoHint);
    }
    // A field that refused what was typed can't be recorded: correct it, or
    // discard the changes.
    QMessageBox box(QMessageBox::Question, tr("Unrecorded changes"),
                    rejected_ ? tr("This transaction has changes that haven't been recorded, and “%1” isn't valid "
                                   "there. Correct it, or discard the changes.").arg(rejected_->text)
                              : tr("This transaction has changes that haven't been recorded."),
                    rejected_ ? QMessageBox::Discard | QMessageBox::Cancel
                              : QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
    box.setObjectName(QStringLiteral("unrecorded"));
    if (!rejected_) {
        box.setDefaultButton(QMessageBox::Save);
        box.button(QMessageBox::Save)->setText(tr("&Record"));
    } else {
        box.setDefaultButton(QMessageBox::Cancel);
    }
    const int answer = box.exec();
    settling_ = true;
    bool settled = false;
    if (answer == QMessageBox::Save) {
        settled = record();
    } else if (answer == QMessageBox::Discard) {
        rejected_.reset();
        model_->discard();
        settled = true;
    }
    if (!settled) {
        setCurrentIndex(model_->index(model_->draftRow(), std::max(currentIndex().column(), 0)));
        reopenRejected();
    }
    settling_ = false;
    return settled;
}

// Back to the field that refused what was typed, with that text, to correct.
void RegisterView::reopenRejected()
{
    if (!rejected_ || model_->draftRow() < 0)
        return;
    const auto rejected = *rejected_;
    const QModelIndex index = model_->index(model_->draftRow(), rejected.column);
    if (state() == EditingState)
        if (auto* open = indexWidget(currentIndex()); open && currentIndex() != index)
            QTableView::closeEditor(open, QAbstractItemDelegate::NoHint);
    setCurrentIndex(index);
    if (!indexWidget(index))
        QTableView::edit(index, EditKeyPressed, nullptr);
    if (auto* line = qobject_cast<QLineEdit*>(indexWidget(index))) {
        line->setText(rejected.text);
        line->selectAll();
        line->setProperty("rejected", true);
        line->setFocus();
    }
}

void RegisterView::leaveRow(qint64 target, int column)
{
    if (model_->draftRow() < 0 || currentIndex().row() == model_->draftRow())
        return;
    if (!settle())
        return;
    // Recording reloads the register, so find the row moved to again.
    const int row = target < 0 ? model_->transactions() : model_->findTransaction(target);
    if (row >= 0)
        setCurrentIndex(model_->index(row, column));
    if (state() != EditingState && hasFocus())
        QTableView::edit(currentIndex(), CurrentChanged, nullptr);
}

void RegisterView::currentChanged(const QModelIndex& current, const QModelIndex& previous)
{
    QTableView::currentChanged(current, previous);
    const int draft = model_->draftRow();
    if (settling_ || draft < 0 || !current.isValid() || current.row() == draft)
        return;
    // Asked once the move has finished, not in the middle of it.
    const qint64 target = model_->isBlank(current.row()) ? -1 : model_->line(current.row()).txn;
    const int column = current.column();
    QTimer::singleShot(0, this, [this, target, column] { leaveRow(target, column); });
}

void RegisterView::commitField()
{
    if (state() == EditingState && delegate_->editor()) {
        commitData(delegate_->editor());
        closeEditor(delegate_->editor(), QAbstractItemDelegate::NoHint);
    }
}

void RegisterView::newTransaction()
{
    if (!model_->rowCount() || !settle())
        return;
    const QModelIndex blank = model_->index(model_->transactions(), RegisterModel::Date);
    setCurrentIndex(blank);
    scrollTo(blank);
    setFocus();
    QTableView::edit(blank);
}

void RegisterView::deleteCurrent()
{
    const int row = currentIndex().row();
    if (row < 0)
        return;
    if (model_->isBlank(row)) {
        model_->discard();
        return;
    }
    if (model_->draftRow() >= 0 && model_->draftRow() != row && !settle())
        return;
    const auto& line = model_->line(row);
    const auto answer = QMessageBox::question(
        this, tr("Delete transaction"),
        (line.cleared == 2 ? tr("This transaction has been reconciled: deleting it can make the statement it was "
                                "reconciled against no longer add up.\n\n")
                           : QString())
            + tr("Delete this transaction?\n\n%1   %2   %3").arg(RegisterModel::shownDate(line.date), line.payee, line.amount),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return;
    const int column = currentIndex().column();
    try {
        model_->remove(row);
    } catch (const std::exception& error) {
        QMessageBox::warning(this, tr("Can't delete this transaction"), QString::fromUtf8(error.what()));
        return;
    }
    // The row that took its place: the next transaction, or the blank row.
    setCurrentIndex(model_->index(std::min(row, model_->rowCount() - 1), column));
    emit recorded();
}

void RegisterView::keyPressEvent(QKeyEvent* event)
{
    const int key = event->key();
    const QModelIndex current = currentIndex();
    if (state() != EditingState && event->modifiers() == Qt::NoModifier) {
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            if (model_->draftRow() >= 0 && current.row() == model_->draftRow())
                record();
            else if (opensSplits(current))
                emit splitsRequested(current.row());
            else if (current.flags() & Qt::ItemIsEditable)
                QTableView::edit(current);
            return;
        }
    }
    // Escape abandons the changes, even when it reaches the table rather
    // than the open field (as when Wayland hands back the focus late).
    if (key == Qt::Key_Escape && event->modifiers() == Qt::NoModifier && model_->draftRow() >= 0) {
        discardDraft();
        return;
    }
    QTableView::keyPressEvent(event);
}

void RegisterView::discardDraft()
{
    if (state() == EditingState && delegate_->editor())
        QTableView::closeEditor(delegate_->editor(), QAbstractItemDelegate::NoHint);
    rejected_.reset();
    model_->discard();
    // The field opens again on the row, as it was.
    if (currentIndex().isValid() && hasFocus())
        QTableView::edit(currentIndex(), EditKeyPressed, nullptr);
}

bool RegisterView::edit(const QModelIndex& index, EditTrigger trigger, QEvent* event)
{
    if (trigger == DoubleClicked && opensSplits(index)) {
        emit splitsRequested(index.row());
        return false;
    }
    // Moving the current row from elsewhere, such as the find bar, leaves
    // the focus there; the field opens when the register gets it.
    if (trigger == CurrentChanged && !hasFocus() && !isAncestorOf(QApplication::focusWidget()))
        return false;
    return QTableView::edit(index, trigger, event);
}

void RegisterView::focusInEvent(QFocusEvent* event)
{
    QTableView::focusInEvent(event);
    // The keyboard belongs in the open field. (After a message box, Wayland
    // can hand the focus back to the table instead.)
    if (state() == EditingState && delegate_->editor())
        delegate_->editor()->setFocus();
    else if (currentIndex().isValid())
        QTableView::edit(currentIndex(), CurrentChanged, nullptr);
}

bool RegisterView::isOpen(QWidget* editor) const
{
    if (!editor || state() != EditingState)
        return false;
    const QModelIndex at = model_->index(editor->property("registerRow").toInt(), editor->property("registerColumn").toInt());
    return at.isValid() && indexWidget(at) == editor;
}

void RegisterView::commitData(QWidget* editor)
{
    // A field already closed has nothing more to give.
    if (isOpen(editor))
        QTableView::commitData(editor);
}

void RegisterView::closeEditor(QWidget* editor, QAbstractItemDelegate::EndEditHint hint)
{
    // Closed already: its late Enter mustn't record, or close it again.
    if (!isOpen(editor))
        return;
    const QModelIndex current = currentIndex();
    // Only the changed row's own field records or abandons it: returning to
    // that row closes the field opened on another one the same way.
    const bool onDraft = current.isValid() && current.row() == model_->draftRow()
        && editor && editor->property("registerRow").toInt() == model_->draftRow();
    // A field that refused what was typed stays open with it, to correct,
    // unless the changes are abandoned. Leaving it another way keeps the
    // text, so the transaction can't be recorded until it's corrected.
    const bool refused = editor && editor->property("rejected").toBool();
    if (editor && hint != QAbstractItemDelegate::RevertModelCache) {
        const int column = editor->property("registerColumn").toInt();
        if (refused) {
            if (hint == QAbstractItemDelegate::SubmitModelCache || hint == QAbstractItemDelegate::EditNextItem
                || hint == QAbstractItemDelegate::EditPreviousItem)
                return;
            if (auto* line = qobject_cast<QLineEdit*>(editor); line && model_->draftRow() >= 0
                && editor->property("registerRow").toInt() == model_->draftRow())
                rejected_ = Rejected{column, line->text()};
        } else if (rejected_ && rejected_->column == column) {
            rejected_.reset();
        }
    }
    switch (hint) {
    case QAbstractItemDelegate::EditNextItem:
    case QAbstractItemDelegate::EditPreviousItem: {
        // Tab stays within the transaction.
        QTableView::closeEditor(editor, QAbstractItemDelegate::NoHint);
        const int column = nextField(current.row(), current.column(),
                                     hint == QAbstractItemDelegate::EditNextItem ? 1 : -1);
        const QModelIndex next = current.siblingAtColumn(column);
        setCurrentIndex(next);
        QTableView::edit(next, EditKeyPressed, nullptr);
        return;
    }
    case QAbstractItemDelegate::SubmitModelCache:
        QTableView::closeEditor(editor, QAbstractItemDelegate::NoHint);
        // Enter, still on the row: record it. (Moving to another row closes
        // the editor the same way; the move asks instead.)
        if (onDraft)
            record();
        return;
    case QAbstractItemDelegate::RevertModelCache:
        // Escape abandons the transaction's changes, not just the field's.
        QTableView::closeEditor(editor, QAbstractItemDelegate::NoHint);
        if (onDraft || refused)
            rejected_.reset();
        if (onDraft)
            model_->discard();
        return;
    default:
        QTableView::closeEditor(editor, hint);
    }
}

RegisterDelegate::RegisterDelegate(RegisterModel* model, QObject* parent)
    : QStyledItemDelegate(parent), model_(model)
{
}

QWidget* RegisterDelegate::createEditor(QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    QWidget* editor = makeEditor(parent, option, index);
    editor->setProperty("registerRow", index.row()); // Editors close when the rows reload.
    editor->setProperty("registerColumn", index.column());
    return editor;
}

QWidget* RegisterDelegate::makeEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex& index) const
{
    const int column = index.column();
    if (column == RegisterModel::Date) {
        auto* edit = new DateEdit(parent);
        edit->setFrame(false);
        edit->installEventFilter(const_cast<RegisterDelegate*>(this));
        editor_ = edit;
        return edit;
    }
    auto* keys = const_cast<RegisterDelegate*>(this);
    QLineEdit* edit = nullptr;
    if (column == RegisterModel::Category) {
        edit = makeCategoryField(parent, *model_, keys);
    } else if (column == RegisterModel::Payee) {
        edit = makePayeeField(parent, *model_, keys);
    } else {
        edit = new QLineEdit(parent);
        edit->installEventFilter(keys);
    }
    edit->setFrame(false);
    if (isAmount(column))
        edit->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    editor_ = edit;
    return edit;
}

bool RegisterDelegate::eventFilter(QObject* object, QEvent* event)
{
    // A field is always open in the register, so some keys go past it to
    // the window: Ctrl+A to the account list (a field's text is selected
    // when it opens), and with Quicken's keys Ctrl+X to the transfer, as in
    // Quicken, rather than cutting text.
    if (event->type() == QEvent::ShortcutOverride) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->modifiers() == Qt::ControlModifier
            && (key->key() == Qt::Key_A
                || (key->key() == Qt::Key_X && !QSettings().value(QStringLiteral("windowsKeys"), true).toBool())))
            return true; // Not taken by the field, so the shortcut runs.
        // Undo and Redo take back the field's typing first, then go to the
        // window's, which works on recorded changes.
        if (auto* line = qobject_cast<QLineEdit*>(object)) {
            const auto chord = key->keyCombination();
            if (chord == QKeyCombination(Qt::ControlModifier, Qt::Key_Z))
                return !line->isUndoAvailable();
            if (chord == QKeyCombination(Qt::ControlModifier, Qt::Key_Y)
                || chord == QKeyCombination(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_Z))
                return !line->isRedoAvailable();
        }
    }
    // In the category, ":" accepts the completed name, as in Quicken. The
    // list of matches gets only that; the field gets the delegate's own
    // handling of Tab, Enter and Escape.
    if (categoryKey(object, event))
        return true;
    if (isCategoryList(object)) {
        // Tab and Enter take the item and then do what they do in the field:
        // move to the next field that can be changed, or record. (The list
        // would hand them to the field past this filter, and the table
        // would then move to the next column, whether it can be changed or
        // not.)
        if (event->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent*>(event)->key();
            auto* list = qobject_cast<QAbstractItemView*>(object);
            auto* edit = qobject_cast<QLineEdit*>(object->property("categoryField").value<QObject*>());
            if (list && edit
                && (key == Qt::Key_Tab || key == Qt::Key_Backtab || key == Qt::Key_Return || key == Qt::Key_Enter)) {
                if (list->currentIndex().isValid())
                    edit->setText(list->currentIndex().data().toString());
                list->hide();
                return QStyledItemDelegate::eventFilter(edit, event);
            }
        }
        return false;
    }
    return QStyledItemDelegate::eventFilter(object, event);
}

void RegisterDelegate::setEditorData(QWidget* editor, const QModelIndex& index) const
{
    const QVariant value = index.data(Qt::EditRole);
    if (auto* date = qobject_cast<DateEdit*>(editor))
        date->setDate(value.toDate());
    else if (auto* line = qobject_cast<QLineEdit*>(editor))
        line->setText(value.toString());
}

void RegisterDelegate::setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const
{
    if (auto* date = qobject_cast<DateEdit*>(editor)) {
        // Text that isn't a date leaves the date as it was.
        const bool valid = date->date().isValid();
        if (valid && date->date() != index.data(Qt::EditRole).toDate())
            model->setData(index, date->date());
        editor->setProperty("rejected", !valid);
        if (!valid)
            QApplication::beep();
    } else if (auto* line = qobject_cast<QLineEdit*>(editor)) {
        // So does an amount that isn't one.
        const bool valid = index.data(Qt::EditRole).toString() == line->text() || model->setData(index, line->text());
        editor->setProperty("rejected", !valid);
        if (!valid)
            QApplication::beep();
    }
}

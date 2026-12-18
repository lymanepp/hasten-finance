// SPDX-License-Identifier: GPL-3.0-or-later
#include "registerview.h"

#include "dateedit.h"
#include "registermodel.h"

#include <QAction>
#include <QActionGroup>
#include <QAbstractButton>
#include <QApplication>
#include <QCompleter>
#include <QHeaderView>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QSettings>
#include <QStandardItemModel>
#include <QTimer>

#include <memory>

namespace {
// The columns that can be hidden, by the names kept in the settings.
const std::pair<int, const char*> kOptional[] = {
    {RegisterModel::Num, "Num"}, {RegisterModel::Memo, "Memo"},
    {RegisterModel::Cleared, "Clr"}, {RegisterModel::Balance, "Balance"}};

// Shows what starts with the text typed, if anything does.
void showMatches(QCompleter* matches, const QString& typed)
{
    matches->setCompletionPrefix(typed);
    if (typed.isEmpty() || matches->completionCount() == 0)
        matches->popup()->hide();
    else
        matches->complete();
}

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
    // The current field is always ready to type into, as in Quicken.
    setEditTriggers(CurrentChanged | SelectedClicked | DoubleClicked | EditKeyPressed | AnyKeyPressed);
    verticalHeader()->hide();
    auto* header = horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setSectionResizeMode(RegisterModel::Payee, QHeaderView::Stretch);
    const std::pair<int, int> widths[] = {
        {RegisterModel::Date, 100}, {RegisterModel::Num, 60}, {RegisterModel::Category, 190},
        {RegisterModel::Memo, 170}, {RegisterModel::Cleared, 36}, {RegisterModel::Payment, 100},
        {RegisterModel::Deposit, 100}, {RegisterModel::Amount, 110}, {RegisterModel::Balance, 120}};
    for (const auto& [column, width] : widths)
        setColumnWidth(column, width);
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
    const bool added = model_->isBlank(row);
    const int column = currentIndex().isValid() ? currentIndex().column() : int(RegisterModel::Date);
    qint64 id = 0;
    try {
        try {
            id = model_->record();
        } catch (const RegisterModel::UnknownCategory& unknown) {
            // Offer to create it, as income or an expense by which way the
            // money goes.
            const bool income = model_->draftIsIncome();
            QMessageBox box(QMessageBox::Question, tr("New category"),
                            income ? tr("“%1” isn't a category yet. Create it as an income category?").arg(unknown.path)
                                   : tr("“%1” isn't a category yet. Create it as an expense category?").arg(unknown.path),
                            QMessageBox::Yes | QMessageBox::Cancel, this);
            box.setObjectName(QStringLiteral("newCategory"));
            box.button(QMessageBox::Yes)->setText(tr("&Create"));
            if (box.exec() != QMessageBox::Yes)
                return false;
            model_->createCategory(unknown.path, income);
            id = model_->record();
        }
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
    const int row = model_->draftRow();
    if (row < 0)
        return true;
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
        tr("Delete this transaction?\n\n%1   %2   %3").arg(line.date, line.payee, line.amount),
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
        if (state() == EditingState && delegate_->editor())
            QTableView::closeEditor(delegate_->editor(), QAbstractItemDelegate::NoHint);
        model_->discard();
        return;
    }
    QTableView::keyPressEvent(event);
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

void RegisterView::closeEditor(QWidget* editor, QAbstractItemDelegate::EndEditHint hint)
{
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
    auto* edit = new QLineEdit(parent);
    edit->installEventFilter(const_cast<RegisterDelegate*>(this));
    edit->setFrame(false);
    if (isAmount(column))
        edit->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    editor_ = edit;
    if (column == RegisterModel::Category) {
        // Categories, then accounts for transfers, which match typed with or
        // without the bracket and are shown as "[Card]".
        auto* choices = new QStandardItemModel(edit);
        const auto add = [choices](const QString& shown, const QString& typed) {
            auto* item = new QStandardItem(shown);
            item->setData(typed, Qt::UserRole); // What's matched; an item's edit text is its display text.
            choices->appendRow(item);
        };
        for (const QString& path : model_->categories())
            add(path, path);
        for (const QString& name : model_->transferAccounts())
            add(QLatin1Char('[') + name + QLatin1Char(']'), name);
        for (const QString& name : model_->transferAccounts())
            add(QLatin1Char('[') + name + QLatin1Char(']'), QLatin1Char('[') + name + QLatin1Char(']'));
        // The fill as you type, and a short list of what matches.
        auto* completer = new QCompleter(choices, edit);
        completer->setCompletionRole(Qt::UserRole);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setCompletionMode(QCompleter::InlineCompletion);
        edit->setCompleter(completer);
        auto* matches = new QCompleter(choices, edit);
        matches->setObjectName(QStringLiteral("matches"));
        matches->setCompletionRole(Qt::UserRole);
        matches->setCaseSensitivity(Qt::CaseInsensitive);
        matches->setCompletionMode(QCompleter::PopupCompletion);
        matches->setMaxVisibleItems(10);
        matches->setWidget(edit);
        matches->popup()->setProperty("categoryField", QVariant::fromValue<QObject*>(edit));
        matches->popup()->installEventFilter(const_cast<RegisterDelegate*>(this));
        // Moving through the list puts the item in the field; it's spelled
        // as listed when the field closes.
        connect(matches, qOverload<const QString&>(&QCompleter::highlighted), edit, &QLineEdit::setText);
        connect(matches, qOverload<const QString&>(&QCompleter::activated), edit, &QLineEdit::setText);
        connect(edit, &QLineEdit::textEdited, matches, [matches](const QString& typed) { showMatches(matches, typed); });
    }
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
    }
    // In the category, ":" accepts the completed name, as in Quicken:
    // "Char" showing "Charity" becomes "Charity:", so C, h, a, r, :, C, a
    // reaches "Charity:Cash Contrib". While the list of matches is open it
    // gets the keys first, and passes them on past this filter, so it's
    // watched too.
    if (event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        auto* edit = qobject_cast<QLineEdit*>(object);
        if (!edit)
            edit = qobject_cast<QLineEdit*>(object->property("categoryField").value<QObject*>());
        if (key->text() == QStringLiteral(":") && edit && edit->completer() && edit->hasSelectedText()
            && edit->selectionEnd() == edit->text().size()) {
            const QString full = edit->text();
            const qsizetype end = full.indexOf(QLatin1Char(':'), edit->selectionStart());
            edit->setText((end < 0 ? full : full.left(end)) + QLatin1Char(':'));
            if (auto* matches = edit->findChild<QCompleter*>(QStringLiteral("matches")))
                showMatches(matches, edit->text());
            return true;
        }
    }
    // The list of matches gets only that; the field gets the delegate's own
    // handling of Tab, Enter and Escape.
    if (object->property("categoryField").isValid())
        return false;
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

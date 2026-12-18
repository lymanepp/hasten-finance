// SPDX-License-Identifier: GPL-3.0-or-later
#include "splitdialog.h"

#include "categoryfield.h"

#include "core/money.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <stdexcept>

#include <QAction>
#include <QApplication>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
enum Column { CategoryColumn, MemoColumn, AmountColumn };

// The fields of an editable Split window: the register's category field,
// and plain text for the memo and amount. Enter accepts the window and
// Escape cancels it, as in Quicken, from any field.
class LineDelegate final : public QStyledItemDelegate {
public:
    struct Keys {
        std::function<void()> enter, escape, remove, follow;
    };
    LineDelegate(const RegisterModel& model, Keys keys, QObject* parent)
        : QStyledItemDelegate(parent), model_(model), keys_(std::move(keys))
    {
    }

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex& index) const override
    {
        auto* keys = const_cast<LineDelegate*>(this);
        QLineEdit* edit = nullptr;
        if (index.column() == CategoryColumn) {
            edit = makeCategoryField(parent, model_, keys);
        } else {
            edit = new QLineEdit(parent);
            edit->installEventFilter(keys);
        }
        edit->setFrame(false);
        if (index.column() == AmountColumn)
            edit->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        return edit;
    }

    void setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const override
    {
        // A category as the lists spell it, or as typed if it's new.
        auto* edit = qobject_cast<QLineEdit*>(editor);
        if (!edit)
            return;
        const QString text = index.column() == CategoryColumn ? model_.canonicalCategory(edit->text()) : edit->text().trimmed();
        if (text != index.data(Qt::EditRole).toString())
            model->setData(index, text);
    }

protected:
    bool eventFilter(QObject* object, QEvent* event) override
    {
        if (categoryKey(object, event))
            return true;
        if (isCategoryList(object))
            return false;
        if (event->type() == QEvent::ShortcutOverride) {
            // With Quicken's keys, Ctrl+X goes to the transfer rather than
            // cutting text, as in the register.
            auto* key = static_cast<QKeyEvent*>(event);
            if (key->modifiers() == Qt::ControlModifier && key->key() == Qt::Key_X
                && !QSettings().value(QStringLiteral("windowsKeys"), true).toBool())
                return true;
        }
        if (event->type() == QEvent::KeyPress) {
            // Taken here, in the field, as well as by the window's shortcuts:
            // a field can have the keys before the window is active.
            auto* key = static_cast<QKeyEvent*>(event);
            if (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::KeypadModifier) {
                if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
                    auto* editor = qobject_cast<QWidget*>(object);
                    emit commitData(editor);
                    keys_.enter();
                    return true;
                }
                if (key->key() == Qt::Key_Escape) {
                    keys_.escape();
                    return true;
                }
            }
            if (key->modifiers() == Qt::ControlModifier && key->key() == Qt::Key_D) {
                keys_.remove();
                return true;
            }
            const bool quickenKeys = !QSettings().value(QStringLiteral("windowsKeys"), true).toBool();
            if (key->key() == Qt::Key_X
                && (key->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier)
                    || (quickenKeys && key->modifiers() == Qt::ControlModifier))) {
                keys_.follow();
                return true;
            }
        }
        return QStyledItemDelegate::eventFilter(object, event);
    }

private:
    const RegisterModel& model_;
    Keys keys_;
};
} // namespace

SplitDialog::SplitDialog(const RegisterModel::Row& row, int selected, QWidget* parent)
    : QDialog(parent)
{
    for (const auto& part : row.parts) {
        original_.push_back({part.split, part.category, part.memo, part.cents, part.partnerFixed,
                             part.transfer && part.unpaired});
        if (part.destination)
            destinations_[part.split] = part.destination;
    }
    rows_ = original_;
    build(tr("Split: %1, %2").arg(row.payee.isEmpty() ? tr("(no payee)") : row.payee, row.date), row.cents > 0);

    // Enter or Ctrl+X on a transfer line follows it, as in the register.
    // Enter is taken in the list itself, ahead of the window's Close.
    table_->installEventFilter(this);
    auto* follow = new QAction(this);
    follow->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_X), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_X)});
    follow->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(follow, &QAction::triggered, this, &SplitDialog::choose);
    addAction(follow);
    connect(table_, &QTableWidget::cellDoubleClicked, this, &SplitDialog::choose);

    table_->setCurrentCell(std::clamp(selected, 0, std::max(table_->rowCount() - 1, 0)), 0);
    table_->setFocus();
    update();
}

SplitDialog::SplitDialog(const RegisterModel& model, int row, int selected, QWidget* parent)
    : QDialog(parent), model_(&model), editing_(true)
{
    original_ = model.splitLines(row);
    rows_ = original_;
    // Where each line's transfer goes, while it's as recorded.
    if (!model.isBlank(row)) {
        for (const auto& line : original_) {
            const auto& parts = model.line(row).parts;
            const auto part = std::find_if(parts.begin(), parts.end(), [&](const auto& p) {
                return line.split && p.split == line.split && p.category == line.category;
            });
            if (part != parts.end() && part->destination)
                destinations_[line.split] = part->destination;
        }
    }
    qint64 total = 0;
    for (const auto& line : original_)
        total = (core::Money::fromCents(total) + core::Money::fromCents(line.cents)).cents();
    // The amount to divide up: the register's. It's the lines' total, unless
    // a payee filled in lines without amounts and the amount was typed
    // there. With none yet, it follows the lines.
    amount_ = model.splitAmount(row);
    follows_ = amount_ == 0 && total == 0;
    const QString payee = model.index(row, RegisterModel::Payee).data().toString();
    const QString date = model.index(row, RegisterModel::Date).data().toString();
    build(tr("Split: %1, %2").arg(payee.isEmpty() ? tr("(no payee)") : payee, date), (amount_ ? amount_ : total) > 0);

    table_->setItemDelegate(new LineDelegate(model, {[this] { tryAccept(); }, [this] { reject(); },
                                                     [this] { deleteLine(); }, [this] { choose(); }}, table_));
    table_->setEditTriggers(QAbstractItemView::AllEditTriggers);
    table_->setTabKeyNavigation(true);
    addBlank();
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (filling_)
            return;
        if (item->row() == table_->rowCount() - 1 && !item->text().isEmpty())
            addBlank(); // Typing in the blank line adds another below it.
        update();
    });

    auto* remove = new QAction(this);
    remove->setObjectName(QStringLiteral("deleteLine"));
    remove->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_D));
    remove->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(remove, &QAction::triggered, this, &SplitDialog::deleteLine);
    addAction(remove);
    auto* follow = new QAction(this);
    follow->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_X), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_X)});
    follow->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(follow, &QAction::triggered, this, &SplitDialog::choose);
    addAction(follow);

    const int start = std::clamp(selected, 0, std::max(table_->rowCount() - 1, 0));
    table_->setCurrentCell(start, original_.empty() ? AmountColumn : CategoryColumn);
    table_->setFocus();
    update();
}

void SplitDialog::build(const QString& title, bool deposit)
{
    deposit_ = deposit;
    setObjectName(QStringLiteral("splitDialog"));
    setWindowTitle(title);
    resize(620, 340);
    auto* layout = new QVBoxLayout(this);

    table_ = new QTableWidget(0, 3, this);
    table_->setHorizontalHeaderLabels({tr("Category / Transfer"), tr("Memo"), tr("Amount")});
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(editing_ ? QAbstractItemView::SelectItems : QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setTabKeyNavigation(false);
    table_->verticalHeader()->hide();
    table_->setAlternatingRowColors(true); // Contrasting lines, as in the register.
    table_->horizontalHeader()->setSectionResizeMode(MemoColumn, QHeaderView::Stretch);
    table_->setColumnWidth(CategoryColumn, 200);
    for (int i = 0; i < static_cast<int>(original_.size()); ++i)
        fill(i, original_[static_cast<size_t>(i)]);
    layout->addWidget(table_);

    total_ = new QLabel(this);
    total_->setObjectName(QStringLiteral("total"));
    total_->setAlignment(Qt::AlignRight);
    layout->addWidget(total_);
    remainder_ = new QLabel(this);
    remainder_->setObjectName(QStringLiteral("remainder"));
    remainder_->setAlignment(Qt::AlignRight);
    remainder_->setVisible(editing_);
    layout->addWidget(remainder_);
    transaction_ = new QLabel(this);
    transaction_->setObjectName(QStringLiteral("transactionTotal"));
    transaction_->setAlignment(Qt::AlignRight);
    transaction_->setVisible(editing_);
    layout->addWidget(transaction_);
    problem_ = new QLabel(this);
    problem_->setObjectName(QStringLiteral("problem"));
    problem_->hide();
    layout->addWidget(problem_);

    auto* buttons = new QDialogButtonBox(editing_ ? QDialogButtonBox::Ok | QDialogButtonBox::Cancel
                                                  : QDialogButtonBox::Close, this);
    go_ = buttons->addButton(tr("&Go to Transfer"), QDialogButtonBox::ActionRole);
    go_->setAutoDefault(false);
    if (editing_) {
        adjust_ = buttons->addButton(tr("&Adjust"), QDialogButtonBox::ActionRole);
        adjust_->setObjectName(QStringLiteral("adjust"));
        adjust_->setAutoDefault(false);
        connect(adjust_, &QPushButton::clicked, this, [this] {
            if (const auto total = splitTotal()) {
                amount_ = *total;
                update();
            }
        });
    }
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &SplitDialog::tryAccept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(go_, &QPushButton::clicked, this, &SplitDialog::choose);
    connect(table_, &QTableWidget::currentCellChanged, this, &SplitDialog::update);
}

void SplitDialog::fill(int index, const RegisterModel::SplitLine& line)
{
    filling_ = true;
    if (index >= table_->rowCount())
        table_->insertRow(index);
    auto* category = new QTableWidgetItem(line.category);
    auto* memo = new QTableWidgetItem(line.memo);
    auto* amount = new QTableWidgetItem(shown(line.cents));
    amount->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    // A transfer whose other side is a split's line or an investment action
    // changes its category and amount there; an unpaired one keeps its amount.
    if (line.fixed)
        category->setFlags(category->flags() & ~Qt::ItemIsEditable);
    if (line.fixed || line.unpaired)
        amount->setFlags(amount->flags() & ~Qt::ItemIsEditable);
    table_->setItem(index, CategoryColumn, category);
    table_->setItem(index, MemoColumn, memo);
    table_->setItem(index, AmountColumn, amount);
    filling_ = false;
}

void SplitDialog::addBlank()
{
    filling_ = true;
    const int row = table_->rowCount();
    table_->insertRow(row);
    for (int column = 0; column < 3; ++column) {
        auto* item = new QTableWidgetItem;
        if (column == AmountColumn)
            item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        table_->setItem(row, column, item);
    }
    filling_ = false;
}

QString SplitDialog::shown(qint64 cents) const
{
    // Formatted, then turned around for a payment, so the smallest amount
    // there is never needs negating.
    QString text = QString::fromStdString(core::Money::fromCents(cents).toString());
    if (deposit_ || cents == 0)
        return text;
    return text.startsWith(u'-') ? text.mid(1) : QLatin1Char('-') + text;
}

std::optional<qint64> SplitDialog::typed(int index) const
{
    QString text = table_->item(index, AmountColumn)->text().trimmed();
    text.remove(QLatin1Char('$')).remove(QLatin1Char(' '));
    if (text.isEmpty())
        return 0;
    const auto money = core::Money::parse(text.toStdString());
    // The smallest amount there is has no opposite, so it can't be either way.
    if (!money || money->cents() == std::numeric_limits<qint64>::min())
        return std::nullopt;
    return deposit_ ? money->cents() : -money->cents();
}

const RegisterModel::SplitLine* SplitDialog::lineAt(int index) const
{
    return index >= 0 && index < static_cast<int>(rows_.size()) ? &rows_[static_cast<size_t>(index)] : nullptr;
}

qint64 SplitDialog::destination(int index) const
{
    const auto* line = lineAt(index);
    const auto found = line ? destinations_.find(line->split) : destinations_.end();
    return found == destinations_.end() ? 0 : found->second;
}

bool SplitDialog::changed() const
{
    if (!editing_)
        return false;
    // A line deleted or added, or any field changed, compared with the lines
    // as opened.
    // The field being typed in counts before it's committed: following a
    // transfer then would lose it.
    const QModelIndex current = table_->currentIndex();
    if (auto* field = qobject_cast<QLineEdit*>(table_->indexWidget(current))) {
        const auto* item = table_->item(current.row(), current.column());
        if (field->text() != (item ? item->text() : QString{}))
            return true;
    }
    const int lines = table_->rowCount() - 1; // Not the blank line.
    if (lines != static_cast<int>(original_.size()) || rows_.size() != original_.size())
        return true;
    for (int i = 0; i < lines; ++i) {
        const auto& line = original_[static_cast<size_t>(i)];
        if (rows_[static_cast<size_t>(i)].split != line.split || table_->item(i, CategoryColumn)->text() != line.category
            || table_->item(i, MemoColumn)->text() != line.memo || table_->item(i, AmountColumn)->text() != shown(line.cents))
            return true;
    }
    return false;
}

std::optional<qint64> SplitDialog::splitTotal() const
{
    core::Money total;
    for (int i = 0; i < table_->rowCount(); ++i) {
        const auto cents = editing_ ? typed(i) : std::optional<qint64>(original_[static_cast<size_t>(i)].cents);
        if (!cents)
            return std::nullopt;
        try {
            total += core::Money::fromCents(*cents);
        } catch (const std::overflow_error&) {
            return std::nullopt;
        }
    }
    return total.cents();
}

void SplitDialog::update()
{
    // The totals, by the way the transaction goes.
    const auto total = splitTotal();
    if (!editing_) {
        const QString amount = total ? shown(*total) : tr("?");
        total_->setText(deposit_ ? tr("Deposit total: %1").arg(amount) : tr("Payment total: %1").arg(amount));
    } else {
        if (follows_ && total)
            amount_ = *total;
        std::optional<qint64> remainder;
        if (total) {
            try {
                remainder = (core::Money::fromCents(amount_) - core::Money::fromCents(*total)).cents();
            } catch (const std::overflow_error&) {
            }
        }
        total_->setText(tr("Split total: %1").arg(total ? shown(*total) : tr("?")));
        remainder_->setText(tr("Remainder: %1").arg(remainder ? shown(*remainder) : tr("?")));
        transaction_->setText(tr("Transaction total: %1").arg(shown(amount_)));
        adjust_->setEnabled(total && remainder && *remainder != 0);
    }
    // Following a transfer leaves the window, so only while nothing's changed.
    go_->setEnabled(destination(table_->currentRow()) != 0 && !changed());
}

void SplitDialog::deleteLine()
{
    const int line = table_->currentRow();
    if (line < 0 || line == table_->rowCount() - 1)
        return; // The blank line.
    if (const auto* kept = lineAt(line); kept && kept->fixed) {
        // Its other side is a split's line or an investment action.
        QApplication::beep();
        problem_->setText(tr("The other side of this transfer is part of a split or an investment action. "
                             "Change it there."));
        problem_->show();
        return;
    }
    if (lineAt(line))
        rows_.erase(rows_.begin() + line);
    table_->removeRow(line);
    table_->setCurrentCell(std::min(line, table_->rowCount() - 1), CategoryColumn);
    update();
}

void SplitDialog::tryAccept()
{
    if (!editing_) {
        accept();
        return;
    }
    // A field still open keeps what's typed in it.
    if (auto* focus = qobject_cast<QLineEdit*>(QApplication::focusWidget()); focus && table_->isAncestorOf(focus))
        emit table_->itemDelegate()->commitData(focus);
    std::vector<RegisterModel::SplitLine> lines;
    core::Money total;
    for (int i = 0; i < table_->rowCount(); ++i) {
        const QString category = model_->canonicalCategory(table_->item(i, CategoryColumn)->text());
        const QString memo = table_->item(i, MemoColumn)->text().trimmed();
        const auto cents = typed(i);
        if (!cents) {
            QApplication::beep();
            problem_->setText(tr("“%1” isn't an amount.").arg(table_->item(i, AmountColumn)->text()));
            problem_->show();
            table_->setCurrentCell(i, AmountColumn);
            table_->editItem(table_->item(i, AmountColumn));
            return;
        }
        const auto* kept = lineAt(i);
        if (!kept && category.isEmpty() && memo.isEmpty() && *cents == 0)
            continue; // An empty line.
        RegisterModel::SplitLine line;
        if (kept)
            line = *kept;
        line.category = category;
        line.memo = memo;
        line.cents = *cents;
        try {
            total += core::Money::fromCents(*cents);
        } catch (const std::overflow_error&) {
            QApplication::beep();
            problem_->setText(tr("The lines add up to more than can be stored."));
            problem_->show();
            return;
        }
        lines.push_back(line);
    }
    // What's left of the transaction's amount stays in it, on a line with
    // no category, as in Quicken; Adjust first to leave it out.
    if (!follows_) {
        try {
            const qint64 remainder = (core::Money::fromCents(amount_) - total).cents();
            if (remainder == std::numeric_limits<qint64>::min()) {
                // It has no opposite, so it can't be a line; leaving it out
                // would change the total unseen.
                QApplication::beep();
                problem_->setText(tr("The remainder is too large to keep as a line. Change the lines, or Adjust."));
                problem_->show();
                return;
            }
            if (remainder != 0)
                lines.push_back({0, QString{}, QString{}, remainder});
        } catch (const std::overflow_error&) {
            QApplication::beep();
            problem_->setText(tr("The lines add up to more than can be stored."));
            problem_->show();
            return;
        }
    }
    result_ = lines;
    accept();
}

bool SplitDialog::eventFilter(QObject* object, QEvent* event)
{
    if (object == table_ && !editing_ && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            choose();
            return true;
        }
    }
    return QDialog::eventFilter(object, event);
}

void SplitDialog::choose()
{
    const int line = table_->currentRow();
    if (destination(line) == 0 || changed()) {
        if (editing_ && changed() && destination(line) != 0) {
            QApplication::beep();
            problem_->setText(tr("Press OK or Cancel before going to the transfer."));
            problem_->show();
        }
        return;
    }
    chosen_ = lineAt(line)->split;
    accept();
}

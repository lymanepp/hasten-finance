// SPDX-License-Identifier: GPL-3.0-or-later
#include "splitdialog.h"

#include "core/money.h"

#include <QCompleter>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {

enum { CategoryColumn, MemoColumn, AmountColumn };

class CategoryDelegate : public QStyledItemDelegate {
public:
    CategoryDelegate(QStringList categories, QObject* parent)
        : QStyledItemDelegate(parent), categories_(std::move(categories))
    {
    }

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option,
                          const QModelIndex& index) const override
    {
        QWidget* editor = QStyledItemDelegate::createEditor(parent, option, index);
        if (auto* edit = qobject_cast<QLineEdit*>(editor)) {
            auto* completer = new QCompleter(categories_, edit);
            completer->setCaseSensitivity(Qt::CaseInsensitive);
            completer->setCompletionMode(QCompleter::InlineCompletion);
            edit->setCompleter(completer);
        }
        return editor;
    }

private:
    QStringList categories_;
};

std::optional<std::int64_t> parseAmount(QString text)
{
    text.remove(u'$').remove(u' ');
    if (text.isEmpty())
        return std::nullopt;
    const auto money = core::Money::parse(text.toStdString());
    return money ? std::optional(money->cents()) : std::nullopt;
}

} // namespace

SplitDialog::SplitDialog(const QString& title, const std::vector<SplitLine>& lines,
                         const QStringList& categories, QWidget* parent)
    : QDialog(parent), table_(new QTableWidget(0, 3, this)), total_(new QLabel(this))
{
    setWindowTitle(tr("Split: %1").arg(title));
    resize(640, 420);

    table_->setHorizontalHeaderLabels({tr("Category"), tr("Memo"), tr("Amount")});
    table_->horizontalHeader()->setSectionResizeMode(MemoColumn, QHeaderView::Stretch);
    table_->setColumnWidth(CategoryColumn, 220);
    table_->setColumnWidth(AmountColumn, 130);
    table_->verticalHeader()->hide();
    table_->setItemDelegateForColumn(CategoryColumn, new CategoryDelegate(categories, table_));
    table_->setTabKeyNavigation(true);
    for (const SplitLine& line : lines)
        addLine(line);
    connect(table_, &QTableWidget::itemChanged, this, &SplitDialog::updateTotal);

    auto* hint = new QLabel(tr("Payments are negative. Insert adds a line; Ctrl+Delete removes one."), this);
    hint->setForegroundRole(QPalette::PlaceholderText);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    QPushButton* add = buttons->addButton(tr("&Add line"), QDialogButtonBox::ActionRole);
    QPushButton* remove = buttons->addButton(tr("&Remove line"), QDialogButtonBox::ActionRole);
    connect(add, &QPushButton::clicked, this, [this] { addLine({}); });
    connect(remove, &QPushButton::clicked, this, &SplitDialog::removeLine);
    connect(buttons, &QDialogButtonBox::accepted, this, &SplitDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &SplitDialog::reject);
    new QShortcut(Qt::Key_Insert, this, [this] { addLine({}); });
    new QShortcut(Qt::CTRL | Qt::Key_Delete, this, [this] { removeLine(); });
    new QShortcut(Qt::CTRL | Qt::Key_Return, this, [this] { accept(); });

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(table_);
    layout->addWidget(total_);
    layout->addWidget(hint);
    layout->addWidget(buttons);

    updateTotal();
    table_->setFocus();
    table_->setCurrentCell(0, CategoryColumn);
}

void SplitDialog::addLine(const SplitLine& line)
{
    const QSignalBlocker blocker(table_);
    const int row = table_->rowCount();
    table_->insertRow(row);
    table_->setItem(row, CategoryColumn, new QTableWidgetItem(line.category));
    table_->setItem(row, MemoColumn, new QTableWidgetItem(line.memo));
    auto* amount = new QTableWidgetItem(
        line.cents != 0 ? RegisterModel::formatCents(line.cents) : QString());
    amount->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    table_->setItem(row, AmountColumn, amount);
    if (isVisible()) {
        table_->setCurrentCell(row, CategoryColumn);
        table_->editItem(table_->currentItem());
    }
    updateTotal();
}

void SplitDialog::removeLine()
{
    if (table_->rowCount() > 1 && table_->currentRow() >= 0)
        table_->removeRow(table_->currentRow());
    updateTotal();
}

int SplitDialog::firstBadLine(std::vector<SplitLine>* out) const
{
    for (int row = 0; row < table_->rowCount(); ++row) {
        const auto amount = parseAmount(table_->item(row, AmountColumn)->text());
        if (!amount)
            return row + 1;
        if (out) {
            out->push_back({table_->item(row, CategoryColumn)->text().trimmed(),
                            table_->item(row, MemoColumn)->text().trimmed(), *amount});
        }
    }
    return 0;
}

std::vector<SplitLine> SplitDialog::lines() const
{
    std::vector<SplitLine> result;
    firstBadLine(&result);
    return result;
}

void SplitDialog::updateTotal()
{
    std::vector<SplitLine> current;
    if (const int bad = firstBadLine(&current)) {
        total_->setText(tr("Line %1 needs an amount.").arg(bad));
        return;
    }
    std::int64_t sum = 0;
    for (const SplitLine& line : current)
        sum += line.cents;
    total_->setText(tr("Transaction total: <b>%1</b>").arg(RegisterModel::formatCents(sum)));
}

void SplitDialog::accept()
{
    if (const int bad = firstBadLine(nullptr)) {
        QMessageBox::warning(this, windowTitle(), tr("Line %1 needs a valid amount.").arg(bad));
        table_->setCurrentCell(bad - 1, AmountColumn);
        return;
    }
    QDialog::accept();
}

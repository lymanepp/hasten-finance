// SPDX-License-Identifier: GPL-3.0-or-later
#include "splitdialog.h"

#include <algorithm>

#include <QAction>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

SplitDialog::SplitDialog(const RegisterModel::Row& row, int selected, QWidget* parent)
    : QDialog(parent), row_(row)
{
    setObjectName(QStringLiteral("splitDialog"));
    setWindowTitle(tr("Split: %1, %2").arg(row.payee.isEmpty() ? tr("(no payee)") : row.payee, row.date));
    resize(620, 320);
    auto* layout = new QVBoxLayout(this);

    const int lines = static_cast<int>(row.parts.size());
    table_ = new QTableWidget(lines, 3, this);
    table_->setHorizontalHeaderLabels({tr("Category / Transfer"), tr("Memo"), tr("Amount")});
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setTabKeyNavigation(false);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table_->setColumnWidth(0, 200);
    for (int i = 0; i < lines; ++i) {
        const auto& part = row.parts[static_cast<size_t>(i)];
        table_->setItem(i, 0, new QTableWidgetItem(part.category));
        table_->setItem(i, 1, new QTableWidgetItem(part.memo));
        auto* amount = new QTableWidgetItem(part.amount);
        amount->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        table_->setItem(i, 2, amount);
    }
    layout->addWidget(table_);

    auto* total = new QLabel(tr("Total: %1").arg(row.amount), this);
    total->setAlignment(Qt::AlignRight);
    layout->addWidget(total);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    go_ = buttons->addButton(tr("&Go to Transfer"), QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(go_, &QPushButton::clicked, this, &SplitDialog::choose);
    connect(table_, &QTableWidget::cellDoubleClicked, this, &SplitDialog::choose);
    connect(table_, &QTableWidget::currentCellChanged, this, &SplitDialog::update);

    // Enter or Ctrl+X on a transfer line follows it, as in the register.
    auto* follow = new QAction(this);
    follow->setShortcuts({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter),
                          QKeySequence(Qt::CTRL | Qt::Key_X), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_X)});
    follow->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(follow, &QAction::triggered, this, &SplitDialog::choose);
    addAction(follow);

    table_->setCurrentCell(std::clamp(selected, 0, std::max(lines - 1, 0)), 0);
    table_->setFocus();
    update();
}

void SplitDialog::update()
{
    const int line = table_->currentRow();
    go_->setEnabled(line >= 0 && row_.parts[static_cast<size_t>(line)].destination != 0);
}

void SplitDialog::choose()
{
    const int line = table_->currentRow();
    if (line < 0 || row_.parts[static_cast<size_t>(line)].destination == 0)
        return;
    chosen_ = line;
    accept();
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "registerwindow.h"

#include "registerdelegate.h"
#include "registermodel.h"
#include "registerview.h"
#include "splitdialog.h"
#include "theme.h"

#include <QActionGroup>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QShortcut>
#include <QSortFilterProxyModel>
#include <QStatusBar>
#include <QToolBar>

RegisterWindow::RegisterWindow(RegisterModel* model, QWidget* parent)
    : QMainWindow(parent),
      model_(model),
      proxy_(new QSortFilterProxyModel(this)),
      view_(new RegisterView(this)),
      search_(new QLineEdit(this)),
      status_(new QLabel(this))
{
    setWindowTitle(tr("Checking - register prototype"));

    proxy_->setSourceModel(model_);
    proxy_->setFilterKeyColumn(-1);
    proxy_->setFilterCaseSensitivity(Qt::CaseInsensitive);
    view_->setItemDelegate(new RegisterDelegate(model_, view_));
    view_->setModel(proxy_);
    setCentralWidget(view_);

    search_->setPlaceholderText(tr("Search payee, category, memo or amount (Ctrl+F)"));
    search_->setClearButtonEnabled(true);
    search_->setMaximumWidth(420);
    connect(search_, &QLineEdit::textChanged, this, [this](const QString& text) {
        proxy_->setFilterFixedString(text);
        view_->scrollTo(view_->currentIndex());
    });
    connect(search_, &QLineEdit::returnPressed, view_, [this] { view_->setFocus(); });
    new QShortcut(Qt::Key_Escape, search_, [this] {
        search_->clear();
        view_->setFocus();
    }, Qt::WidgetShortcut);

    QToolBar* toolbar = addToolBar(tr("Search"));
    toolbar->setMovable(false);
    toolbar->addWidget(search_);
    statusBar()->addWidget(status_);

    QMenu* file = menuBar()->addMenu(tr("&File"));
    file->addAction(tr("&Quit"), QKeySequence::Quit, this, &QWidget::close);

    QMenu* txn = menuBar()->addMenu(tr("&Transaction"));
    txn->addAction(tr("&New"), QKeySequence::New, this, &RegisterWindow::addTransaction);
    txn->addAction(tr("&Splits..."), Qt::CTRL | Qt::Key_S, this, &RegisterWindow::openSplits);
    txn->addAction(tr("Mark &cleared"), Qt::CTRL | Qt::Key_K, this, &RegisterWindow::toggleCleared);
    txn->addAction(tr("&Delete"), Qt::CTRL | Qt::Key_Delete, this, &RegisterWindow::deleteTransaction);

    QMenu* viewMenu = menuBar()->addMenu(tr("&View"));
    viewMenu->addAction(tr("&Find"), QKeySequence::Find, this, [this] {
        search_->setFocus();
        search_->selectAll();
    });
    viewMenu->addAction(tr("Go to &newest"), Qt::CTRL | Qt::Key_End, this, &RegisterWindow::showNewest);
    QMenu* themeMenu = viewMenu->addMenu(tr("&Theme"));
    auto* themes = new QActionGroup(this);
    const std::pair<QString, theme::Mode> modes[] = {
        {tr("Follow &system"), theme::Mode::System},
        {tr("&Light"), theme::Mode::Light},
        {tr("&Dark"), theme::Mode::Dark}};
    for (const auto& [name, mode] : modes) {
        QAction* action = themeMenu->addAction(name, this, [mode] { theme::apply(mode); });
        action->setCheckable(true);
        action->setChecked(mode == theme::mode());
        themes->addAction(action);
    }

    connect(view_, &RegisterView::splitsRequested, this, &RegisterWindow::openSplits);
    connect(view_, &RegisterView::clearedToggleRequested, this, &RegisterWindow::toggleCleared);
    connect(model_, &RegisterModel::transactionMoved, this,
            [this](qint64 id) { select(model_->rowForId(id), RegisterModel::Date); });
}

void RegisterWindow::setStatus(const QString& text) { status_->setText(text); }

void RegisterWindow::showNewest()
{
    if (proxy_->rowCount() > 0) {
        view_->setCurrentIndex(proxy_->index(proxy_->rowCount() - 1, RegisterModel::Payee));
        view_->scrollToBottom();
    }
    view_->setFocus();
}

int RegisterWindow::currentRow() const
{
    const QModelIndex index = proxy_->mapToSource(view_->currentIndex());
    return index.isValid() ? index.row() : -1;
}

void RegisterWindow::select(int row, int column)
{
    if (row < 0)
        return;
    QModelIndex index = proxy_->mapFromSource(model_->index(row, column));
    if (!index.isValid()) { // Hidden by the search, so clear it.
        search_->clear();
        index = proxy_->mapFromSource(model_->index(row, column));
    }
    view_->setCurrentIndex(index);
    view_->scrollTo(index);
    view_->setFocus();
}

void RegisterWindow::openSplits()
{
    const int row = currentRow();
    if (row < 0)
        return;
    const QModelIndex index = model_->index(row, RegisterModel::Payee);
    const QString title = index.data().toString() + u" - "
        + model_->index(row, RegisterModel::Date).data().toString();
    SplitDialog dialog(title, model_->splits(row), model_->categories(), this);
    if (dialog.exec() == QDialog::Accepted)
        model_->setSplits(row, dialog.lines());
    view_->setFocus();
}

void RegisterWindow::toggleCleared()
{
    const int row = currentRow();
    if (row >= 0 && !model_->toggleCleared(row))
        statusBar()->showMessage(tr("Reconciled transactions can't be unmarked here."), 4000);
}

void RegisterWindow::addTransaction()
{
    search_->clear();
    const int row = model_->addTransaction();
    select(row, RegisterModel::Date);
    if (row >= 0)
        view_->edit(view_->currentIndex());
}

void RegisterWindow::deleteTransaction()
{
    const int row = currentRow();
    if (row < 0)
        return;
    const auto answer = QMessageBox::question(this, tr("Delete transaction"),
                                              tr("Delete this transaction?"));
    if (answer == QMessageBox::Yes)
        model_->deleteTransaction(row);
}

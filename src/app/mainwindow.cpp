// SPDX-License-Identifier: GPL-3.0-or-later
#include "mainwindow.h"
#include "product.h"
#include "registermodel.h"
#include "core/balances.h"
#include "core/ledger.h"
#include "core/money.h"

#include <QActionGroup>
#include <QDate>
#include <QDockWidget>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QScrollBar>
#include <QShortcut>
#include <QStatusBar>
#include <QTableView>
#include <QToolBar>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
void sample(core::Database& db)
{
    db.exec(R"(
        INSERT INTO account(id,name,kind) VALUES
          (1,'Checking','bank'),(2,'Savings','bank'),(3,'Credit card','credit_card'),(4,'Brokerage','investment');
        INSERT INTO category(id,name,kind) VALUES (1,'Salary','income'),(2,'Groceries','expense'),(3,'Dining','expense');
        INSERT INTO txn(id,account_id,date,payee,memo) VALUES
          (1,1,'2026-01-02','Payroll','Direct deposit'),
          (2,1,'2026-01-04','Market',''),
          (3,1,'2026-01-06','Savings transfer',''),
          (4,2,'2026-01-06','Savings transfer',''),
          (5,3,'2026-01-08','Corner Cafe','Lunch'),
          (6,1,'2026-01-10','Card payment',''),
          (7,3,'2026-01-10','Card payment',''),
          (8,1,'2026-01-12','Monthly allocation',''),
          (9,2,'2026-01-12','Monthly allocation',''),
          (10,4,'2026-01-12','Monthly allocation','');
        INSERT INTO split(id,txn_id,seq,category_id,transfer_account_id,partner_id,amount) VALUES
          (1,1,0,1,NULL,NULL,320000),(2,2,0,2,NULL,NULL,-8635),
          (3,3,0,NULL,2,4,-50000),(4,4,0,NULL,1,3,50000),
          (5,5,0,3,NULL,NULL,-1850),(6,6,0,NULL,3,7,-1850),(7,7,0,NULL,1,6,1850),
          (8,8,0,NULL,2,9,-20000),(9,9,0,NULL,1,8,20000),
          (10,8,1,NULL,4,11,-20000),(11,10,0,NULL,1,10,20000);
    )");
}
}

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent)
{
    resize(1160, 720);
    auto* file = menuBar()->addMenu(tr("&File"));
    file->addAction(tr("&Open ledger…"), this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, tr("Open Hasten ledger"));
        if (!path.isEmpty())
            openLedger(path);
    })->setShortcut(QKeySequence::Open);
    file->addAction(tr("&Quit"), this, &QWidget::close)->setShortcut(QKeySequence::Quit);

    auto* view = menuBar()->addMenu(tr("&View"));
    dock_ = new QDockWidget(tr("Accounts"), this);
    dock_->setObjectName(QStringLiteral("accountBar"));
    dock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    accounts_ = new QTreeWidget(dock_);
    accounts_->setHeaderLabels({tr("Account"), tr("Balance")});
    accounts_->setRootIsDecorated(false);
    accounts_->setMinimumWidth(240);
    accounts_->header()->setStretchLastSection(false);
    accounts_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    accounts_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    dock_->setWidget(accounts_);
    addDockWidget(Qt::LeftDockWidgetArea, dock_);
    view->addAction(dock_->toggleViewAction());
    const auto place = [this](Qt::DockWidgetArea side) {
        dock_->setFloating(false);
        addDockWidget(side, dock_);
        dock_->show();
    };
    view->addAction(tr("Dock accounts on &left"), this, [place] { place(Qt::LeftDockWidgetArea); });
    view->addAction(tr("Dock accounts on &right"), this, [place] { place(Qt::RightDockWidgetArea); });
    view->addAction(tr("Focus &accounts"), this, [this] {
        dock_->show();
        dock_->raise();
        accounts_->setFocus();
    })->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_A));

    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    title_ = new QLabel(page);
    title_->setTextFormat(Qt::PlainText);
    auto font = title_->font();
    font.setBold(true);
    font.setPointSizeF(font.pointSizeF() * 1.35);
    title_->setFont(font);
    layout->addWidget(title_);
    table_ = new QTableView(page);
    model_ = new RegisterModel(table_);
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setAlternatingRowColors(true);
    table_->setShowGrid(false);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table_->setColumnWidth(2, 170);
    table_->setColumnWidth(5, 130);
    layout->addWidget(table_);
    setCentralWidget(page);

    auto* go = menuBar()->addMenu(tr("&Go"));
    auto* bar = addToolBar(tr("Navigation"));
    bar->setObjectName(QStringLiteral("navigation"));
    bar->setMovable(false);
    back_ = go->addAction(tr("Back"), this, [this] { travel(past_, future_); });
    forward_ = go->addAction(tr("Forward"), this, [this] { travel(future_, past_); });
    back_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Left));
    forward_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Right));
    transfer_ = go->addAction(tr("Go to Matching Transfer"), this, [this] {
        const auto& line = model_->line(table_->currentIndex().row());
        navigate(line.destination, line.partner);
    });
    for (auto* action : {back_, forward_, transfer_})
        bar->addAction(action);
    table_->setContextMenuPolicy(Qt::ActionsContextMenu);
    table_->addAction(transfer_);
    auto* keys = view->addMenu(tr("Keyboard shortcuts"));
    auto* group = new QActionGroup(this);
    const auto configure = [this](bool windows) {
        QList<QKeySequence> shortcuts{QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_X)};
        if (!windows)
            shortcuts.prepend(QKeySequence(Qt::CTRL | Qt::Key_X));
        transfer_->setShortcuts(shortcuts);
    };
    const bool standard = QSettings().value(QStringLiteral("windowsKeys"), false).toBool();
    for (bool windows : {false, true}) {
        auto* action = keys->addAction(windows ? tr("Windows Standard") : tr("Quicken Standard"));
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(standard == windows);
        connect(action, &QAction::triggered, this, [configure, windows] {
            configure(windows);
            QSettings().setValue(QStringLiteral("windowsKeys"), windows);
        });
    }
    configure(standard);
    menuBar()->addMenu(tr("&Help"))->addAction(tr("&About %1").arg(product::name()), this, &MainWindow::showAbout);
    connect(accounts_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        navigate(item->data(0, Qt::UserRole).toLongLong());
    });
    connect(accounts_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        navigate(item->data(0, Qt::UserRole).toLongLong());
    });
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), accounts_);
    escape->setContext(Qt::WidgetShortcut);
    connect(escape, &QShortcut::activated, this, [this] {
        if (items_.contains(active_))
            accounts_->setCurrentItem(items_.at(active_));
        table_->setFocus();
    });
    connect(table_->selectionModel(), &QItemSelectionModel::currentChanged, this, &MainWindow::updateActions);
    restoreState(QSettings().value(QStringLiteral("layout")).toByteArray());
    openLedger({});
}

MainWindow::~MainWindow() = default;

void MainWindow::closeEvent(QCloseEvent* event)
{
    QSettings().setValue(QStringLiteral("layout"), saveState());
    QMainWindow::closeEvent(event);
}

bool MainWindow::openLedger(const QString& path)
{
    try {
        const bool demo = path.isEmpty();
        auto db = demo ? std::make_unique<core::Database>(":memory:")
                       : std::make_unique<core::Database>(path.toStdString(), core::Database::Mode::Inspect);
        core::Ledger ledger(*db);
        if (demo)
            ledger.write(sample);
        const auto today = QDate::currentDate();
        const auto balances = core::accountBalances(*db, std::chrono::year{today.year()}
            / today.month() / today.day());
        auto query = db->prepare("SELECT id,name,closed FROM account ORDER BY closed,kind != 'bank',name");
        struct Account { qint64 id; QString name, balance; };
        std::vector<Account> rows;
        while (query.step()) {
            const auto id = query.integer(0);
            auto name = QString::fromStdString(query.text(1));
            if (query.integer(2))
                name += tr(" (closed)");
            rows.push_back({id, name, QString::fromStdString(core::Money::fromCents(balances.at(id)).toString())});
        }
        if (rows.empty())
            throw std::runtime_error("This ledger has no accounts.");
        model_->load(*db, rows.front().id);
        db_ = std::move(db);
        positions_.clear();
        past_.clear();
        future_.clear();
        items_.clear();
        accounts_->clear();
        for (const auto& row : rows) {
            auto* item = new QTreeWidgetItem(accounts_, {row.name, row.balance});
            item->setData(0, Qt::UserRole, row.id);
            item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
            items_[row.id] = item;
        }
        setWindowTitle(tr("%1 — %2 (read-only)").arg(product::name(),
            demo ? tr("Sample accounts") : QFileInfo(path).fileName()));
        active_ = rows.front().id;
        showVisit({active_});
        return true;
    } catch (const std::exception& error) {
        QMessageBox::warning(this, tr("Cannot open ledger"), QString::fromUtf8(error.what()));
        return false;
    }
}

MainWindow::Visit MainWindow::current() const
{
    const auto row = table_->currentIndex().row();
    return {active_, row < 0 ? 0 : model_->line(row).id, table_->verticalScrollBar()->value()};
}

bool MainWindow::showVisit(Visit visit)
{
    if (!items_.contains(visit.account))
        return false;
    if (active_ != visit.account) {
        try {
            model_->load(*db_, visit.account);
        } catch (const std::exception& error) {
            accounts_->setCurrentItem(items_.at(active_));
            QMessageBox::warning(this, tr("Cannot open account"), QString::fromUtf8(error.what()));
            return false;
        }
    }
    active_ = visit.account;
    auto* item = items_.at(active_);
    accounts_->setCurrentItem(item);
    title_->setText(item->text(0));
    const int row = visit.split ? model_->find(visit.split) : model_->rowCount() - 1;
    if (row >= 0) {
        table_->setCurrentIndex(model_->index(row, 0));
        table_->scrollTo(table_->currentIndex(), QAbstractItemView::PositionAtCenter);
    }
    if (visit.scroll >= 0)
        table_->verticalScrollBar()->setValue(visit.scroll);
    table_->setFocus();
    statusBar()->showMessage(row < 0 && visit.split ? tr("The selected line is unavailable.")
        : tr("Read-only   •   %1 register lines   •   Account balances as of %2")
            .arg(model_->rowCount()).arg(QDate::currentDate().toString(Qt::ISODate)));
    updateActions();
    return true;
}

void MainWindow::navigate(qint64 account, qint64 split)
{
    if (account == active_ && !split) {
        table_->setFocus();
        return;
    }
    const auto before = current();
    const auto target = !split && positions_.contains(account) ? positions_.at(account) : Visit{account, split};
    if (showVisit(target)) {
        positions_[before.account] = before;
        past_.push_back(before);
        future_.clear();
        updateActions();
    }
}

void MainWindow::travel(std::vector<Visit>& from, std::vector<Visit>& to)
{
    const auto before = current();
    if (!from.empty() && showVisit(from.back())) {
        positions_[before.account] = before;
        to.push_back(before);
        from.pop_back();
        updateActions();
    }
}

void MainWindow::updateActions()
{
    back_->setEnabled(!past_.empty());
    forward_->setEnabled(!future_.empty());
    const int row = table_->currentIndex().row();
    transfer_->setEnabled(row >= 0 && model_->line(row).destination != 0);
}
void MainWindow::showAbout()
{
    QMessageBox::about(this, tr("About %1").arg(product::name()),
        tr("<h3>%1 %2</h3><p>%3</p>"
           "<p>Free software under the GNU General Public License, version 3 or later. "
           "It comes with no warranty.</p>"
           "<p><a href=\"%4\">%4</a></p>"
           "<p>%1 is not affiliated with or endorsed by Quicken Inc. "
           "Quicken is a trademark of its owner.</p>")
            .arg(product::name(), product::version(), product::tagline(), product::url()));
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "mainwindow.h"
#include "accountdialog.h"
#include "reconciledialog.h"
#include "core/reconcile.h"
#include "connectdialog.h"
#include "connectionsdialog.h"
#include "newledgerdialog.h"
#include "product.h"
#include "dateedit.h"
#include "registermodel.h"
#include "registerview.h"
#include "splitdialog.h"
#include "core/backup.h"
#include "feedclient/credentialstore.h"
#include "core/balances.h"
#include "core/history.h"
#include "core/download.h"
#include "core/ledger.h"
#include "core/money.h"

#include <algorithm>
#include <memory>

#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QTimeEdit>
#include <QDate>
#include <QDialog>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QThread>
#include <QUuid>
#include <QDir>
#include <QDockWidget>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMenuBar>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QScrollBar>
#include <QSplitter>
#include <QSettings>
#include <QShortcut>
#include <QStatusBar>
#include <QTableView>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
core::FeedBatch mergeCachedItems(core::FeedBatch current, const core::FeedBatch& previous)
{
    if (current.provider != previous.provider)
        return current;
    for (auto& account : current.accounts) {
        const auto old = std::find_if(previous.accounts.begin(), previous.accounts.end(), [&](const auto& candidate) {
            return candidate.externalId == account.externalId;
        });
        if (old == previous.accounts.end())
            continue;
        core::FeedBatch oldAccount{current.provider, {*old}};
        core::FeedBatch newAccount{current.provider, {account}};
        const auto combined = core::mergeBatches({std::move(oldAccount), std::move(newAccount)});
        if (!combined.accounts.empty())
            account.items = combined.accounts.front().items;
    }
    return current;
}

void sample(core::Database& db)
{
    db.exec(R"(
        INSERT INTO account(id,name,kind) VALUES
          (1,'Checking','bank'),(2,'Savings','bank'),(3,'Credit card','credit_card'),(4,'Brokerage','investment');
        INSERT INTO account(id,name,kind,tax_treatment) VALUES (5,'401(k)','investment','tax_deferred');
        INSERT INTO account(id,name,kind,closed) VALUES (6,'Old savings','bank',1);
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
          (10,4,'2026-01-12','Monthly allocation',''),
          (11,6,'2025-06-01','Interest',''),
          (12,6,'2026-01-20','Closing transfer',''),
          (13,1,'2026-01-20','Closing transfer','');
        INSERT INTO split(id,txn_id,seq,category_id,transfer_account_id,partner_id,amount) VALUES
          (1,1,0,1,NULL,NULL,320000),(2,2,0,2,NULL,NULL,-8635),
          (3,3,0,NULL,2,4,-50000),(4,4,0,NULL,1,3,50000),
          (5,5,0,3,NULL,NULL,-1850),(6,6,0,NULL,3,7,-1850),(7,7,0,NULL,1,6,1850),
          (8,8,0,NULL,2,9,-20000),(9,9,0,NULL,1,8,20000),
          (10,8,1,NULL,4,11,-20000),(11,10,0,NULL,1,10,20000),
          (12,11,0,1,NULL,NULL,1000),(13,12,0,NULL,1,14,-1000),(14,13,0,NULL,6,13,1000);
    )");
}
}

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent)
{
    DateEdit::reload();
    resize(1160, 720);
    auto* file = menuBar()->addMenu(tr("&File"));
    auto* create = file->addAction(tr("&New…"), this, [this] {
        if (blockedByFeed())
            return;
        auto* dialog = new NewLedgerDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &QDialog::accepted, this, [this, dialog] { openLedger(dialog->destination()); });
        dialog->open();
    });
    // No shortcut: creating a ledger is rare, and Ctrl+N is for a new transaction.
    create->setObjectName(QStringLiteral("newLedger"));
    auto* open = file->addAction(tr("&Open…"), this, [this] {
        if (blockedByFeed())
            return;
        const auto folder = path_.isEmpty() ? NewLedgerDialog::defaultFolder() : QFileInfo(path_).absolutePath();
        const auto path = QFileDialog::getOpenFileName(this, tr("Open Hasten ledger"), folder,
                                                       tr("Hasten ledgers (*.hasten);;All files (*)"));
        if (!path.isEmpty())
            openLedger(path);
    });
    open->setShortcut(QKeySequence::Open);
    open->setObjectName(QStringLiteral("openLedger"));
    file->addSeparator();
    // Bringing transactions into the open ledger arrives with downloads.
    // A Quicken conversion is a way to start a new ledger, under New.
    auto* importAction = file->addAction(tr("&Import…"));
    importAction->setEnabled(false);
    importAction->setStatusTip(tr("Importing transactions into this ledger isn't available yet. "
                                  "To start from Quicken data, use File → New."));
    importAction->setObjectName(QStringLiteral("importTransactions"));
    file->addSeparator();
    auto* online = menuBar()->addMenu(tr("&Online"));
    downloadFeed_ = online->addAction(tr("&Download Now"), this, [this] { downloadNow(false); });
    downloadFeed_->setObjectName(QStringLiteral("downloadNow"));
    downloadFeed_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_D));
    connectionsAction_ = online->addAction(tr("&Connections…"), this, [this] { openConnections(); });
    connectionsAction_->setObjectName(QStringLiteral("connections"));
    recentStart_ = file->addSeparator();
    recentEnd_ = file->addSeparator();
    auto* exit = file->addAction(tr("E&xit"), this, &QWidget::close);
    exit->setShortcut(QKeySequence::Quit); // Ctrl+Q on Linux; Windows uses Alt+F4.
    exit->setObjectName(QStringLiteral("exitApp"));
    file_ = file;

    auto* view = menuBar()->addMenu(tr("&View"));
    dock_ = new QDockWidget(tr("Accounts"), this);
    dock_->setObjectName(QStringLiteral("accountBar"));
    dock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    accounts_ = new QTreeWidget(dock_);
    accounts_->setHeaderLabels({tr("Account"), tr("Balance")});
    accounts_->setRootIsDecorated(true);
    accounts_->setMinimumWidth(240);
    accounts_->header()->setStretchLastSection(false);
    accounts_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    accounts_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    // Right-click, or the Menu key, on an account.
    accounts_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(accounts_, &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
        auto* item = accounts_->itemAt(point);
        if (!item)
            item = accounts_->currentItem();
        const auto id = item ? item->data(0, Qt::UserRole).toLongLong() : 0;
        if (!id)
            return;
        QMenu menu(accounts_);
        menu.addAction(tr("&Details…"), this, [this, id] { showAccountDetails(id); })
            ->setObjectName(QStringLiteral("accountDetails"));
        menu.addAction(tr("&Reconcile…"),this,[this,id]{reconcile(id);});
        menu.exec(accounts_->viewport()->mapToGlobal(accounts_->visualItemRect(item).center()));
    });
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
    showClosed_ = view->addAction(tr("Show &closed accounts"));
    showClosed_->setCheckable(true);
    showClosed_->setChecked(QSettings().value(QStringLiteral("showClosed"), false).toBool());
    connect(showClosed_, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("showClosed"), on);
        fillAccounts();
    });

    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    title_ = new QLabel(page);
    title_->setObjectName(QStringLiteral("registerTitle"));
    title_->setTextFormat(Qt::PlainText);
    auto font = title_->font();
    font.setBold(true);
    font.setPointSizeF(font.pointSizeF() * 1.35);
    title_->setFont(font);
    layout->addWidget(title_);
    model_ = new RegisterModel(page);
    table_ = new RegisterView(model_, page);
    table_->setObjectName(QStringLiteral("registerTable"));
    statementWarning_ = new QLabel(page);
    statementWarning_->setObjectName(QStringLiteral("statementWarning"));
    statementWarning_->setWordWrap(true);
    bankCheck_ = new QLabel(page);
    bankCheck_->setObjectName(QStringLiteral("bankBalanceCheck"));
    bankCheck_->setTextFormat(Qt::PlainText);
    bankCheck_->setWordWrap(true);
    bankCheck_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    auto* bankFooterWidget = new QWidget(page);
    auto* bankFooter = new QHBoxLayout(bankFooterWidget);
    bankFooter->setContentsMargins(0, 0, 0, 0);
    bankFooter->addWidget(bankCheck_,1);
    bankDetails_ = new QPushButton(tr("Bank balance &details"),page);
    bankDetails_->setObjectName(QStringLiteral("bankBalanceDetails"));
    bankFooter->addWidget(bankDetails_);
    connect(bankDetails_,&QPushButton::clicked,this,[this] {
        QDialog dialog(this);
        dialog.setWindowTitle(tr("Bank balance check"));
        dialog.setObjectName(QStringLiteral("bankBalanceDetailsDialog"));
        dialog.resize(620,420);
        auto* detailsLayout = new QVBoxLayout(&dialog);
        auto* text = new QPlainTextEdit(&dialog);
        text->setReadOnly(true);
        QString details;
        try {
            for (const auto& check : core::bankBalanceChecks(*db_, active_)) {
                details += QDate::fromString(QString::fromStdString(check.date), Qt::ISODate).toString(DateEdit::format()) + QStringLiteral(" — ");
                const auto money = [](std::int64_t cents) { return QString::fromStdString(core::Money::fromCents(cents).toString()); };
                details += tr("Bank balance: %1\nRegister balance: %2\nCleared balance: %3\nUncleared balance: %4\n")
                    .arg(money(check.bank), money(check.registerBalance), money(check.cleared), money(check.unclearedBalance));
                for (const auto& entry : check.unclearedEntries)
                    details += tr("Not yet cleared: %1 %2 %3\n").arg(QString::fromStdString(entry.date), QString::fromStdString(entry.payee), money(entry.amount));
                for (const auto& timing : check.timingDifferences)
                    details += tr("Timing difference: %1 %2 %3; bank posted %4 (%5)\n")
                        .arg(QString::fromStdString(timing.entry.date), QString::fromStdString(timing.entry.payee),
                             money(timing.entry.amount), QString::fromStdString(timing.posted), QString::fromStdString(timing.description));
                for (const auto& item : check.pending)
                    details += tr("Pending download: %1\n").arg(QString::fromStdString(item));
                for (const auto& item : check.unmatched)
                    details += tr("Cleared without download: %1\n").arg(QString::fromStdString(item));
            }
        } catch (const std::exception& error) {
            QMessageBox::warning(this,tr("Bank balance check"),QString::fromUtf8(error.what()));
            return;
        }
        text->setPlainText(details);
        detailsLayout->addWidget(text);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        detailsLayout->addWidget(buttons);
        dialog.exec();
    });
    downloads_ = new DownloadPanel(page);
    auto* registerPane = new QWidget(page);
    auto* registerLayout = new QVBoxLayout(registerPane);
    registerLayout->setContentsMargins(0, 0, 0, 0);
    registerLayout->addWidget(table_, 1);
    registerLayout->addWidget(statementWarning_);
    registerLayout->addWidget(bankFooterWidget);
    registerPane->setMinimumHeight(180);
    auto* panes = new QSplitter(Qt::Vertical, page);
    panes->setObjectName(QStringLiteral("registerDownloadSplitter"));
    panes->addWidget(registerPane);
    panes->addWidget(downloads_);
    panes->setHandleWidth(6);
    panes->setCollapsible(0, true);
    panes->setCollapsible(1, true);
    panes->setStretchFactor(0, 7);
    panes->setStretchFactor(1, 3);
    panes->setSizes({700, 300});
    layout->addWidget(panes, 1);
    connect(downloads_, &DownloadPanel::requested, this, &MainWindow::handleDownload);
    connect(downloads_, &DownloadPanel::filterChanged, this, &MainWindow::refreshDownloads);
    auto* leaveDownloads = new QShortcut(QKeySequence(Qt::Key_Escape), downloads_);
    leaveDownloads->setContext(Qt::WidgetWithChildrenShortcut);
    connect(leaveDownloads, &QShortcut::activated, this, [this] { table_->setFocus(); });
    auto* focusDownloads = view->addAction(tr("&Downloaded"), this, [this] {
        if (table_->settle()) {
            downloads_->show();
            downloads_->focusList();
        }
    });
    focusDownloads->setObjectName(QStringLiteral("focusDownloads"));
    focusDownloads->setEnabled(false);
    connect(downloads_, &DownloadPanel::available, focusDownloads, &QAction::setEnabled);
    connect(table_, &RegisterView::recorded, this, &MainWindow::refreshBalances);
    // Undo's menu item names what it would take back, and abandons a draft first.
    connect(model_, &QAbstractItemModel::dataChanged, this, &MainWindow::updateHistory);
    connect(model_, &QAbstractItemModel::modelReset, this, &MainWindow::updateHistory);
    connect(table_, &RegisterView::splitsRequested, this, [this](int row) { showSplit(row, 0); });

    // The find bar, under the register: searches the open account as you type.
    findBar_ = new QWidget(page);
    auto* findLayout = new QHBoxLayout(findBar_);
    findLayout->setContentsMargins(0, 0, 0, 0);
    findLayout->addWidget(new QLabel(tr("Find:"), findBar_));
    findText_ = new QLineEdit(findBar_);
    findText_->setObjectName(QStringLiteral("findText"));
    findText_->setPlaceholderText(tr("Date, payee, category, memo or amount"));
    findText_->setClearButtonEnabled(true);
    findLayout->addWidget(findText_, 1);
    auto* previous = new QToolButton(findBar_);
    auto* next = new QToolButton(findBar_);
    previous->setText(tr("Previous"));
    next->setText(tr("Next"));
    findLayout->addWidget(previous);
    findLayout->addWidget(next);
    findStatus_ = new QLabel(findBar_);
    findStatus_->setObjectName(QStringLiteral("findStatus"));
    findStatus_->setMinimumWidth(120);
    findLayout->addWidget(findStatus_);
    findBar_->hide();
    layout->addWidget(findBar_);
    setCentralWidget(page);
    // The notice about new feed accounts: in the status bar, never a box, so a
    // download that finishes in the background doesn't interrupt typing.
    feedNotice_ = new QWidget;
    feedNotice_->setObjectName(QStringLiteral("feedNotice"));
    auto* notice = new QHBoxLayout(feedNotice_);
    notice->setContentsMargins(0, 0, 0, 0);
    feedNoticeText_ = new QLabel;
    feedNoticeText_->setObjectName(QStringLiteral("feedNoticeText"));
    feedReview_ = new QPushButton(tr("Review…"));
    feedReview_->setObjectName(QStringLiteral("feedReview"));
    feedReview_->setFlat(true);
    connect(feedReview_, &QPushButton::clicked, this, [this] { reviewNewAccounts(); });
    notice->addWidget(feedNoticeText_);
    notice->addWidget(feedReview_);
    statusBar()->addPermanentWidget(feedNotice_);
    feedNotice_->hide();
    if (!feed_.download) {
        // The real thing: SimpleFIN, with its access kept in the system's credential store.
        feed_.download = feedclient::fetchSimpleFin;
        feed_.claim = [](const core::FeedConnection& connection, const std::string& token) {
            const auto store = feedclient::platformCredentialStore(connection.credentialName);
            feedclient::SimpleFinClient::claim(token, *store);
        };
        feed_.forget = [](const core::FeedConnection& connection) {
            feedclient::platformCredentialStore(connection.credentialName)->remove();
        };
        feed_.credentialState = [](const core::FeedConnection& connection) {
            try {
                return feedclient::platformCredentialStore(connection.credentialName)->read()
                    ? FeedCredentialState::Present : FeedCredentialState::Missing;
            } catch (const core::CredentialError&) {
                return FeedCredentialState::Unavailable;
            }
        };
        feed_.replaceCredential = [](const core::FeedConnection& connection, const core::FeedConnection& temporary) {
            const auto staged = feedclient::platformCredentialStore(temporary.credentialName);
            const auto replacement = staged->read();
            if (!replacement)
                throw core::FeedError("The new credential wasn't stored.");
            feedclient::platformCredentialStore(connection.credentialName)->write(*replacement);
            staged->remove(); // The existing credential is replaced only after the new one was stored.
        };
    }
    updateFeed();
    connect(findText_, &QLineEdit::textEdited, this, [this] { find(1, true); });
    connect(findText_, &QLineEdit::returnPressed, this, [this] {
        find(QApplication::keyboardModifiers() & Qt::ShiftModifier ? -1 : 1, false);
    });
    connect(previous, &QToolButton::clicked, this, [this] { find(-1, false); });
    connect(next, &QToolButton::clicked, this, [this] { find(1, false); });
    auto* closeFind = new QShortcut(QKeySequence(Qt::Key_Escape), findBar_);
    closeFind->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeFind, &QShortcut::activated, this, [this] {
        findBar_->hide();
        table_->setFocus();
    });
    auto* shiftEnter = new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_Return), findText_);
    shiftEnter->setContext(Qt::WidgetShortcut);
    connect(shiftEnter, &QShortcut::activated, this, [this] { find(-1, false); });

    auto* edit = menuBar()->addMenu(tr("&Edit"));
    // Ctrl+Z and Ctrl+Y with either keyboard scheme. A field with typing to
    // take back gets them first (RegisterDelegate).
    undo_ = edit->addAction(tr("&Undo"), this, [this] { undoOrRedo(true); });
    undo_->setObjectName(QStringLiteral("undo"));
    undo_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Z));
    redo_ = edit->addAction(tr("&Redo"), this, [this] { undoOrRedo(false); });
    redo_->setObjectName(QStringLiteral("redo"));
    redo_->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Y), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)});
    edit->addSeparator();
    unmatch_ = edit->addAction(tr("Unmatch Download"), this, [this] {
        handleDownload(DownloadPanel::Action::Unmatch, 0);
    });
    unmatch_->setObjectName(QStringLiteral("unmatchDownload"));
    edit->addAction(tr("Renaming Rules…"), this, [this] {
        handleDownload(DownloadPanel::Action::Rules, 0);
    })->setObjectName(QStringLiteral("editRenameRules"));
    edit->addSeparator();
    edit->addAction(tr("&Find…"), this, [this] {
        findBar_->show();
        findText_->setFocus();
        findText_->selectAll();
    })->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_F));
    edit->addAction(tr("Find &Next"), this, [this] { find(1, false); })->setShortcut(QKeySequence(Qt::Key_F3));
    edit->addAction(tr("Find &Previous"), this, [this] { find(-1, false); })
        ->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F3));

    auto* accountMenu = menuBar()->addMenu(tr("&Account"));
    reconcileAction_ = accountMenu->addAction(tr("&Reconcile…"),this,[this]{reconcile(active_);});
    reconcileAction_->setObjectName(QStringLiteral("reconcileAccount"));
    reconcileAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
    auto* go = menuBar()->addMenu(tr("&Go"));
    go->addAction(tr("Go to &Date…"), this, &MainWindow::goToDate)->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_G));
    auto* bar = addToolBar(tr("Navigation"));
    bar->setObjectName(QStringLiteral("navigation"));
    bar->setMovable(false);
    back_ = go->addAction(tr("Back"), this, [this] { travel(past_, future_); });
    forward_ = go->addAction(tr("Forward"), this, [this] { travel(future_, past_); });
    back_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Left));
    forward_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Right));
    auto* transaction = menuBar()->addMenu(tr("&Transaction"));
    auto* add = transaction->addAction(tr("&New Transaction"), table_, &RegisterView::newTransaction);
    add->setObjectName(QStringLiteral("newTransaction"));
    add->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_N));
    remove_ = transaction->addAction(tr("&Delete Transaction"), table_, &RegisterView::deleteCurrent);
    remove_->setObjectName(QStringLiteral("deleteTransaction"));
    remove_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_D));
    transaction->addSeparator();
    split_ = transaction->addAction(tr("&Split…"), this, [this] { showSplit(currentLine(), 0); });
    split_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_S));
    transfer_ = transaction->addAction(tr("Go to Matching &Transfer"), this, &MainWindow::followTransfer);
    transfer_->setObjectName(QStringLiteral("goToTransfer"));
    for (auto* action : {back_, forward_, transfer_})
        bar->addAction(action);
    table_->setContextMenuPolicy(Qt::ActionsContextMenu);
    table_->addAction(split_);
    table_->addAction(transfer_);
    table_->addAction(remove_);
    auto* keys = view->addMenu(tr("Keyboard shortcuts"));
    auto* group = new QActionGroup(this);
    const auto configure = [this](bool windows) {
        QList<QKeySequence> shortcuts{QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_X)};
        if (!windows)
            shortcuts.prepend(QKeySequence(Qt::CTRL | Qt::Key_X));
        transfer_->setShortcuts(shortcuts);
    };
    // Windows Standard by default, so Ctrl+Z, X, C and V work as in other
    // apps. Quicken Standard is for long-time Quicken users.
    const bool standard = QSettings().value(QStringLiteral("windowsKeys"), true).toBool();
    for (bool windows : {false, true}) {
        auto* action = keys->addAction(windows ? tr("Windows Standard") : tr("Quicken Standard"));
        action->setObjectName(windows ? QStringLiteral("windowsKeys") : QStringLiteral("quickenKeys"));
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(standard == windows);
        connect(action, &QAction::triggered, this, [configure, windows] {
            configure(windows);
            QSettings().setValue(QStringLiteral("windowsKeys"), windows);
        });
    }
    configure(standard);
    // Dates: the system's short format, or ISO.
    auto* dates = view->addMenu(tr("&Date Format"));
    auto* formats = new QActionGroup(this);
    for (bool iso : {false, true}) {
        const QDate sample(2026, 1, 2);
        auto* action = dates->addAction(
            iso ? tr("ISO (%1)").arg(sample.toString(Qt::ISODate))
                : tr("System (%1)").arg(sample.toString(DateEdit::formatFor(QLocale()))));
        action->setObjectName(iso ? QStringLiteral("isoDates") : QStringLiteral("systemDates"));
        formats->addAction(action);
        action->setCheckable(true);
        action->setChecked(DateEdit::isoChosen() == iso);
        connect(action, &QAction::triggered, this, [this, iso] {
            DateEdit::chooseIso(iso);
            model_->refreshShown();
            table_->applyColumns(); // The Date column's width.
            refreshBalances();      // The status bar's date.
        });
    }
    menuBar()->addMenu(tr("&Help"))->addAction(tr("&About %1").arg(product::name()), this, &MainWindow::showAbout);
    // A group heading has no account: clicking it does nothing, and Enter folds or unfolds it.
    connect(accounts_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        if (const auto id = item->data(0, Qt::UserRole).toLongLong())
            navigate(id);
    });
    connect(accounts_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        if (const auto id = item->data(0, Qt::UserRole).toLongLong())
            navigate(id);
        else
            item->setExpanded(!item->isExpanded());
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

MainWindow::~MainWindow()
{
    // A feed worker still on the network is let go to finish alone (its results
    // go nowhere: the window's slot is disconnected with it); finished ones are deleted here.
    for (auto* thread : findChildren<QThread*>(Qt::FindDirectChildrenOnly)) {
        if (!thread->wait(3000))
            thread->setParent(nullptr); // It deletes itself when it ends
    }
}

bool MainWindow::blockedByFeed()
{
    if (feedBusy_)
        statusBar()->showMessage(tr("Wait for SimpleFIN to finish before continuing."));
    return feedBusy_;
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (blockedByFeed() || !table_->settle()) {
        event->ignore();
        return;
    }
    QSettings().setValue(QStringLiteral("layout"), saveState());
    QMainWindow::closeEvent(event);
}

QString MainWindow::canonical(const QString& path)
{
    const QFileInfo info(path);
    const auto real = info.canonicalFilePath();
    return real.isEmpty() ? info.absoluteFilePath() : real;
}

QStringList MainWindow::recentFiles()
{
    return QSettings().value(QStringLiteral("recentFiles")).toStringList();
}

void MainWindow::addRecent(const QString& path)
{
    auto list = recentFiles();
    list.removeAll(path);
    list.prepend(path);
    while (list.size() > kRecent)
        list.removeLast();
    QSettings().setValue(QStringLiteral("recentFiles"), list);
}

void MainWindow::fillRecent()
{
    for (auto* action : recent_)
        delete action;
    recent_.clear();
    const auto list = recentFiles();
    // A name alone, unless two files share it: then add as much of the
    // folder as tells them apart, "Family" or "Old/Family", or all of it.
    QMap<QString, int> names;
    for (const auto& path : list)
        ++names[QFileInfo(path).completeBaseName().toCaseFolded()];
    QList<QStringList> folders; // Each path's folders, innermost first.
    QList<qsizetype> shown;     // How many of them its label shows.
    for (const auto& path : list) {
        auto parts = QFileInfo(path).absolutePath().split(u'/', Qt::SkipEmptyParts);
        std::reverse(parts.begin(), parts.end());
        folders.push_back(parts);
        shown.push_back(names.value(QFileInfo(path).completeBaseName().toCaseFolded()) > 1 ? 1 : 0);
    }
    const auto folderOf = [&](qsizetype i) {
        if (shown[i] >= folders[i].size())
            return QDir::toNativeSeparators(QFileInfo(list[i]).absolutePath());
        QStringList inner = folders[i].mid(0, shown[i]);
        std::reverse(inner.begin(), inner.end());
        return QDir::toNativeSeparators(inner.join(u'/'));
    };
    for (bool more = true; more;) {
        more = false;
        QMap<QString, int> labels;
        for (qsizetype i = 0; i < list.size(); ++i)
            if (shown[i])
                ++labels[QFileInfo(list[i]).completeBaseName().toCaseFolded() + u'\n' + folderOf(i).toCaseFolded()];
        for (qsizetype i = 0; i < list.size(); ++i)
            if (shown[i] && shown[i] < folders[i].size()
                && labels.value(QFileInfo(list[i]).completeBaseName().toCaseFolded() + u'\n' + folderOf(i).toCaseFolded()) > 1) {
                ++shown[i];
                more = true;
            }
    }
    int number = 0;
    for (qsizetype i = 0; i < list.size(); ++i) {
        const auto& path = list[i];
        const QFileInfo info(path);
        const auto ext = info.suffix().compare(QStringLiteral("hasten"), Qt::CaseInsensitive) == 0;
        auto name = ext ? info.completeBaseName() : info.fileName();
        if (shown[i])
            name = tr("%1 (%2)").arg(name, folderOf(i));
        name.replace(u'&', QStringLiteral("&&"));
        auto* action = new QAction(QStringLiteral("&%1 %2").arg(++number).arg(name), file_);
        action->setToolTip(QDir::toNativeSeparators(path));
        action->setStatusTip(QDir::toNativeSeparators(path));
        action->setCheckable(true);
        action->setChecked(path == path_);
        action->setData(path);
        connect(action, &QAction::triggered, this, [this, path] { openRecent(path); });
        file_->insertAction(recentEnd_, action);
        recent_.push_back(action);
    }
    recentEnd_->setVisible(!list.isEmpty());
}

void MainWindow::openRecent(const QString& path)
{
    if (QFileInfo::exists(path)) {
        if (path != path_)
            openLedger(path);
        // The tick follows the open ledger, whether this one opened or not.
        fillRecent();
        return;
    }
    const auto answer = QMessageBox::question(
        this, tr("Ledger not found"),
        tr("%1 isn't there any more. It may have been moved, renamed or deleted, or be on a drive "
           "that isn't connected.\n\nRemove it from the list?").arg(QDir::toNativeSeparators(path)));
    if (answer == QMessageBox::Yes) {
        auto list = recentFiles();
        list.removeAll(path);
        QSettings().setValue(QStringLiteral("recentFiles"), list);
    }
    fillRecent();
}

void MainWindow::showAccountDetails(qint64 account)
{
    const auto row = std::find_if(accountRows_.begin(), accountRows_.end(),
                                  [account](const AccountRow& r) { return r.id == account; });
    if (row == accountRows_.end() || !db_)
        return;
    try {
        const auto credentialState = feed_.credentialState;
        const auto downloadStatus = [credentialState](const core::FeedAccountDownloadInfo& info) {
            return ConnectionsDialog::formatStatus(info.connection, info.lastFailure, credentialState);
        };
        auto* dialog = new AccountDialog(*db_, account, row->balance,
                                         core::feedAccountDownloadInfos(*db_, account), downloadStatus, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &AccountDialog::connectionsRequested, this,
                [this](const QString& provider, const QString& externalAccountId) {
            openConnections(provider.toStdString(), false, externalAccountId.toStdString());
        });
        dialog->open();
    } catch (const std::exception& error) {
        QMessageBox::warning(this, tr("Cannot show details"), QString::fromUtf8(error.what()));
    }
}

void MainWindow::openLast()
{
    const auto list = recentFiles();
    if (list.isEmpty())
        return;
    if (QFileInfo::exists(list.first()))
        openLedger(list.first());
    else
        statusBar()->showMessage(tr("%1 isn't there any more. Showing the sample accounts.")
                                     .arg(QDir::toNativeSeparators(list.first())));
}

bool MainWindow::openLedger(const QString& path)
{
    if (blockedByFeed() || !table_->settle())
        return false;
    try {
        const bool demo = path.isEmpty();
        // Only one copy of Hasten edits a ledger at a time. Reopening the
        // ledger already open keeps its lock.
        std::unique_ptr<QLockFile> lock;
        if (!demo) {
            if (!QFileInfo(path).isFile())
                throw std::runtime_error(tr("%1 isn't there.").arg(QDir::toNativeSeparators(path)).toStdString());
            if (canonical(path) != path_ || !lock_) {
                lock = std::make_unique<QLockFile>(canonical(path) + QStringLiteral(".lock"));
                lock->setStaleLockTime(0); // Stale only when the copy holding it has ended.
                if (!lock->tryLock(0))
                    throw std::runtime_error(tr("This ledger is open in another copy of %1. Close it there first.")
                                                 .arg(product::name()).toStdString());
            }
        }
        // Opened for editing; an older ledger is upgraded here, after its own backup.
        auto db = std::make_unique<core::Database>(demo ? std::string(":memory:") : path.toStdString());
        auto ledger = std::make_unique<core::Ledger>(*db);
        if (demo)
            ledger->write(sample, core::Ledger::Mode::Bulk); // Not a change to undo.
        std::vector<AccountRow> rows = accountRowsOf(*db); // With balances.
        // Open the first open account, or the first of all if every one is
        // closed. A new ledger has none: account 0 shows an empty register.
        const auto first = std::find_if(rows.begin(), rows.end(), [](const AccountRow& row) { return row.group != 4; });
        qint64 start = rows.empty() ? 0 : first != rows.end() ? first->id : rows.front().id;
        // Reopen on the account last viewed in this file, if it's still there.
        if (!demo) {
            const auto last = QSettings().value(QStringLiteral("lastAccounts")).toMap().value(canonical(path));
            if (last.isValid() && std::any_of(rows.begin(), rows.end(),
                                              [&](const AccountRow& row) { return row.id == last.toLongLong(); }))
                start = last.toLongLong();
        }
        // The manager keeps references to this ledger and database. Destroy
        // it before replacing either handle, including when reopening a file.
        if (connectionsWindow_) {
            delete connectionsWindow_.data();
            connectionsWindow_ = nullptr;
        }
        model_->load(*ledger, start);
        if (reconcile_)
            reconcile_->reject();
        ledger_.reset();
        db_ = std::move(db);
        ledger_ = std::move(ledger);
        if (lock)
            lock_ = std::move(lock);
        else if (demo)
            lock_.reset();
        accountRows_ = std::move(rows);
        positions_.clear();
        past_.clear();
        future_.clear();
        active_ = start;
        fillAccounts();
        updateHistory();
        path_ = demo ? QString{} : canonical(path);
        QString backupProblem;
        if (!demo) {
            try {
                const auto day = QDate::currentDate();
                core::dailyBackup(*db_, QFileInfo(path_).filesystemAbsoluteFilePath(),
                                  std::chrono::year{day.year()} / day.month() / day.day());
            } catch (const std::exception& error) {
                backupProblem = tr("Today's backup couldn't be made: %1").arg(QString::fromUtf8(error.what()));
            }
        }
        if (!demo)
            addRecent(path_);
        fillRecent();
        setWindowTitle(tr("%1 — %2").arg(product::name(),
            demo ? tr("Sample accounts") : QFileInfo(path).fileName()));
        if (demo)
            statusBar()->showMessage(tr("Sample accounts. Use File → New to start your own ledger, "
                                        "or File → Open to open one."));
        else
            statusBar()->clearMessage();
        if (accountRows_.empty()) {
            title_->setText(tr("No accounts yet"));
            refreshDownloads();
            statusBar()->showMessage(tr("This ledger has no accounts yet."));
            updateActions();
        } else {
            showVisit({active_});
        }
        cached_.clear();
        updateFeed();
        std::vector<std::string> catchup;
        if (!demo) {
            try {
                auto summary = feedclient::drainInbox(*db_, path_);
                if (!summary.deliveries.empty() || !summary.errors.empty())
                    showDownloads(summary, true);
                catchup = feedclient::staleConnections(*db_, QDateTime::currentDateTimeUtc());
            } catch (const std::exception&) {
                statusBar()->showMessage(tr("Could not read the download inbox. Files were kept."));
            }
        }
        if (!catchup.empty())
            QTimer::singleShot(0, this, [this, catchup = std::move(catchup)] { downloadNow(false, false, catchup); });
        if (!backupProblem.isEmpty())
            QMessageBox::warning(this, tr("Backup"), backupProblem);
        return true;
    } catch (const std::exception& error) {
        QMessageBox::warning(this, tr("Cannot open ledger"), QString::fromUtf8(error.what()));
        return false;
    }
}

// The accounts list: a heading for each group with its total, then its
// accounts. Closed accounts are their own group, shown only when asked.
void MainWindow::fillAccounts()
{
    const QStringList headings{tr("Banking"), tr("Investing"), tr("Retirement"), tr("Property & Debt"),
                               tr("Closed accounts")};
    const bool closed = showClosed_->isChecked();
    items_.clear();
    accounts_->clear();
    QTreeWidgetItem* heading = nullptr;
    int group = -1;
    std::int64_t total = 0;
    const auto finish = [&] {
        if (heading && group != 4)
            heading->setText(1, QString::fromStdString(core::Money::fromCents(total).toString()));
    };
    for (const AccountRow& row : accountRows_) {
        if (row.group == 4 && !closed)
            continue;
        if (row.group != group) {
            finish();
            group = row.group;
            total = 0;
            heading = new QTreeWidgetItem(accounts_, {headings.value(group)});
            heading->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
            auto font = heading->font(0);
            font.setBold(true);
            heading->setFont(0, font);
            heading->setFont(1, font);
            heading->setExpanded(true);
        }
        total += row.balance;
        auto* item = new QTreeWidgetItem(heading, {row.name, QString::fromStdString(core::Money::fromCents(row.balance).toString())});
        item->setData(0, Qt::UserRole, row.id);
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        if (db_) {
            if (auto warning = core::unbalancedStatement(*db_, row.id, false)) {
                const auto message = tr("Statement no longer balances (%1)")
                    .arg(QString::fromStdString(core::Money::fromCents(warning->difference).toString()));
                item->setText(0,row.name + tr(" ⚠ (%1)").arg(QString::fromStdString(core::Money::fromCents(warning->difference).toString())));
                item->setToolTip(0,message);
            }
        }
        items_[row.id] = item;
    }
    finish();
    accounts_->expandAll();
    if (items_.contains(active_))
        accounts_->setCurrentItem(items_.at(active_));
}

// Selects the next (direction 1) or previous (-1) line that matches the find
// text, wrapping around; `fromCurrent` also accepts the selected line, so
// typing more keeps the current match if it still fits.
void MainWindow::find(int direction, bool fromCurrent)
{
    const QString text = findText_->text().trimmed();
    if (findBar_->isHidden() || text.isEmpty()) {
        findStatus_->clear();
        return;
    }
    const int rows = model_->transactions();
    int total = 0;
    for (int row = 0; row < rows; ++row)
        total += model_->matches(row, text) ? 1 : 0;
    if (total == 0) {
        findStatus_->setText(tr("No matches"));
        return;
    }
    const int start = std::clamp(table_->currentIndex().row(), 0, rows - 1);
    for (int step = fromCurrent ? 0 : 1; step <= rows; ++step) {
        const int row = ((start + direction * step) % rows + rows) % rows;
        if (model_->matches(row, text)) {
            table_->setCurrentIndex(model_->index(row, 0));
            table_->scrollTo(table_->currentIndex(), QAbstractItemView::PositionAtCenter);
            int number = 0;
            for (int before = 0; before <= row; ++before)
                number += model_->matches(before, text) ? 1 : 0;
            findStatus_->setText(tr("%1 of %2").arg(number).arg(total));
            return;
        }
    }
}

// Asks for a date and jumps to the first line on or after it, as a visit
// Back can undo. The date field works as in a transaction: it starts at the
// selected line's date, the one-key shortcuts (t, m, h, y, r, + and -, [ ] and
// { }) change the date shown, short forms such as "5" and "12/5" are filled in
// from it, and F4 opens a calendar.
void MainWindow::goToDate()
{
    if (model_->transactions() == 0)
        return;
    const int row = std::max(currentLine(), 0);
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Go to Date"));
    auto* form = new QFormLayout(&dialog);
    auto* edit = new DateEdit(&dialog);
    edit->setDate(QDate::fromString(model_->line(row).date, Qt::ISODate));
    form->addRow(tr("&Date:"), edit);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QDate date = edit->date();
    if (!date.isValid()) {
        statusBar()->showMessage(tr("“%1” isn't a date.").arg(edit->text()), 5000);
        return;
    }
    const int target = model_->firstOnOrAfter(date.toString(Qt::ISODate));
    navigate(active_, model_->line(target).id());
}

// Follows the selected transaction's transfer. With one transfer line it
// jumps straight to the other side; with several, the Split window opens on
// the first so one can be chosen.
void MainWindow::followTransfer()
{
    const int row = currentLine();
    if (row < 0)
        return;
    const auto& parts = model_->line(row).parts;
    const auto first = std::find_if(parts.begin(), parts.end(), [](const auto& part) { return part.destination != 0; });
    if (first == parts.end()) {
        // Never guess the other side from amount, date or payee: stay put.
        if (model_->line(row).unpaired())
            statusBar()->showMessage(tr("This transfer's other side isn't linked. It's on the review list."));
        return;
    }
    if (model_->line(row).transfers() == 1) {
        navigate(first->destination, first->partner);
        return;
    }
    showSplit(row, static_cast<int>(first - parts.begin()), true);
}

// Opens the Split window on a transaction, with one of its lines selected:
// to edit its lines, or read-only for an investment action. Choosing an
// unchanged transfer line there follows it.
void MainWindow::showSplit(int row, int part, bool choosing)
{
    const int blank = model_->transactions();
    if (row < 0 && table_->currentIndex().row() == blank && !choosing)
        row = blank; // A new transaction can be split too.
    if (row < 0)
        return;
    const bool editing = !choosing && model_->splitEditable(row);
    // Copies: following a transfer reloads the model.
    const auto parts = model_->isBlank(row) ? std::vector<RegisterModel::Part>{} : model_->line(row).parts;
    if (editing)
        table_->commitField(); // The Split window starts from what's typed.
    std::unique_ptr<SplitDialog> dialog = editing ? std::make_unique<SplitDialog>(*model_, row, part, this)
                                                  : std::make_unique<SplitDialog>(model_->line(row), part, this);
    const bool accepted = dialog->exec() == QDialog::Accepted;
    if (accepted && dialog->chosen()) {
        // By its split ID: the window's rows needn't be the lines' order.
        const auto chosen = std::find_if(parts.begin(), parts.end(),
                                         [&](const auto& p) { return p.split == dialog->chosen(); });
        if (chosen != parts.end())
            navigate(chosen->destination, chosen->partner);
        return;
    }
    if (accepted && editing) {
        try {
            model_->setSplitLines(row, dialog->lines());
        } catch (const std::exception& error) {
            QMessageBox::warning(this, tr("Cannot split"), QString::fromUtf8(error.what()));
        }
    }
    table_->setFocus();
}

MainWindow::Visit MainWindow::current() const
{
    const auto row = currentLine();
    return {active_, row < 0 ? 0 : model_->line(row).id(), table_->verticalScrollBar()->value(), accounts_->hasFocus()};
}

bool MainWindow::showVisit(Visit visit)
{
    // Any account in the file can be opened, including one hidden from the
    // list, such as a closed account reached by following a transfer.
    const auto account = std::find_if(accountRows_.begin(), accountRows_.end(),
                                      [&](const AccountRow& row) { return row.id == visit.account; });
    if (account == accountRows_.end())
        return false;
    if (active_ != visit.account) {
        if (!table_->settle())
            return false;
        try {
            model_->load(*ledger_, visit.account);
        } catch (const std::exception& error) {
            QMessageBox::warning(this, tr("Cannot open account"), QString::fromUtf8(error.what()));
            return false;
        }
    }
    active_ = visit.account;
    refreshDownloads();
    if (!path_.isEmpty()) {
        QSettings settings;
        auto last = settings.value(QStringLiteral("lastAccounts")).toMap();
        last.insert(path_, active_);
        settings.setValue(QStringLiteral("lastAccounts"), last);
    }
    if (items_.contains(active_)) {
        accounts_->setCurrentItem(items_.at(active_));
    } else {
        accounts_->setCurrentItem(nullptr);
        accounts_->clearSelection();
    }
    title_->setText(account->group == 4 ? tr("%1 (closed)").arg(account->name) : account->name);
    const int row = visit.split ? model_->find(visit.split) : model_->rowCount() - 1;
    if (row >= 0) {
        table_->setCurrentIndex(model_->index(row, 0));
        table_->scrollTo(table_->currentIndex(), QAbstractItemView::PositionAtCenter);
    }
    if (visit.scroll >= 0)
        table_->verticalScrollBar()->setValue(visit.scroll);
    if (visit.inList)
        accounts_->setFocus();
    else
        table_->setFocus();
    QString message = tr("%1 transactions   •   Account balances as of %2")
                          .arg(model_->transactions()).arg(QDate::currentDate().toString(DateEdit::format()));
    if (row < 0 && visit.split) {
        message = tr("The selected line is unavailable.");
    } else if (row >= 0 && visit.split && model_->line(row).isSplit()) {
        // Arriving at one line of a split: say which.
        const auto& parts = model_->line(row).parts;
        for (size_t i = 0; i < parts.size(); ++i) {
            if (parts[i].split == visit.split) {
                message = tr("Line %1 of %2 in this split: %3 %4   (Ctrl+S shows the split)")
                              .arg(i + 1).arg(parts.size()).arg(parts[i].category, parts[i].amount);
            }
        }
    }
    statusBar()->showMessage(message);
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
    auto target = !split && positions_.contains(account) ? positions_.at(account) : Visit{account, split};
    target.inList = false; // Opening an account always lands in its register.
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

int MainWindow::currentLine() const
{
    const int row = table_->currentIndex().row();
    return row >= 0 && row < model_->transactions() ? row : -1;
}

// After a change: the account list's balances, and the status line's count.
std::vector<MainWindow::AccountRow> MainWindow::accountRowsOf(core::Database& db)
{
    const auto today = QDate::currentDate();
    const auto balances = core::accountBalances(db, std::chrono::year{today.year()} / today.month() / today.day());
    // Grouped as Quicken does; within a group by kind (checking before
    // cards, assets before debts), then name.
    auto query = db.prepare(
        "SELECT id, name, CASE WHEN closed THEN 4 WHEN kind IN ('bank', 'cash', 'credit_card') THEN 0 "
        "WHEN kind = 'investment' AND tax_treatment = 'taxable' THEN 1 WHEN kind = 'investment' THEN 2 ELSE 3 END "
        "FROM account ORDER BY 3, CASE kind WHEN 'bank' THEN 0 WHEN 'cash' THEN 1 WHEN 'credit_card' THEN 2 "
        "WHEN 'asset' THEN 3 WHEN 'liability' THEN 4 ELSE 5 END, name COLLATE NOCASE");
    std::vector<AccountRow> rows;
    while (query.step()) {
        const auto id = query.integer(0);
        rows.push_back({id, QString::fromStdString(query.text(1)), static_cast<int>(query.integer(2)), balances.at(id)});
    }
    return rows;
}

void MainWindow::updateHistory()
{
    if (!undo_ || !db_)
        return;
    // A draft comes first: Undo abandons it.
    const auto undo = core::nextUndo(*db_);
    const auto redo = core::nextRedo(*db_);
    const bool draft = model_->draftRow() >= 0;
    undo_->setEnabled(draft || undo);
    undo_->setText(draft  ? tr("&Undo Unrecorded Changes")
                   : undo ? tr("&Undo %1").arg(QString::fromStdString(undo->description))
                          : tr("&Undo"));
    redo_->setEnabled(bool(redo));
    redo_->setText(redo ? tr("&Redo %1").arg(QString::fromStdString(redo->description)) : tr("&Redo"));
    updateFeed(); // An undo or redo can change which feed accounts are new.
}

void MainWindow::undoOrRedo(bool undo)
{
    if (!ledger_)
        return;
    // A draft first: Undo abandons it, as Escape does; Redo asks, as leaving
    // the row does.
    if (undo && model_->draftRow() >= 0) {
        table_->discardDraft();
        statusBar()->showMessage(tr("Unrecorded changes abandoned."), 5000);
        updateHistory();
        return;
    }
    if (!undo) {
        // Asks about the row's changes first. Recording them is a new change,
        // after which nothing can be redone.
        const auto pending = core::nextRedo(*db_);
        if (!table_->settle())
            return;
        const auto still = core::nextRedo(*db_);
        if (!still || !pending || still->group != pending->group) {
            statusBar()->showMessage(tr("Recording that change means there's nothing to redo."), 5000);
            updateHistory();
            return;
        }
    }
    core::HistoryStep step;
    try {
        step = undo ? core::undo(*ledger_) : core::redo(*ledger_);
    } catch (const std::exception& error) {
        QMessageBox::warning(this, undo ? tr("Can't undo") : tr("Can't redo"), QString::fromUtf8(error.what()));
        updateHistory();
        return;
    }
    // Show where it happened: the first transaction it changed that's still
    // there, in this account if one is.
    qint64 account = 0, txn = 0;
    for (const auto id : step.transactions) {
        auto query = db_->prepare("SELECT account_id FROM txn WHERE id = ?1");
        query.bind(1, id);
        if (!query.step())
            continue;
        if (!txn || query.integer(0) == active_) {
            account = query.integer(0);
            txn = id;
        }
        if (account == active_)
            break;
    }
    const int row = table_->currentIndex().row();
    const int column = std::max(table_->currentIndex().column(), 0);
    try {
        accountRows_ = accountRowsOf(*db_);
        if (std::none_of(accountRows_.begin(), accountRows_.end(), [this](const AccountRow& r) { return r.id == active_; }))
            active_ = accountRows_.empty() ? 0 : accountRows_.front().id;
        model_->load(*ledger_, active_);
    } catch (const std::exception& error) {
        QMessageBox::warning(this, tr("Cannot open account"), QString::fromUtf8(error.what()));
    }
    fillAccounts();
    if (txn && account != active_) {
        auto first = db_->prepare("SELECT id FROM split WHERE txn_id = ?1 ORDER BY seq LIMIT 1");
        first.bind(1, static_cast<std::int64_t>(txn));
        navigate(account, first.step() ? first.integer(0) : 0);
    } else {
        const int at = txn ? model_->findTransaction(txn) : std::min(row, model_->rowCount() - 1);
        if (at >= 0) {
            table_->setCurrentIndex(model_->index(at, column));
            table_->scrollTo(table_->currentIndex());
        }
        table_->setFocus();
    }
    statusBar()->showMessage((undo ? tr("Undone: %1") : tr("Redone: %1")).arg(QString::fromStdString(step.description)));
    refreshDownloads();
    updateActions();
    updateHistory();
}

void MainWindow::refreshBalances()
{
    const auto today = QDate::currentDate();
    try {
        const auto balances = core::accountBalances(*db_, std::chrono::year{today.year()} / today.month() / today.day());
        for (AccountRow& row : accountRows_)
            row.balance = balances.at(row.id);
    } catch (const std::exception& error) {
        statusBar()->showMessage(tr("Balances couldn't be updated: %1").arg(QString::fromUtf8(error.what())));
        return;
    }
    const bool inList = accounts_->hasFocus();
    fillAccounts();
    if (!inList)
        table_->setFocus();
    statusBar()->showMessage(tr("%1 transactions   •   Account balances as of %2")
                                 .arg(model_->transactions()).arg(today.toString(DateEdit::format())));
    refreshDownloads();
    updateActions();
    updateHistory();
}

void MainWindow::reconcile(qint64 account)
{
    if (!ledger_ || !account || !table_->settle()) return;
    if (reconcile_) {
        reconcile_->raise();
        reconcile_->activateWindow();
        return;
    }
    try {
        reconcile_ = new ReconcileDialog(*ledger_,account,this,
            [this]{return table_->settle();},
            [this,account](qint64 txn){
                auto q=db_->prepare("SELECT id FROM split WHERE txn_id=?1 ORDER BY seq LIMIT 1");
                q.bind(1,static_cast<std::int64_t>(txn));
                navigate(account,q.step()?q.integer(0):0);
                const int row=model_->findTransaction(txn);
                if (row>=0) table_->setCurrentIndex(model_->index(row,0));
                table_->setFocus();
            },
            [this]{
                model_->load(*ledger_,active_);
                refreshBalances();
            });
        const auto row = std::find_if(accountRows_.begin(), accountRows_.end(),
                                      [account](const AccountRow& r) { return r.id == account; });
        if (row != accountRows_.end())
            reconcile_->setWindowTitle(tr("%1 — Reconcile").arg(row->name));
        reconcile_->setAttribute(Qt::WA_DeleteOnClose);
        connect(reconcile_,&QDialog::finished,this,[this]{reconcile_.clear();});
        reconcile_->show();
    } catch (const std::exception& error) {
        QMessageBox::warning(this,tr("Reconcile"),QString::fromUtf8(error.what()));
    }
}

void MainWindow::refreshStatementWarnings()
{
    QString warningText, bankText;
    if (auto warning=core::unbalancedStatement(*db_, active_, false))
        warningText=tr("Statement no longer balances. Difference %1")
            .arg(QString::fromStdString(core::Money::fromCents(warning->difference).toString()));
    statementWarning_->setText(warningText);
    statementWarning_->setVisible(!warningText.isEmpty());
    const auto checks = core::bankBalanceChecks(*db_, active_, true);
    if (!checks.empty()) {
        const auto& check = checks.front();
        const auto date = QDate::fromString(QString::fromStdString(check.date), Qt::ISODate).toString(DateEdit::format());
        if (check.bank == check.registerBalance) {
            bankText = tr("Matches the bank on %1").arg(date);
            if (!check.unclearedEntries.empty())
                bankText += tr(" · %1 entries not yet cleared (%2)")
                    .arg(check.unclearedEntries.size()).arg(QString::fromStdString(core::Money::fromCents(check.unclearedBalance).toString()));
        } else if (check.registerBalance + check.timingAdjustment == check.bank) {
            bankText = tr("Matches the bank on %1 after timing differences").arg(date);
            for (const auto& timing : check.timingDifferences)
                bankText += tr(" · %1 %2 %3 (bank posted %4)")
                    .arg(QString::fromStdString(timing.entry.date), QString::fromStdString(timing.entry.payee),
                         QString::fromStdString(core::Money::fromCents(timing.entry.amount).toString()),
                         QString::fromStdString(timing.posted));
        } else {
            const auto difference = core::Money::fromCents(check.registerBalance) - core::Money::fromCents(check.bank);
            bankText = tr("Register differs from the bank by %1 on %2")
                .arg(QString::fromStdString(difference.toString()), date);
        }
    }
    bankCheck_->setText(bankText);
    bankCheck_->setVisible(!bankText.isEmpty());
    bankDetails_->setVisible(!checks.empty());
}

void MainWindow::refreshDownloads()
{
    try {
        downloads_->reload(*db_, active_);
        refreshStatementWarnings();
        if (reconcile_)
            reconcile_->refresh();
    } catch (const std::exception& error) {
        downloads_->hide();
        statusBar()->showMessage(tr("Cannot show downloads: %1").arg(QString::fromUtf8(error.what())));
    }
}

void MainWindow::handleDownload(DownloadPanel::Action action, qint64 item)
{
    using Action = DownloadPanel::Action;
    if (blockedByFeed() || !ledger_ || !table_->settle())
        return;
    const int row = currentLine();
    qint64 txn = row < 0 ? 0 : model_->line(row).txn;
    try {
        switch (action) {
        case Action::Accept:
            for (const auto& s : core::suggestMatches(*db_, active_)) {
                if (s.feedItemId == item && s.duplicate &&
                    QMessageBox::question(this, tr("Possible duplicate"),
                        tr("Entry #%1 (%2, %3) already matches a download for this amount. Add another purchase?")
                            .arg(s.duplicate->txnId).arg(QString::fromStdString(s.duplicate->date),
                                                        QString::fromStdString(s.duplicate->payee)),
                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
                    return;
            }
            if (const auto partner = downloads_->partner(item))
                txn = core::acceptReviewed(*ledger_, item, partner);
            else {
                const auto details = downloads_->editAcceptance(*ledger_, item);
                if (!details)
                    return;
                txn = core::acceptReviewed(*ledger_, item, std::nullopt, *details);
            }
            break;
        case Action::RejectTransfer:
            core::rejectTransfer(*ledger_, item, downloads_->partner(item).value());
            break;
        case Action::Match:
            if (!downloads_->chooseMatch(*ledger_, item))
                return;
            break;
        case Action::All: {
            const auto suggestions = core::suggestMatches(*db_, active_);
            const auto eligible = std::count_if(suggestions.begin(), suggestions.end(), [](const auto& s) {
                return s.transfer || s.outcome == core::MatchOutcome::Suggested;
            });
            if (!eligible)
                return;
            if (QMessageBox::question(this, tr("Accept all downloads"),
                    tr("Accept %1 downloaded transactions with clear matches or transfers?").arg(eligible),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
                return;
            core::acceptAll(*ledger_, active_);
            break;
        }
        case Action::Ignore: core::ignore(*ledger_, item); break;
        case Action::Restore: core::restore(*ledger_, item); break;
        case Action::Unmatch: core::unmatch(*ledger_, txn); break;
        case Action::Rules:
            if (!downloads_->editRules(*ledger_))
                return;
            break;
        case Action::ReviewConflict:
            if (!downloads_->reviewConflict(*ledger_, item))
                return;
            break;
        case Action::FinishLater:
            downloads_->hide();
            table_->setFocus();
            return;
        }
        if (action == Action::RejectTransfer || action == Action::Ignore || action == Action::Restore || action == Action::Rules || action == Action::ReviewConflict) {
            refreshDownloads();
            updateHistory();
        } else {
            model_->load(*ledger_, active_);
            refreshDownloads();
            const int at = txn ? model_->findTransaction(txn) : model_->transactions();
            table_->setCurrentIndex(model_->index(at, RegisterModel::Date));
            refreshBalances();
        }
        if (downloads_->isVisible() && action != Action::Rules)
            downloads_->focusList();
        else
            table_->setFocus();
    } catch (const std::exception& error) {
        refreshDownloads();
        QMessageBox::warning(this, tr("Downloaded"), QString::fromUtf8(error.what()));
    }
}

void MainWindow::updateActions()
{
    reconcileAction_->setEnabled(active_ != 0);
    back_->setEnabled(!past_.empty());
    forward_->setEnabled(!future_.empty());
    const int row = currentLine();
    transfer_->setEnabled(row >= 0 && (model_->line(row).transfers() > 0 || model_->line(row).unpaired()));
    // A new transaction, in the blank row, can be split too.
    const int current = table_->currentIndex().row();
    split_->setEnabled(row >= 0 || (current >= 0 && model_->isBlank(current) && model_->splitEditable(current)));
    remove_->setEnabled(row >= 0);
    unmatch_->setEnabled(row >= 0 && model_->line(row).matched && model_->line(row).cleared != 2);
}
// Whether downloading makes sense, and the notice of new accounts.
void MainWindow::updateFeed()
{
    if (!feedNotice_)
        return;
    const bool ready = ledger_ && !path_.isEmpty();
    downloads_->setEnabled(!feedBusy_);
    feedReview_->setEnabled(!feedBusy_);
    if (connectionsAction_)
        connectionsAction_->setEnabled(ready && !feedBusy_);
    if (downloadFeed_)
        downloadFeed_->setEnabled(ready && !feedBusy_);
    std::size_t fresh = 0;
    std::size_t skipped = 0;
    std::size_t recoverable = 0;
    if (ready) {
        try {
            for (const auto& [id, entry] : cached_)
                fresh += ConnectAccountsDialog::newCount(*ledger_, entry.batch);
            for (const auto& [id, entry] : cached_)
                for (const auto& [account, items] : entry.stored.skippedByAccount)
                    skipped += items.count;
            const auto today = feedclient::dateOf(QDate::currentDate());
            const auto reach = feedclient::dateOf(QDate::currentDate().addDays(1 - core::kSimpleFinReachDays));
            for (const auto& request : core::feedRequests(*db_, today))
                recoverable += core::feedLinksNeedingRecovery(*db_, request.connection.id, today, reach).size();
        } catch (const std::exception&) {
            fresh = 0;
        }
    }
    if (connectionsWindow_)
        connectionsWindow_->setBusy(feedBusy_);
    feedNotice_->setVisible(fresh > 0 || skipped > 0 || recoverable > 0);
    feedNoticeText_->setText(recoverable > 0
        ? tr("%n account(s) can include earlier downloads.", nullptr, static_cast<int>(recoverable))
        : fresh > 0 ? tr("SimpleFIN has %n new account(s).", nullptr, static_cast<int>(fresh))
                    : tr("%n earlier download(s) can be included.", nullptr, static_cast<int>(skipped)));
    feedReview_->setText((skipped > 0 || recoverable > 0) && fresh == 0 ? tr("Include earlier…") : tr("Review…"));
}

void MainWindow::connectSimpleFin()
{
    if (blockedByFeed())
        return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Add connection"), tr("Name this connection"),
                                               QLineEdit::Normal, tr("SimpleFIN"), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    const QString token = QInputDialog::getText(this, tr("Connect to SimpleFIN"),
                                                tr("Paste the setup token from your SimpleFIN account. It works once, "
                                                   "and what it returns is kept in the system's credential store, "
                                                   "never in your ledger."),
                                                QLineEdit::Password, {}, &ok).trimmed();
    if (!ok || token.isEmpty() || feedBusy_ || !ledger_ || path_.isEmpty())
        return;
    // A new claim is a new connection, with an ID and a credential name of its own.
    core::FeedConnection connection;
    try {
        connection = core::newFeedConnection(*db_, core::kSimpleFinProvider, QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString());
        connection.name = name.toStdString();
    } catch (const std::exception& failure) {
        QMessageBox::warning(this, tr("Connect to SimpleFIN"), QString::fromUtf8(failure.what()));
        return;
    }
    feedBusy_ = true;
    updateFeed();
    statusBar()->showMessage(tr("Connecting to SimpleFIN…"));
    auto error = std::make_shared<QString>();
    const auto claim = feed_.claim;
    const std::string secret = token.toStdString();
    auto* thread = QThread::create([error, claim, connection, secret] {
        try {
            claim(connection, secret);
        } catch (const std::exception& failure) {
            *error = QString::fromUtf8(failure.what());
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, error, connection] {
        if (error->isEmpty()) {
            try {
                core::addFeedConnection(*ledger_, connection);
            } catch (const std::exception& failure) {
                *error = QString::fromUtf8(failure.what());
                // This job still owns the session until the blocking OS
                // credential removal has finished on its own worker.
                auto* cleanup = QThread::create([forget = feed_.forget, connection, error] {
                    try {
                        if (forget)
                            forget(connection);
                    } catch (const std::exception&) {
                        *error += tr(" The unused SimpleFIN credential could not be removed.");
                    }
                });
                cleanup->setParent(this);
                connect(cleanup, &QThread::finished, cleanup, &QObject::deleteLater);
                connect(cleanup, &QThread::finished, this, [this, error] {
                    feedBusy_ = false;
                    updateFeed();
                    statusBar()->clearMessage();
                    QMessageBox::warning(this, tr("Connect to SimpleFIN"), *error);
                });
                cleanup->start();
                return;
            }
        }
        feedBusy_ = false;
        updateFeed();
        if (!error->isEmpty()) {
            statusBar()->clearMessage();
            QMessageBox::warning(this, tr("Connect to SimpleFIN"), *error);
            return;
        }
        if (connectionsWindow_)
            connectionsWindow_->refresh();
        statusBar()->showMessage(tr("Connected to SimpleFIN."), 5000);
        downloadNow(true, false, {connection.id}); // Then the person chooses what each account is
    });
    thread->setParent(this);
    thread->start();
}

void MainWindow::openConnections(const std::string& provider, bool newAccountsOnly,
                                const std::string& externalAccountId)
{
    if (!ledger_ || path_.isEmpty())
        return;
    if (!connectionsWindow_) {
        auto* dialog = new ConnectionsDialog(*db_, *ledger_, cached_, feed_.credentialState, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connectionsWindow_ = dialog;
        connect(dialog, &ConnectionsDialog::addRequested, this, &MainWindow::connectSimpleFin);
        connect(dialog, &ConnectionsDialog::downloadRequested, this, [this](const QString& id) {
            downloadNow(false, false, {id.toStdString()});
        });
        connect(dialog, &ConnectionsDialog::replaceTokenRequested, this, [this](const QString& id) {
            replaceFeedToken(id.toStdString());
        });
        connect(dialog, &ConnectionsDialog::disconnectRequested, this, [this](const QString& id) {
            disconnectFeed(id.toStdString());
        });
        connect(dialog, &ConnectionsDialog::backgroundPreferenceRequested, this, &MainWindow::backgroundPreference);
        connect(dialog, &ConnectionsDialog::historyChanged, this, &MainWindow::updateHistory);
        connect(dialog, &ConnectionsDialog::accountChoicesSaved, this,
                [this](const QString& connectionId, bool linked, const QString& recovery) {
            try {
                accountRows_ = accountRowsOf(*db_);
                fillAccounts();
                if (!active_ && !accountRows_.empty()) showVisit({accountRows_.front().id});
                refreshDownloads();
                updateHistory();
                const auto id = connectionId.toStdString();
                if (!recovery.isEmpty()) {
                    const auto picked = QDate::fromString(recovery, Qt::ISODate);
                    downloadNow(false, false, {id}, feedclient::dateOf(picked));
                } else if (linked) {
                    downloadNow(false, true, {id});
                }
            } catch (const std::exception& error) {
                statusBar()->showMessage(QString::fromUtf8(error.what()));
            }
        });
        connect(dialog, &ConnectionsDialog::recoveryIncluded, this, [this](const QString& connectionId, const QString& date) {
            const auto picked = QDate::fromString(date, Qt::ISODate);
            if (picked.isValid()) downloadNow(false, false, {connectionId.toStdString()}, feedclient::dateOf(picked));
        });
    }
    connectionsWindow_->refresh();
    if (!externalAccountId.empty() && !provider.empty())
        connectionsWindow_->showFeedAccount(provider, externalAccountId);
    else if (newAccountsOnly && !provider.empty())
        connectionsWindow_->showNewAccounts(provider);
    connectionsWindow_->show();
    connectionsWindow_->raise();
    connectionsWindow_->activateWindow();
}

void MainWindow::replaceFeedToken(const std::string& provider)
{
    if (blockedByFeed() || !ledger_ || path_.isEmpty()) return;
    const auto entries = core::feedConnections(*db_);
    const auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& item) {
        return item.connection.id == provider && item.connection.active;
    });
    if (found == entries.end()) return;
    bool accepted = false;
    const auto token = QInputDialog::getText(this, tr("Replace SimpleFIN token"),
        tr("Paste a new setup token. The connection and its account links will be kept."),
        QLineEdit::Password, {}, &accepted).trimmed();
    if (!accepted || token.isEmpty()) return;
    core::FeedConnection temporary = found->connection;
    temporary.credentialName += "/replace-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    feedBusy_ = true;
    updateFeed();
    statusBar()->showMessage(tr("Replacing connection token…"));
    auto error = std::make_shared<QString>();
    const auto claim = feed_.claim;
    const auto replace = feed_.replaceCredential;
    const auto forget = feed_.forget;
    const auto secret = token.toStdString();
    auto* thread = QThread::create([error, claim, replace, forget, connection = found->connection, temporary, secret] {
        bool claimed = false;
        try {
            if (!claim || !replace)
                throw core::FeedError("Token replacement isn't available.");
            claim(temporary, secret);
            claimed = true;
            replace(connection, temporary);
        } catch (const std::exception& failure) {
            *error = QString::fromUtf8(failure.what());
            if (claimed && forget) {
                try { forget(temporary); }
                catch (const std::exception&) { *error += tr(" The temporary credential could not be removed."); }
            }
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, error, provider] {
        feedBusy_ = false;
        statusBar()->clearMessage();
        if (error->isEmpty()) {
            core::recordFeedFailure(*db_, provider, core::FeedFailure::None);
            statusBar()->showMessage(tr("Connection token replaced. Links and history were kept."), 8000);
        } else {
            QMessageBox::warning(this, tr("Can't replace token"), *error);
        }
        if (connectionsWindow_) connectionsWindow_->refresh();
        updateFeed();
    });
    thread->setParent(this);
    thread->start();
}

// Hold a request snapshot only. No network worker touches the open ledger.
void MainWindow::downloadNow(bool thenReview, bool older, const std::vector<std::string>& only,
                             std::optional<core::Date> from)
{
    if (!ledger_ || path_.isEmpty() || feedBusy_)
        return;
    std::vector<core::FeedRequest> requests;
    try {
        const auto today = QDate::currentDate();
        requests = core::feedRequests(*db_, feedclient::dateOf(today));
        if (!only.empty())
            std::erase_if(requests, [&](const auto& r) {
                return std::find(only.begin(), only.end(), r.connection.id) == only.end();
            });
        if (requests.empty()) {
            QMessageBox::information(this, tr("Download"), tr("Add a connection first (Online → Connections)."));
            return;
        }
        if (older) {
            auto start = db_->prepare("SELECT min(start_date) FROM feed_link WHERE provider=?1");
            start.bind(1, only.front());
            if (!start.step() || start.isNull(0))
                return;
            auto& request = requests.front();
            request.first = feedclient::dateOf(std::max(today.addDays(1 - core::kSimpleFinReachDays),
                QDate::fromString(QString::fromStdString(start.text(0)), Qt::ISODate)));
            request.last = core::Date{std::chrono::sys_days{cached_.at(only.front()).first} - std::chrono::days{1}};
            // Even when the cache already covers this date, run the store path
            // so newly eligible cached items are recovered. The one-day fetch
            // is harmless and the transaction IDs keep the merge idempotent.
            if (request.first > request.last)
                request.last = request.first;
        }
        if (from && !requests.empty()) {
            requests.front().first = std::max(*from, feedclient::dateOf(today.addDays(1 - core::kSimpleFinReachDays)));
            requests.front().last = feedclient::dateOf(today);
        }
    } catch (const std::exception& e) {
        QMessageBox::warning(this, tr("Download"), QString::fromUtf8(e.what()));
        return;
    }
    feedBusy_ = true;
    updateFeed();
    statusBar()->showMessage(tr("Downloading from SimpleFIN…"));
    auto result = std::make_shared<feedclient::Summary>();
    auto* thread = QThread::create([result, requests, fetch = feed_.download] {
        result->errors = feedclient::fetchEach(requests, fetch, [&](const auto& request, auto download) {
            result->deliveries.push_back({std::move(download.batch), request.first, {}});
        }, [&](const auto& request, auto failure) {
            result->failures.emplace_back(request.connection.id, failure);
        });
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, result, thenReview, older, only] {
        feedBusy_ = false;
        for (const auto& [provider, failure] : result->failures)
            core::recordFeedFailure(*db_, provider, failure);
        std::erase_if(result->deliveries, [&](auto& delivery) {
            try {
                auto& batch = delivery.batch;
                if (older)
                    batch = mergeCachedItems(std::move(batch), cached_.at(only.front()).batch);
                delivery.stored = core::storeDownload(*db_, batch);
                return false;
            } catch (const std::exception&) {
                result->errors << tr("A download could not be stored.");
                core::recordFeedFailure(*db_, delivery.batch.provider, core::FeedFailure::DownloadFailed);
                return true;
            }
        });
        const bool success = !result->deliveries.empty();
        showDownloads(*result, false);
        if (thenReview && success)
            reviewNewAccounts(only.size() == 1 ? only.front() : std::string{});
    });
    thread->setParent(this);
    thread->start();
}

void MainWindow::showDownloads(feedclient::Summary& summary, bool startup)
{
    QString message = summary.message(*db_);
    bool empty = true;
    std::vector<std::pair<std::string, core::FeedAccountLink>> staleLinks;
    for (auto& delivery : summary.deliveries) {
        const auto id = delivery.batch.provider;
        empty = empty && delivery.batch.accounts.empty();
        for (const auto& link : delivery.stored.staleLinks)
            staleLinks.emplace_back(id, link);
        if (startup && cached_.contains(id)) {
            const auto& previous = cached_.at(id);
            delivery.batch = mergeCachedItems(std::move(delivery.batch), previous.batch);
            delivery.first = std::min(previous.first, delivery.first);
        }
        cached_[id] = std::move(delivery);
    }
    refreshDownloads();
    updateFeed();
    if (connectionsWindow_)
        connectionsWindow_->refresh();
    if (!staleLinks.empty()) {
        QString names;
        for (const auto& [provider, link] : staleLinks) {
            Q_UNUSED(provider);
            names += (names.isEmpty() ? QString() : QStringLiteral(", ")) + QString::fromStdString(link.accountName);
        }
        const auto answer = QMessageBox::question(this, tr("Provider accounts changed"),
            tr("SimpleFIN no longer reports these linked accounts: %1. Review their links in Connections now?").arg(names),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (answer == QMessageBox::Yes)
            openConnections(staleLinks.front().first, false, staleLinks.front().second.externalId);
    }
    if (!startup && summary.deliveries.empty() && !summary.errors.empty()) {
        statusBar()->clearMessage();
        QMessageBox::warning(this, tr("Download from SimpleFIN"), message);
        return;
    }
    if (!startup && message.isEmpty())
        message = empty ? tr("SimpleFIN returned no accounts.") : tr("No new downloads.");
    if (!message.isEmpty())
        statusBar()->showMessage(message, 15000);
}

void MainWindow::reviewNewAccounts(const std::string& only)
{
    if (!ledger_ || path_.isEmpty() || feedBusy_)
        return;
    if (cached_.empty()) {
        const auto today = feedclient::dateOf(QDate::currentDate());
        const auto reach = feedclient::dateOf(QDate::currentDate().addDays(1 - core::kSimpleFinReachDays));
        const auto requests = core::feedRequests(*db_, today);
        const bool recoverable = std::any_of(requests.begin(), requests.end(), [&](const auto& request) {
            return !core::feedLinksNeedingRecovery(*db_, request.connection.id, today, reach).empty();
        });
        if (requests.empty() || recoverable)
            openConnections();
        else
            downloadNow(true);
        return;
    }
    std::string provider = only;
    bool hasNew = false;
    if (provider.empty()) {
        for (const auto& [id, entry] : cached_) {
            if (ConnectAccountsDialog::newCount(*ledger_, entry.batch) > 0) {
                if (hasNew) { provider.clear(); break; }
                provider = id;
                hasNew = true;
            }
        }
    } else if (const auto found = cached_.find(provider); found != cached_.end()) {
        hasNew = ConnectAccountsDialog::newCount(*ledger_, found->second.batch) > 0;
    }
    openConnections(provider, hasNew);
}

void MainWindow::backgroundPreference()
{
    if (path_.isEmpty() || blockedByFeed())
        return;
    const auto job = feedclient::dailySchedule(path_, {});
    QSettings settings;
    const QString key = QStringLiteral("daily/") + job.name;
    const QTime saved = settings.value(key).toTime();
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Background downloads"));
    QFormLayout form(&dialog);
    QCheckBox enabled(tr("Download in the background daily at"));
    enabled.setChecked(saved.isValid());
    QTimeEdit time(saved.isValid() ? saved : QTime(6, 0));
    time.setDisplayFormat(QStringLiteral("HH:mm"));
    time.setEnabled(enabled.isChecked());
    connect(&enabled, &QCheckBox::toggled, &time, &QTimeEdit::setEnabled);
    form.addRow(&enabled, &time);
    QLabel info(feedclient::dailySchedule(path_, saved).description());
    info.setTextFormat(Qt::PlainText);
    info.setWordWrap(true);
    form.addRow(&info);
    QFile lastRun(feedclient::inboxPath(path_) + QStringLiteral("/log.txt"));
    if (lastRun.open(QIODevice::ReadOnly)) {
        auto lines = QString::fromUtf8(lastRun.readAll()).split(u'\n', Qt::SkipEmptyParts);
        if (!lines.isEmpty()) {
            QLabel result(tr("Last background run: %1").arg(lines.back()));
            result.setTextFormat(Qt::PlainText);
            result.setWordWrap(true);
            form.addRow(&result);
        }
    }
    QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(&buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form.addRow(&buttons);
    if (!dialog.exec() || (!enabled.isChecked() && !saved.isValid()))
        return;
    const auto next = feedclient::dailySchedule(path_, enabled.isChecked() ? time.time() : QTime());
    try {
        feedclient::registerSchedule(next, feed_.schedule);
        if (next.time.isValid())
            settings.setValue(key, next.time);
        else
            settings.remove(key);
        statusBar()->showMessage(next.description().section(u'\n', 0, 0), 15000);
    } catch (const std::exception& e) {
        QMessageBox::warning(this, tr("Background downloads"), QString::fromUtf8(e.what()));
    }
}

void MainWindow::disconnectFeed(const std::string& provider)
{
    if (blockedByFeed() || path_.isEmpty() || !table_->settle())
        return;
    const auto all = core::feedConnections(*db_);
    const auto selected = std::find_if(all.begin(), all.end(), [&](const auto& info) {
        return info.connection.id == provider && info.connection.active;
    });
    if (selected == all.end()) return;
    const auto connection = selected->connection;
    const auto displayName = QString::fromStdString(connection.name);
    QMessageBox confirm(QMessageBox::Question, tr("Disconnect"),
        tr("Disconnect %1? This removes the local credential and stops downloads. Your history, links and matches stay. "
           "This cannot be undone. Reconnecting requires a new setup token.<br><br>"
           "The provider keeps data until you delete the connection on its site. MX removes associated data within "
           "two weeks of deletion. <a href=\"https://beta-bridge.simplefin.org/info/privacy\">SimpleFIN privacy policy</a>")
           .arg(displayName.toHtmlEscaped()), QMessageBox::Yes | QMessageBox::No, this);
    confirm.setTextFormat(Qt::RichText);
    confirm.setDefaultButton(QMessageBox::No);
    if (confirm.exec() != QMessageBox::Yes)
        return;
    feedBusy_ = true;
    updateFeed();
    auto failed = std::make_shared<bool>(false);
    auto* thread = QThread::create([failed, connection, path = path_, forget = feed_.forget] {
        try {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            core::disconnectFeed(ledger, connection, forget);
        } catch (const std::exception&) {
            *failed = true;
        }
    });
    thread->setParent(this);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, connection, failed] {
        feedBusy_ = false;
        if (*failed)
            QMessageBox::warning(this, tr("Disconnect"), tr("Could not disconnect. Check the credential store and try again."));
        else {
            cached_.erase(connection.id);
            statusBar()->showMessage(tr("Disconnected. Local history was kept."), 8000);
        }
        if (connectionsWindow_) connectionsWindow_->refresh();
        updateFeed();
        updateHistory();
    });
    thread->start();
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

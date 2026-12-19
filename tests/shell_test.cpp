// SPDX-License-Identifier: GPL-3.0-or-later
#include "accountdialog.h"
#include "connectdialog.h"
#include "connectionsdialog.h"
#include "dateedit.h"
#include "mainwindow.h"
#include "newledgerdialog.h"
#include "registermodel.h"
#include "registerview.h"
#include "core/import_file.h"
#include "core/entry.h"
#include "core/history.h"
#include "core/ledger.h"
#include "core/feed.h"
#include "core/schema.h"

#include <functional>
#include <memory>
#include <thread>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QDate>
#include <QDateTime>
#include <QDateEdit>
#include <QDir>
#include <QInputDialog>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QSemaphore>
#include <QStatusBar>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QScopeGuard>
#include <array>
#include <atomic>
#include <map>
#include <QTimer>
#include <QTreeWidget>

// Where the keyboard is in the register: the table, or the field open in it.
static bool inRegister(QWidget* table)
{
    auto* focus = QApplication::focusWidget();
    return focus && (focus == table || table->isAncestorOf(focus));
}

// What a key typed now goes to, if it's in the register; else the table.
static QWidget* focused(QWidget* table)
{
    return inRegister(table) ? QApplication::focusWidget() : table;
}

class ShellTest : public QObject {
    Q_OBJECT
private slots:
    // Every test's windows save their state to a throwaway folder, never to
    // the machine's own settings (the registry, on Windows).
    void initTestCase()
    {
        QVERIFY(settings_.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("ShellTest"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_.path());
        // Tests that don't test the warnings before recording (old dates, a
        // reused check number, a reconciled transaction) record anyway.
        QObject::connect(&recordAnyway_, &QTimer::timeout, [this] {
            if (!answerWarnings_)
                return;
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                box && box->objectName() == QStringLiteral("recordWarning"))
                for (auto* button : box->buttons())
                    if (box->buttonRole(button) == QMessageBox::AcceptRole)
                        button->click();
        });
        recordAnyway_.start(5);
    }

    // Every locale's date format reads back as the date it shows.
    void dateFormatsReadBack()
    {
        int iso = 0;
        const auto locales = QLocale::matchingLocales(QLocale::AnyLanguage, QLocale::AnyScript, QLocale::AnyTerritory);
        for (const QLocale& locale : locales) {
            const QString format = DateEdit::formatFor(locale);
            iso += format == QStringLiteral("yyyy-MM-dd");
            for (const QDate date : {QDate(2026, 3, 9), QDate(2001, 11, 30)}) {
                QVERIFY2(DateEdit::read(date.toString(format), format) == date,
                         qPrintable(locale.name() + QStringLiteral(": ") + format));
            }
        }
        qInfo("%lld locales, %d use ISO dates", static_cast<long long>(locales.size()), iso);
    }

    // File: New, Open, Import (not yet), the recent ledgers, and Exit.
    void fileMenu()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        MainWindow window;
        window.show();
        QCOMPARE(menuItems(window), (QStringList{"&New…", "&Open…", "|", "&Import…", "|", "|", "E&xit"}));
        QMenu* online = nullptr;
        for (auto* menu : window.menuBar()->findChildren<QMenu*>(Qt::FindDirectChildrenOnly))
            if (menu->title() == QStringLiteral("&Online")) online = menu;
        QVERIFY(online);
        QStringList onlineItems;
        for (auto* action : online->actions()) onlineItems << action->text();
        QCOMPARE(onlineItems, (QStringList{"&Download Now", "&Connections…"}));
        QCOMPARE(window.findChild<QAction*>(QStringLiteral("downloadNow"))->shortcut(),
                 QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_D));
        QVERIFY(window.findChild<QAction*>(QStringLiteral("connections")));
        QVERIFY(!window.findChild<QAction*>(QStringLiteral("importTransactions"))->isEnabled());
        QVERIFY(window.findChild<QAction*>(QStringLiteral("newLedger"))->shortcut().isEmpty());
        QCOMPARE(window.findChild<QAction*>(QStringLiteral("openLedger"))->shortcut(), QKeySequence(QKeySequence::Open));

        // New, empty, in a folder that doesn't exist yet.
        const auto folder = dir.filePath(QStringLiteral("Ledgers/Family"));
        QVERIFY(create(window, QStringLiteral("Fresh start"), folder));
        const auto fresh = QDir(folder).filePath(QStringLiteral("Fresh start.hasten"));
        QVERIFY(QFile::exists(fresh));
        QVERIFY(window.windowTitle().contains(QStringLiteral("Fresh start.hasten")));
        QCOMPARE(window.findChild<RegisterView*>()->model()->rowCount(), 0);
        QCOMPARE(window.findChild<QTreeWidget*>()->topLevelItemCount(), 0);
        QCOMPARE(window.findChild<QLabel*>(QStringLiteral("registerTitle"))->text(), QStringLiteral("No accounts yet"));
        {
            core::Database db(fresh.toStdString(), core::Database::Mode::Inspect);
            QCOMPARE(db.queryInt("PRAGMA user_version"), static_cast<std::int64_t>(core::kSchemaVersion));
            QCOMPARE(db.queryInt("SELECT count(*) FROM account"), 0);
        }
        // Recent ledgers appear without ".hasten", the open one ticked, the
        // full path as a tip.
        QCOMPARE(menuItems(window),
                 (QStringList{"&New…", "&Open…", "|", "&Import…", "|", "|", "&1 Fresh start ✓", "|", "E&xit"}));
        QCOMPARE(recent(window, 0)->toolTip(), QDir::toNativeSeparators(QFileInfo(fresh).canonicalFilePath()));

        // A name already used in that folder is refused; the file is untouched.
        const auto contents = [&fresh] {
            QFile file(fresh);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
        };
        const auto before = contents();
        QVERIFY(!before.isEmpty());
        QVERIFY(!create(window, QStringLiteral("Fresh start.hasten"), folder, QStringLiteral("already exists")));
        QCOMPARE(contents(), before);

        // Two files with one name show their folders. "&" shows as itself.
        QVERIFY(create(window, QStringLiteral("Mom & Dad"), folder));
        QVERIFY(create(window, QStringLiteral("Mom & Dad"), dir.filePath(QStringLiteral("Archive"))));
        QCOMPARE(menuItems(window).mid(6, 3), (QStringList{"&1 Mom && Dad (Archive) ✓", "&2 Mom && Dad (Family)",
                                                           "&3 Fresh start"}));
        // Choosing one opens it and moves it to the top.
        recent(window, 2)->trigger();
        QVERIFY(window.windowTitle().contains(QStringLiteral("Fresh start.hasten")));
        QCOMPARE(menuItems(window).mid(6, 3), (QStringList{"&1 Fresh start ✓", "&2 Mom && Dad (Archive)",
                                                           "&3 Mom && Dad (Family)"}));
        // Two with one name in folders that share a name too show as much
        // of the folder as tells them apart.
        QVERIFY(create(window, QStringLiteral("Mom & Dad"), dir.filePath(QStringLiteral("Old/Family"))));
        const auto native = [](const char* text) { return QDir::toNativeSeparators(QString::fromUtf8(text)); };
        QCOMPARE(menuItems(window).mid(6, 4),
                 (QStringList{"&1 Mom && Dad (" + native("Old/Family") + ") ✓", "&2 Fresh start",
                              "&3 Mom && Dad (Archive)", "&4 Mom && Dad (" + native("Ledgers/Family") + ")"}));
        // A ledger that can't be opened isn't ticked: the open one stays ticked.
        {
            QFile broken(QDir(dir.filePath(QStringLiteral("Archive"))).filePath(QStringLiteral("Mom & Dad.hasten")));
            QVERIFY(broken.open(QIODevice::WriteOnly | QIODevice::Truncate));
            broken.write(QByteArray(8192, 'x'));
        }
        QString warning;
        QTimer::singleShot(0, [&warning] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                warning = box->text();
                box->accept();
            }
        });
        recent(window, 2)->trigger();
        QVERIFY(!warning.isEmpty());
        QCOMPARE(menuItems(window).mid(6, 4),
                 (QStringList{"&1 Mom && Dad (" + native("Old/Family") + ") ✓", "&2 Fresh start",
                              "&3 Mom && Dad (Archive)", "&4 Mom && Dad (" + native("Ledgers/Family") + ")"}));
        QVERIFY(!recent(window, 2)->isChecked() && recent(window, 0)->isChecked());
        // At most nine.
        for (int i = 0; i < 10; ++i)
            QVERIFY(create(window, QStringLiteral("Year %1").arg(2015 + i), folder));
        QCOMPARE(menuItems(window).mid(6, 10).filter(QRegularExpression(QStringLiteral("^&\\d "))).size(), 9);
        QCOMPARE(menuItems(window)[6], QStringLiteral("&1 Year 2024 ✓"));
        QCOMPARE(menuItems(window)[14], QStringLiteral("&9 Year 2016"));

        // A missing ledger offers to leave the list.
        QVERIFY(QFile::remove(QDir(folder).filePath(QStringLiteral("Year 2020.hasten"))));
        QString question;
        QTimer::singleShot(0, [&question] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                question = box->text();
                box->button(QMessageBox::Yes)->click();
            }
        });
        recent(window, 4)->trigger();
        QVERIFY2(question.contains(QStringLiteral("Year 2020.hasten")), qPrintable(question));
        QVERIFY(window.windowTitle().contains(QStringLiteral("Year 2024.hasten")));
        QVERIFY(!menuItems(window).join(u'\n').contains(QStringLiteral("Year 2020")));
        QCOMPARE(menuItems(window)[6], QStringLiteral("&1 Year 2024 ✓"));

        // The next launch reopens the most recent ledger. This window lets it
        // go first, as quitting would.
        QVERIFY(window.openLedger({}));
        MainWindow next;
        QVERIFY(next.windowTitle().contains(QStringLiteral("Sample accounts")));
        next.openLast();
        QVERIFY(next.windowTitle().contains(QStringLiteral("Year 2024.hasten")));
    }

    // Right-clicking an account offers Details…, a read-only summary.
    void accountDetails()
    {
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* tree = window.findChild<QTreeWidget*>();
        const auto details = [&](const QString& name) -> QPointer<AccountDialog> {
            const auto found = tree->findItems(name, Qt::MatchExactly | Qt::MatchRecursive);
            if (found.size() != 1)
                return {};
            bool offered = false;
            QTimer::singleShot(0, [&offered] {
                if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
                    for (auto* action : menu->actions())
                        if (action->objectName() == QStringLiteral("accountDetails")) {
                            offered = action->text() == QStringLiteral("&Details…");
                            menu->close();
                            action->trigger();
                        }
                }
            });
            emit tree->customContextMenuRequested(tree->visualItemRect(found.first()).center());
            return offered ? window.findChild<AccountDialog*>() : nullptr;
        };
        const auto field = [](AccountDialog* dialog, const char* name) {
            auto* label = dialog->findChild<QLabel*>(QString::fromLatin1(name));
            return label ? label->text() : QStringLiteral("(missing)");
        };

        QPointer<AccountDialog> checking = details(QStringLiteral("Checking"));
        QVERIFY(checking);
        QCOMPARE(field(checking, "detailName"), QStringLiteral("Checking"));
        QCOMPARE(field(checking, "detailType"), QStringLiteral("Bank"));
        QCOMPARE(field(checking, "detailStatus"), QStringLiteral("Open"));
        QCOMPARE(field(checking, "detailCount"), QStringLiteral("6"));
        QCOMPARE(field(checking, "detailDates"),
                 QStringLiteral("%1 to %2").arg(QDate(2026, 1, 2).toString(DateEdit::format()),
                                                QDate(2026, 1, 20).toString(DateEdit::format())));
        QCOMPARE(field(checking, "detailReconciled"), QStringLiteral("Never"));
        // The balance agrees with the account bar's.
        const auto bar = tree->findItems(QStringLiteral("Checking"), Qt::MatchExactly | Qt::MatchRecursive).first();
        QCOMPARE(field(checking, "detailBalance"), bar->text(1));
        // Nothing in it can be edited.
        QVERIFY(checking->findChildren<QLineEdit*>().isEmpty());
        checking->close();
        QTRY_VERIFY(checking.isNull());

        QPointer<AccountDialog> retirement = details(QStringLiteral("401(k)"));
        QVERIFY(retirement);
        QCOMPARE(field(retirement, "detailType"), QStringLiteral("Investment, tax-deferred"));
        retirement->close();
        QTRY_VERIFY(retirement.isNull());

        // A heading isn't an account: no menu.
        const auto heading = tree->topLevelItem(0);
        bool shown = false;
        QTimer::singleShot(0, [&shown] {
            if (auto* menu = QApplication::activePopupWidget()) {
                shown = true;
                menu->close();
            }
        });
        emit tree->customContextMenuRequested(tree->visualItemRect(heading).center());
        QCoreApplication::processEvents();
        QVERIFY(!shown);
    }

    void accountDownloadDetails()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("AccountDownloads.hasten"));
        core::createLedger(QFileInfo(path).filesystemAbsoluteFilePath());
        const core::FeedConnection connection{"simplefin:details", "simplefin", "Hasten/details", "Everyday", true};
        const auto downloadedAt = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank'),(2,'Savings','bank')");
            core::addFeedConnection(ledger, connection, std::chrono::sys_days{std::chrono::year{2026}/12/1});
            const core::FeedBatch batch{connection.id, {
                {"primary", "Everyday Checking 1111222233331234", {}, "Example Credit Union",
                 core::Money::fromCents(120000), "2026-12-18"},
                {"other", "Other Savings", {}, "Example Credit Union", std::nullopt, {}}
            }};
            core::storeDownload(db, batch, downloadedAt);
            core::linkFeedAccounts(ledger, connection.id,
                {{"primary", "Everyday Checking 1111222233331234", core::LinkChoice::Kind::Existing, 1, {}}},
                std::chrono::year{2026}/12/19, std::chrono::year{2026}/9/21);
        }

        const auto detailFor = [](MainWindow& window, const QString& name) -> QPointer<AccountDialog> {
            auto* tree = window.findChild<QTreeWidget*>();
            const auto found = tree->findItems(name, Qt::MatchExactly | Qt::MatchRecursive);
            if (found.size() != 1) return {};
            QPointer<AccountDialog> result;
            QTimer::singleShot(0, [&] {
                if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
                    for (auto* action : menu->actions())
                        if (action->objectName() == QStringLiteral("accountDetails")) {
                            action->trigger();
                            menu->close();
                            result = window.findChild<AccountDialog*>();
                            break;
                        }
            });
            emit tree->customContextMenuRequested(tree->visualItemRect(found.first()).center());
            return result;
        };
        const auto field = [](AccountDialog* dialog, const char* name) {
            auto* label = dialog->findChild<QLabel*>(QString::fromLatin1(name));
            return label ? label->text() : QStringLiteral("(missing)");
        };

        {
            MainWindow window;
        FeedServices services;
        services.credentialState = [](const core::FeedConnection&) -> FeedCredentialState {
            std::this_thread::sleep_for(std::chrono::milliseconds{500});
            throw std::runtime_error("simulated credential error");
        };
        window.setFeedServices(std::move(services));
            QVERIFY(window.openLedger(path));
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto linked = detailFor(window, QStringLiteral("Checking"));
            QVERIFY(linked);
            QCOMPARE(field(linked, "detailConnectionName"), QStringLiteral("Everyday"));
            QCOMPARE(field(linked, "detailDownloadStatus"), QStringLiteral("Checking credential…"));
            QTRY_COMPARE(field(linked, "detailDownloadStatus"), QStringLiteral("Credential unavailable"));
            QVERIFY(!field(linked, "detailFeedAccount").contains(QStringLiteral("111122223333")));
            QVERIFY(field(linked, "detailFeedAccount").endsWith(QStringLiteral("1234")));
            QVERIFY(!field(linked, "detailLinkStart").isEmpty());
            QCOMPARE(field(linked, "detailLastDownload"), QDateTime::fromSecsSinceEpoch(
                downloadedAt.time_since_epoch().count()).toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm 'UTC'")));
            linked->findChild<QPushButton*>(QStringLiteral("openFeedConnection"))->click();
            auto* connections = window.findChild<ConnectionsDialog*>(QStringLiteral("connectionsWindow"));
            QVERIFY(connections);
            QVERIFY(connections->findChild<QComboBox*>(QStringLiteral("choice-primary")));
            QVERIFY(!connections->findChild<QComboBox*>(QStringLiteral("choice-other")));
            connections->close();
            linked->close();
            QTRY_VERIFY(linked.isNull());

            {
                core::Database db(path.toStdString());
                db.exec("DELETE FROM feed_account_snapshot WHERE provider='simplefin:details' "
                        "AND external_account_id='primary'");
            }
            auto migrated = detailFor(window, QStringLiteral("Checking"));
            QVERIFY(migrated);
            QCOMPARE(field(migrated, "detailFeedAccount"), QStringLiteral("Provider account (not yet downloaded)"));
            migrated->close();
            QTRY_VERIFY(migrated.isNull());

            auto unlinked = detailFor(window, QStringLiteral("Savings"));
            QVERIFY(unlinked);
            QCOMPARE(field(unlinked, "detailDownloadStatus"), QStringLiteral("Not linked"));
            QVERIFY(!unlinked->findChild<QPushButton*>(QStringLiteral("openFeedConnection")));
            unlinked->close();
            QTRY_VERIFY(unlinked.isNull());
        }

        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            core::disconnectFeed(ledger, connection, [](const auto&) {});
        }
        MainWindow disconnected;
        disconnected.setFeedServices({});
        QVERIFY(disconnected.openLedger(path));
        disconnected.show();
        QVERIFY(QTest::qWaitForWindowExposed(&disconnected));
        auto details = detailFor(disconnected, QStringLiteral("Checking"));
        QVERIFY(details);
        QTRY_COMPARE(field(details, "detailDownloadStatus"), QStringLiteral("Disconnected"));
        details->close();
    }

    // The shell design's acceptance checks, on a generated ledger, by keyboard.
    void acceptanceChecks()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("generated.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec(R"(
                    INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Card','credit_card'),
                      (3,'Savings','bank'),(4,'Brokerage','investment');
                    INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');
                    WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<400)
                    INSERT INTO txn(id,account_id,date,payee)
                      SELECT i, CASE WHEN i<=300 THEN 1 ELSE 2 END,
                             date('2025-01-01', '+' || (CASE WHEN i<=300 THEN i ELSE (i-300)*3 END) || ' days'),
                             'Store ' || i FROM n;
                    WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<400)
                    INSERT INTO split(id,txn_id,seq,category_id,amount) SELECT i, i, 0, 1, -1000 FROM n;
                    INSERT INTO txn(id,account_id,date,payee) VALUES
                      (1000,1,'2025-06-01','Card payment'),(1001,2,'2025-06-01','Card payment'),
                      (1002,1,'2025-07-01','Allocation'),(1003,3,'2025-07-01','Allocation'),
                      (1004,4,'2025-07-01','Allocation'),(1005,1,'2025-08-01','Unpaired');
                    INSERT INTO split(id,txn_id,seq,transfer_account_id,partner_id,amount) VALUES
                      (1001,1000,0,2,1002,-50000),(1002,1001,0,1,1001,50000),
                      (1003,1002,0,3,1005,-20000),(1004,1002,1,4,1006,-20000),
                      (1005,1003,0,1,1003,20000),(1006,1004,0,1,1004,20000),
                      (1007,1005,0,3,NULL,-1234);
                    -- As the importer leaves it: listed for review, which excuses only this line.
                    INSERT INTO review(kind,txn_id,split_id,state,detail)
                      VALUES ('unpaired_transfer',1005,1007,'3 -1234','line 0');
                )");
            });
        }
        // The ledger's contents and edit history, read through a separate connection.
        const auto bytes = [&path] {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            auto query = db.prepare(
                "SELECT (SELECT count(*) FROM change_log) || '|' || "
                "(SELECT group_concat(id || date || payee || cleared, ',') FROM (SELECT * FROM txn ORDER BY id)) || '|' || "
                "(SELECT group_concat(id || ':' || amount || ':' || ifnull(partner_id, '-'), ',') FROM (SELECT * FROM split ORDER BY id))");
            query.step();
            return QByteArray::fromStdString(query.text(0));
        };
        const auto before = bytes();
        QVERIFY(before.size() > 1000);

        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        auto* table = window.findChild<RegisterView*>();
        auto* accounts = window.findChild<QTreeWidget*>();
        auto* title = window.findChild<QLabel*>(QStringLiteral("registerTitle"));
        auto* goTo = window.findChild<QAction*>(QStringLiteral("goToTransfer"));
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(table->model()->rowCount(), 304); // 300 generated, three more, and the blank row.
        const auto rowOf = [table](const QString& payee) {
            for (int row = 0; row < table->model()->rowCount(); ++row)
                if (table->model()->index(row, 2).data().toString() == payee)
                    return row;
            return -1;
        };
        const auto payee = [table] { return table->currentIndex().siblingAtColumn(2).data().toString(); };
        const auto scroll = [table] { return table->verticalScrollBar()->value(); };
        const auto follow = [table] { QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier); };
        const auto back = [] { QTest::keyClick(QApplication::focusWidget(), Qt::Key_Left, Qt::AltModifier); };
        const auto forward = [] { QTest::keyClick(QApplication::focusWidget(), Qt::Key_Right, Qt::AltModifier); };

        // 1. Scroll checking, follow a transfer to the card, then Back and Forward:
        //    the exact lines, focus and scroll positions come back.
        const int payment = rowOf(QStringLiteral("Card payment"));
        QVERIFY(payment > 50);
        table->setCurrentIndex(table->model()->index(payment, 0));
        table->verticalScrollBar()->setValue(scroll() - 7); // Not where a jump would put it.
        const int checkingScroll = scroll();
        follow();
        QCOMPARE(title->text(), QStringLiteral("Card"));
        QCOMPARE(payee(), QStringLiteral("Card payment"));
        QCOMPARE(table->currentIndex().siblingAtColumn(3).data().toString(), QStringLiteral("[Checking]"));
        QVERIFY(inRegister(table));
        table->verticalScrollBar()->setValue(scroll() + 3);
        const int cardScroll = scroll();
        back();
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(table->currentIndex().row(), payment);
        QCOMPARE(scroll(), checkingScroll);
        QVERIFY(inRegister(table));
        forward();
        QCOMPARE(title->text(), QStringLiteral("Card"));
        QCOMPARE(payee(), QStringLiteral("Card payment"));
        QCOMPARE(scroll(), cardScroll);
        back();
        QCOMPARE(scroll(), checkingScroll);

        // 2. Each leg of a split with two equal payments; cancelling keeps the
        //    selection and history; an unpaired transfer and an ordinary
        //    expense stay put.
        const int allocation = rowOf(QStringLiteral("Allocation"));
        table->setCurrentIndex(table->model()->index(allocation, 0));
        const auto chooser = [&](const std::function<void(QTableWidget*)>& act) {
            QTimer::singleShot(0, [act] {
                auto* dialog = QApplication::activeModalWidget();
                QVERIFY(dialog);
                act(dialog->findChild<QTableWidget*>());
            });
            follow();
            window.activateWindow(); // The offscreen platform doesn't reactivate the window.
            QVERIFY(QTest::qWaitForWindowActive(&window));
        };
        chooser([](QTableWidget* lines) { QTest::keyClick(lines, Qt::Key_Escape); });
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(table->currentIndex().row(), allocation);
        // Cancelling left Forward intact; it still goes to the card.
        forward();
        QCOMPARE(title->text(), QStringLiteral("Card"));
        back();
        table->setCurrentIndex(table->model()->index(allocation, 0));
        for (const auto& [line, account] : {std::pair{0, "Savings"}, std::pair{1, "Brokerage"}}) {
            chooser([line](QTableWidget* lines) {
                if (line == 1)
                    QTest::keyClick(lines, Qt::Key_Down);
                QTest::keyClick(lines, Qt::Key_Return);
            });
            QCOMPARE(title->text(), QString::fromLatin1(account));
            QCOMPARE(payee(), QStringLiteral("Allocation"));
            QCOMPARE(table->currentIndex().siblingAtColumn(8).data().toString(), QStringLiteral("200.00"));
            back();
            QCOMPARE(table->currentIndex().row(), allocation);
        }
        const int unpaired = rowOf(QStringLiteral("Unpaired"));
        table->setCurrentIndex(table->model()->index(unpaired, 0));
        QVERIFY(goTo->isEnabled());
        follow();
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(table->currentIndex().row(), unpaired);
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("isn't linked")));
        table->setCurrentIndex(table->model()->index(0, 0));
        QVERIFY(!goTo->isEnabled());
        follow();
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(table->currentIndex().row(), 0);

        // The account list: Escape returns without changing accounts; typing
        // finds one and Enter opens it; Back restores the list's focus.
        QTest::keyClick(focused(table), Qt::Key_A, Qt::ControlModifier);
        QVERIFY(accounts->hasFocus());
        QTest::keyClick(accounts, Qt::Key_Escape);
        QVERIFY(inRegister(table));
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QTest::keyClick(focused(table), Qt::Key_A, Qt::ControlModifier);
        QTest::keyClicks(accounts, QStringLiteral("Sav"));
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Savings"));
        QTest::keyClick(accounts, Qt::Key_Return);
        QCOMPARE(title->text(), QStringLiteral("Savings"));
        QVERIFY(inRegister(table));
        back();
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QVERIFY(accounts->hasFocus());

        // No navigation changed the ledger, or added to its edit history.
        QCOMPARE(bytes(), before);

        // 3. Quicken Standard: Ctrl+X follows a transfer, but in an editor it
        //    cuts text and never navigates. The choice survives a restart.
        window.findChild<QAction*>(QStringLiteral("quickenKeys"))->trigger();
        table->setFocus();
        table->setCurrentIndex(table->model()->index(payment, 0));
        QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(title->text(), QStringLiteral("Card"));
        back();
        QTest::keyClick(focused(table), Qt::Key_F, Qt::ControlModifier);
        auto* find = window.findChild<QLineEdit*>(QStringLiteral("findText"));
        QVERIFY(find && find->hasFocus());
        QTest::keyClicks(find, QStringLiteral("Card"));
        QCOMPARE(payee(), QStringLiteral("Card payment"));
        find->selectAll();
        QTest::keyClick(find, Qt::Key_X, Qt::ControlModifier);
        QVERIFY(find->text().isEmpty());
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("Card"));
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QTest::keyClick(find, Qt::Key_Escape);
        {
            MainWindow restarted;
            auto* action = restarted.findChild<QAction*>(QStringLiteral("goToTransfer"));
            QCOMPARE(action->shortcuts(), (QList<QKeySequence>{QKeySequence(Qt::CTRL | Qt::Key_X),
                                                                QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_X)}));
            QVERIFY(restarted.findChild<QAction*>(QStringLiteral("quickenKeys"))->isChecked());
            // The menu shows the shortcut.
            QVERIFY(action->shortcut().toString(QKeySequence::NativeText).contains(QLatin1Char('X')));
        }
        window.findChild<QAction*>(QStringLiteral("windowsKeys"))->trigger();
        MainWindow modern;
        QCOMPARE(modern.findChild<QAction*>(QStringLiteral("goToTransfer"))->shortcuts(),
                 (QList<QKeySequence>{QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_X)}));
    }

    // Ledgers open for editing: one copy of Hasten at a time, a daily backup,
    // and a missing file is refused rather than created.
    void writableLedgers()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Family.hasten"));
        core::createLedger(QFileInfo(path).filesystemAbsoluteFilePath());
        const auto warned = [](const std::function<void()>& act) {
            QString text;
            QTimer::singleShot(0, [&text] {
                if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                    text = box->text();
                    box->accept();
                }
            });
            act();
            return text;
        };

        MainWindow first;
        QVERIFY(first.openLedger(path));
        QVERIFY(QFile::exists(path + QStringLiteral(".lock")));
        const auto today = QDate::currentDate().toString(Qt::ISODate);
        const QDir backups(dir.filePath(QStringLiteral("Backups")));
        QCOMPARE(backups.entryList(QDir::Files), (QStringList{QStringLiteral("Family %1.hasten").arg(today)}));
        // Reopening it in the same window keeps the lock and makes no second copy.
        QVERIFY(first.openLedger(path));
        QCOMPARE(backups.entryList(QDir::Files).size(), 1);

        // A second window can't open it while the first has it.
        {
            MainWindow second;
            bool opened = true;
            const auto text = warned([&] { opened = second.openLedger(path); });
            QVERIFY(!opened);
            QVERIFY2(text.contains(QStringLiteral("open in another copy")), qPrintable(text));
            QVERIFY(second.windowTitle().contains(QStringLiteral("Sample accounts")));
        }
        // Switching the first window to the sample accounts lets it go.
        QVERIFY(first.openLedger({}));
        QVERIFY(!QFile::exists(path + QStringLiteral(".lock")));
        {
            MainWindow second;
            QVERIFY(second.openLedger(path));
        }

        // A missing file is refused, never created.
        const auto missing = dir.filePath(QStringLiteral("Nowhere.hasten"));
        bool opened = true;
        const auto text = warned([&] { opened = first.openLedger(missing); });
        QVERIFY(!opened);
        QVERIFY2(text.contains(QStringLiteral("isn't there")), qPrintable(text));
        QVERIFY(!QFile::exists(missing));
    }

    // Phase 3b step 2: entering, changing and deleting transactions in the
    // register, by keyboard as a user would.
    void registerEditing()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Entry.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec(R"(
                    INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Card','credit_card');
                    INSERT INTO category(id,name,kind,parent_id) VALUES
                      (1,'Groceries','expense',NULL),(2,'Auto','expense',NULL),(3,'Fuel','expense',2),
                      (4,'Charity','expense',NULL),(5,'Cash Contrib','expense',4);
                    INSERT INTO txn(id,account_id,date,payee) VALUES (1,1,'2025-01-02','Opening'),
                      (2,1,'2025-02-01','Card payment'),(3,2,'2025-02-01','Card payment'),(4,1,'2025-02-10','Shop');
                    INSERT INTO split(id,txn_id,seq,category_id,transfer_account_id,partner_id,amount) VALUES
                      (1,1,0,NULL,NULL,NULL,100000),(2,2,0,NULL,2,3,-5000),(3,3,0,NULL,1,2,5000),
                      (4,4,0,1,NULL,NULL,-1000),(5,4,1,3,NULL,NULL,-2000);
                )");
            });
        }
        // What the file holds, read through a separate connection.
        const auto value = [&path](const char* sql) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            auto query = db.prepare(sql);
            return query.step() ? QString::fromStdString(query.text(0)) : QString{};
        };
        // Answers the message boxes an action shows, in order, once each
        // appears; returns their text.
        QWidget* main = nullptr;
        const auto answer = [&main](QList<QMessageBox::StandardButton> buttons, const std::function<void()>& act) {
            QStringList texts;
            QTimer timer;
            timer.setInterval(10);
            QObject::connect(&timer, &QTimer::timeout, [&] {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                if (!box || buttons.isEmpty())
                    return;
                texts << box->text();
                box->button(buttons.takeFirst())->click();
            });
            timer.start();
            act();
            if (!QTest::qWaitFor([&] { return buttons.isEmpty(); }, 3000))
                texts << QStringLiteral("(no box appeared)");
            // The offscreen platform doesn't reactivate the window.
            main->activateWindow();
            if (!QTest::qWaitForWindowActive(main))
                texts << QStringLiteral("(window not active)");
            return texts;
        };
        const auto field = [] { return qobject_cast<QLineEdit*>(QApplication::focusWidget()); };
        // Where a key goes: the list of matches while it's open, which
        // passes typing on to the field; otherwise the field.
        const auto keys = [&field]() -> QWidget* {
            if (auto* popup = QApplication::activePopupWidget())
                return popup;
            return field();
        };
        // Types one key at a time, each where a keyboard would send it:
        // the list opens partway through a word.
        const auto typeKeys = [&keys](const QString& text) {
            for (const QChar c : text)
                QTest::keyClick(keys(), c.toLatin1());
        };
        const auto type = [&field, &typeKeys, &main](const QString& text) {
            // The offscreen platform drops the window's activation when a
            // closed list of matches is destroyed; real desktops don't.
            if (!QApplication::activeWindow() && main
                && QGuiApplication::platformName() == QStringLiteral("offscreen")) {
                main->activateWindow();
                QVERIFY(QTest::qWaitForWindowActive(main));
            }
            QVERIFY(field());
            field()->selectAll();
            typeKeys(text);
        };
        const auto tab = [&keys] { QTest::keyClick(keys(), Qt::Key_Tab); };

        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        main = &window;
        QVERIFY(window.openLedger(path));
        QVERIFY(!window.windowTitle().contains(QStringLiteral("read-only")));
        auto* table = window.findChild<RegisterView*>();
        auto* model = table->model();
        auto* accounts = window.findChild<QTreeWidget*>();
        const auto rowOf = [model](const QString& payee) {
            for (int row = 0; row < model->rowCount(); ++row)
                if (model->index(row, RegisterModel::Payee).data().toString() == payee)
                    return row;
            return -1;
        };
        const auto balance = [accounts] {
            return accounts->findItems(QStringLiteral("Checking"), Qt::MatchRecursive).value(0)->text(1);
        };
        QCOMPARE(model->rowCount(), 4); // Three transactions and the blank row, where it opens.
        QCOMPARE(table->currentIndex().row(), 3);
        QCOMPARE(balance(), QStringLiteral("920.00"));
        const auto history = value("SELECT count(*) FROM change_log").toInt();

        // 0. No step to start editing: one click opens a field, ready to
        //    type into, and Down moves to the next transaction's.
        const QModelIndex first = model->index(rowOf(QStringLiteral("Opening")), RegisterModel::Payee);
        QTest::mouseClick(table->viewport(), Qt::LeftButton, {}, table->visualRect(first).center());
        QVERIFY(field());
        QCOMPARE(field()->text(), QStringLiteral("Opening"));
        QCOMPARE(field()->selectedText(), QStringLiteral("Opening"));
        QTest::keyClick(keys(), Qt::Key_Down);
        QCOMPARE(table->currentIndex().row(), first.row() + 1);
        QVERIFY(field());
        QCOMPARE(field()->text(), QStringLiteral("Card payment"));
        // A split's amount changes in its Split window, so no field opens.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Shop")), RegisterModel::Payment));
        QVERIFY(!field());
        QCOMPARE(value("SELECT count(*) FROM change_log").toInt(), history);

        // 1. Ctrl+N, then a whole transaction typed with Tab between fields;
        //    "12" means 12.00 and a category completes. Enter records it.
        QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Date));
        type(QDate(2025, 3, 1).toString(DateEdit::format()));
        tab();
        type(QStringLiteral("101"));
        tab();
        type(QStringLiteral("Corner Grocer"));
        tab();
        type(QStringLiteral("groc"));
        tab();
        type(QStringLiteral("weekly"));
        tab();
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Payment)); // Clr is skipped.
        type(QStringLiteral("12"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(value("SELECT date || num || txn.memo || '|' || amount || '|' || category_id FROM txn "
                           "JOIN split ON txn_id = txn.id WHERE payee = 'Corner Grocer'"),
                     QStringLiteral("2025-03-01101weekly|-1200|1"));
        QVERIFY(value("SELECT count(*) FROM change_log").toInt() > history);
        QCOMPARE(model->rowCount(), 5);
        QCOMPARE(table->currentIndex().row(), 4); // The blank row, ready for the next.
        QCOMPARE(balance(), QStringLiteral("908.00"));

        // 2. Escape abandons a change; Enter records one, and a new date
        //    moves the transaction, which stays current.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Corner Grocer")), RegisterModel::Payee));
        QTest::keyClick(table, Qt::Key_F2);
        type(QStringLiteral("Market"));
        QTest::keyClick(keys(), Qt::Key_Escape);
        QVERIFY(rowOf(QStringLiteral("Corner Grocer")) >= 0);
        QCOMPARE(value("SELECT count(*) FROM txn WHERE payee = 'Market'"), QStringLiteral("0"));
        QTest::keyClick(table, Qt::Key_F2);
        type(QStringLiteral("Market"));
        tab();
        tab();
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Memo));
        QTest::keyClick(keys(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTest::keyClick(keys(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTest::keyClick(keys(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTest::keyClick(keys(), Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Date));
        type(QDate(2025, 1, 1).toString(DateEdit::format()));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(value("SELECT date FROM txn WHERE payee = 'Market'"), QStringLiteral("2025-01-01"));
        QCOMPARE(rowOf(QStringLiteral("Market")), 0);
        QCOMPARE(table->currentIndex().row(), 0);

        // 3. Leaving a changed row asks: Discard drops the change, Record
        //    saves it, and either way the move goes ahead.
        const auto opening = [&] { return model->index(rowOf(QStringLiteral("Opening")), RegisterModel::Memo); };
        table->setCurrentIndex(model->index(0, RegisterModel::Memo));
        QTest::keyClick(table, Qt::Key_F2);
        type(QStringLiteral("note"));
        auto texts = answer({QMessageBox::Discard}, [&] { table->setCurrentIndex(opening()); });
        QVERIFY(texts.value(0).contains(QStringLiteral("haven't been recorded")));
        QCOMPARE(value("SELECT memo FROM txn WHERE payee = 'Market'"), QStringLiteral("weekly"));
        QCOMPARE(table->currentIndex(), opening());
        table->setCurrentIndex(model->index(0, RegisterModel::Memo));
        QTest::keyClick(table, Qt::Key_F2);
        type(QStringLiteral("note"));
        answer({QMessageBox::Save}, [&] { table->setCurrentIndex(opening()); });
        QCOMPARE(value("SELECT memo FROM txn WHERE payee = 'Market'"), QStringLiteral("note"));
        QCOMPARE(table->currentIndex(), opening());
        // Cancel stays on the changed row, keeping the change.
        table->setCurrentIndex(model->index(0, RegisterModel::Memo));
        QTest::keyClick(table, Qt::Key_F2);
        type(QStringLiteral("again"));
        answer({QMessageBox::Cancel}, [&] { table->setCurrentIndex(opening()); });
        QCOMPARE(table->currentIndex().row(), 0);
        QCOMPARE(model->index(0, RegisterModel::Memo).data().toString(), QStringLiteral("again"));
        QCOMPARE(value("SELECT memo FROM txn WHERE payee = 'Market'"), QStringLiteral("note")); // Not recorded.
        QTest::keyClick(focused(table), Qt::Key_Escape);
        QCOMPARE(model->index(0, RegisterModel::Memo).data().toString(), QStringLiteral("note"));

        // 4. An unknown category: creating it is offered. Declined, nothing
        //    is saved and what was typed stays until Escape; accepted, the
        //    category is made (an expense, for a payment) and used.
        QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
        tab();
        tab();
        type(QStringLiteral("Nowhere"));
        tab();
        type(QStringLiteral("Nope"));
        tab();
        tab();
        type(QStringLiteral("5"));
        texts = answer({QMessageBox::Cancel}, [&] { QTest::keyClick(keys(), Qt::Key_Return); });
        QVERIFY2(texts.value(0).contains(QStringLiteral("Create it as an expense")), qPrintable(texts.join(u'|')));
        QCOMPARE(value("SELECT count(*) FROM txn WHERE payee = 'Nowhere'"), QStringLiteral("0"));
        const int blank = model->rowCount() - 1;
        QCOMPARE(model->index(blank, RegisterModel::Payee).data().toString(), QStringLiteral("Nowhere"));
        QTest::keyClick(focused(table), Qt::Key_Escape);
        QVERIFY(model->index(blank, RegisterModel::Payee).data().toString().isEmpty());
        QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
        tab();
        tab();
        type(QStringLiteral("Hardware"));
        tab();
        type(QStringLiteral("Home:Repairs"));
        tab();
        tab();
        type(QStringLiteral("40"));
        answer({QMessageBox::Yes}, [&] { QTest::keyClick(keys(), Qt::Key_Return); });
        QCOMPARE(value("SELECT c.kind || ' ' || p.name || ':' || c.name || ' ' || s.amount FROM txn t "
                       "JOIN split s ON s.txn_id = t.id JOIN category c ON c.id = s.category_id "
                       "JOIN category p ON p.id = c.parent_id WHERE t.payee = 'Hardware'"),
                     QStringLiteral("expense Home:Repairs -4000"));

        // 4a. ":" accepts the completed category name, as in Quicken.
        QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
        tab();
        tab();
        tab();
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Category));
        typeKeys(QStringLiteral("Char:Ca"));
        QCOMPARE(field()->text(), QStringLiteral("Charity:Cash Contrib"));
        tab();
        QCOMPARE(model->index(model->rowCount() - 1, RegisterModel::Category).data().toString(),
                 QStringLiteral("Charity:Cash Contrib"));
        QTest::keyClick(keys(), Qt::Key_Escape);

        // 4a2. An account name completes without its bracket, as in
        //      Quicken, and becomes a transfer. A short list shows what
        //      matches: Down moves through it, Escape closes only it, and
        //      Tab takes the item.
        QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
        tab();
        tab();
        tab();
        typeKeys(QStringLiteral("ca"));
        QCOMPARE(field()->text().toCaseFolded(), QStringLiteral("card")); // As typed, until the field closes.
        tab();
        QCOMPARE(model->index(model->rowCount() - 1, RegisterModel::Category).data().toString(),
                 QStringLiteral("[Card]"));
        QTest::keyClick(keys(), Qt::Key_Backtab, Qt::ShiftModifier);
        auto* matches = field()->findChild<QCompleter*>(QStringLiteral("matches"));
        QVERIFY(matches);
        field()->clear();
        typeKeys(QStringLiteral("c"));
        QTRY_VERIFY(matches->popup()->isVisible());
        QCOMPARE(matches->completionCount(), 3); // Card, Charity, Charity:Cash Contrib.
        QStringList shown;
        for (int row = 0; row < matches->completionModel()->rowCount(); ++row)
            shown << matches->completionModel()->index(row, 0).data().toString();
        QCOMPARE(shown, (QStringList{QStringLiteral("Charity"), QStringLiteral("Charity:Cash Contrib"),
                                     QStringLiteral("[Card]")}));
        QTest::keyClick(keys(), Qt::Key_Escape);
        QVERIFY(!matches->popup()->isVisible());
        QVERIFY(field()); // Still in the field, the transaction not abandoned.
        QCOMPARE(model->index(model->rowCount() - 1, RegisterModel::Category).data().toString(),
                 QStringLiteral("[Card]"));
        typeKeys(QStringLiteral("h"));
        QTRY_VERIFY(matches->popup()->isVisible());
        QTest::keyClick(keys(), Qt::Key_Down);
        QTest::keyClick(keys(), Qt::Key_Down);
        QCOMPARE(field()->text(), QStringLiteral("Charity:Cash Contrib"));
        QTest::keyClick(keys(), Qt::Key_Tab);
        QTRY_VERIFY(!matches->popup()->isVisible());
        QCOMPARE(model->index(model->rowCount() - 1, RegisterModel::Category).data().toString(),
                 QStringLiteral("Charity:Cash Contrib"));
        QTest::keyClick(focused(table), Qt::Key_Escape);

        // 4b. A transfer typed as [Account], completing the name: the other
        //     side appears in that account, and follows a change of amount.
        QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
        tab();
        tab();
        type(QStringLiteral("To card"));
        tab();
        type(QStringLiteral("[ca"));
        tab();
        QCOMPARE(model->index(model->rowCount() - 1, RegisterModel::Category).data().toString(),
                 QStringLiteral("[Card]"));
        tab();
        type(QStringLiteral("25"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(value("SELECT group_concat(a.name || ' ' || s.amount, ', ') FROM txn t JOIN split s ON s.txn_id = t.id "
                           "JOIN account a ON a.id = t.account_id WHERE t.payee = 'To card' ORDER BY a.name"),
                     QStringLiteral("Checking -2500, Card 2500"));
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("To card")), RegisterModel::Payment));
        type(QStringLiteral("30"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(value("SELECT s.amount FROM txn t JOIN split s ON s.txn_id = t.id WHERE t.payee = 'To card' "
                           "AND t.account_id = 2"),
                     QStringLiteral("3000"));

        // 5. A split's lines aren't changed in the register (step 4); its
        //    payee and memo are. A transfer's are, all of them.
        const auto editable = [model](int row, int column) {
            return bool(model->flags(model->index(row, column)) & Qt::ItemIsEditable);
        };
        const int shop = rowOf(QStringLiteral("Shop")), payment = rowOf(QStringLiteral("Card payment"));
        QVERIFY(!editable(shop, RegisterModel::Payment) && !editable(shop, RegisterModel::Category));
        QVERIFY(editable(shop, RegisterModel::Payee) && editable(shop, RegisterModel::Memo));
        QVERIFY(editable(payment, RegisterModel::Payment) && editable(payment, RegisterModel::Payee));
        QVERIFY(editable(payment, RegisterModel::Category) && editable(payment, RegisterModel::Date));

        // 6. Deleting asks first; a transfer goes with its other side.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Market")), RegisterModel::Payee));
        answer({QMessageBox::No}, [&] { QTest::keyClick(focused(table), Qt::Key_D, Qt::ControlModifier); });
        QCOMPARE(value("SELECT count(*) FROM txn WHERE payee = 'Market'"), QStringLiteral("1"));
        answer({QMessageBox::Yes}, [&] { QTest::keyClick(focused(table), Qt::Key_D, Qt::ControlModifier); });
        QCOMPARE(value("SELECT count(*) FROM txn WHERE payee = 'Market'"), QStringLiteral("0"));
        QCOMPARE(balance(), QStringLiteral("850.00")); // 920 less 40 for Hardware and 30 to the card.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Card payment")), RegisterModel::Payee));
        answer({QMessageBox::Yes}, [&] { QTest::keyClick(focused(table), Qt::Key_D, Qt::ControlModifier); });
        QCOMPARE(value("SELECT count(*) FROM txn WHERE payee = 'Card payment'"), QStringLiteral("0"));
        QCOMPARE(balance(), QStringLiteral("900.00"));

        // 6b. Quicken's keys in a register field: Ctrl+X goes to the
        //     transfer, as in Quicken; Shift+Del, Ctrl+Ins and Shift+Ins
        //     cut, copy and paste. Ctrl+A goes to the account list.
        window.findChild<QAction*>(QStringLiteral("quickenKeys"))->trigger();
        auto* title = window.findChild<QLabel*>(QStringLiteral("registerTitle"));
        table->setFocus();
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("To card")), RegisterModel::Memo));
        QVERIFY(field());
        QTest::keyClick(keys(), Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(title->text(), QStringLiteral("Card"));
        QTest::keyClick(focused(table), Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Opening")), RegisterModel::Memo));
        QVERIFY(field());
        typeKeys(QStringLiteral("abc"));
        field()->selectAll();
        QTest::keyClick(keys(), Qt::Key_Insert, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("abc"));
        QTest::keyClick(keys(), Qt::Key_Delete, Qt::ShiftModifier);
        QVERIFY(field()->text().isEmpty());
        QTest::keyClick(keys(), Qt::Key_Insert, Qt::ShiftModifier);
        QTest::keyClick(keys(), Qt::Key_Insert, Qt::ShiftModifier);
        QCOMPARE(field()->text(), QStringLiteral("abcabc"));
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QTest::keyClick(keys(), Qt::Key_Escape);
        QTest::keyClick(focused(table), Qt::Key_A, Qt::ControlModifier);
        QVERIFY(accounts->hasFocus());
        QTest::keyClick(accounts, Qt::Key_Escape);
        window.findChild<QAction*>(QStringLiteral("windowsKeys"))->trigger();
        // With Windows keys, Ctrl+X in a field cuts.
        QVERIFY(field());
        typeKeys(QStringLiteral("xyz"));
        field()->selectAll();
        QTest::keyClick(keys(), Qt::Key_X, Qt::ControlModifier);
        QVERIFY(field()->text().isEmpty());
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("xyz"));
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QTest::keyClick(keys(), Qt::Key_Escape);
        QCOMPARE(value("SELECT count(*) FROM txn WHERE payee = 'Opening' AND memo = ''"), QStringLiteral("1"));

        // 7. The column chooser: one signed Amount column, and Num hidden,
        //    remembered on this computer.
        // The header's right-click menu, used without popping it up (on
        // Wayland, a menu needs a real click).
        const auto choose = [table](const char* name) {
            std::unique_ptr<QMenu> menu(static_cast<RegisterView*>(table)->columnMenu());
            auto* action = menu->findChild<QAction*>(QLatin1String(name));
            QVERIFY(action);
            action->trigger();
        };
        QVERIFY(table->isColumnHidden(RegisterModel::Amount) && !table->isColumnHidden(RegisterModel::Payment));
        choose("oneAmountColumn");
        QVERIFY(!table->isColumnHidden(RegisterModel::Amount));
        QVERIFY(table->isColumnHidden(RegisterModel::Payment) && table->isColumnHidden(RegisterModel::Deposit));
        choose("columnNum");
        QVERIFY(table->isColumnHidden(RegisterModel::Num));
        QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
        tab();
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Payee)); // Num is hidden.
        type(QStringLiteral("Refund"));
        tab();
        tab();
        tab();
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Amount));
        type(QStringLiteral("7.5"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(value("SELECT amount FROM split JOIN txn ON txn.id = txn_id WHERE payee = 'Refund'"),
                     QStringLiteral("750"));
        {
            MainWindow restarted;
            auto* view = restarted.findChild<RegisterView*>();
            QVERIFY(view->isColumnHidden(RegisterModel::Num) && view->isColumnHidden(RegisterModel::Payment));
            QVERIFY(!view->isColumnHidden(RegisterModel::Amount));
        }

        // 8. A field that refuses what was typed (steps 1-3 re-review): Enter
        //    and Tab leave it open with the text, to correct, and nothing is
        //    recorded meanwhile, not even the transaction's other changes.
        const auto saved = [&] { return value("SELECT group_concat(payee || ':' || amount, ',') FROM txn "
                                              "JOIN split ON txn_id = txn.id ORDER BY txn.id"); };
        const auto before = saved();
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Refund")), RegisterModel::Payee));
        QTest::keyClick(table, Qt::Key_F2);
        type(QStringLiteral("Refund 2"));
        tab();
        tab();
        tab();
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Amount));
        type(QStringLiteral("12..50"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QCOMPARE(saved(), before);
        QVERIFY(field());
        QCOMPARE(field()->text(), QStringLiteral("12..50"));
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Amount));
        QTest::keyClick(keys(), Qt::Key_Tab);
        QVERIFY(field());
        QCOMPARE(field()->text(), QStringLiteral("12..50"));
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Amount));
        // Moving away offers only to discard; Cancel goes back to the text.
        auto refusedTexts = answer({QMessageBox::Cancel}, [&] {
            table->setCurrentIndex(model->index(rowOf(QStringLiteral("Opening")), RegisterModel::Memo));
        });
        QVERIFY2(refusedTexts.value(0).contains(QStringLiteral("isn't valid")), qPrintable(refusedTexts.join(u'|')));
        QCOMPARE(saved(), before);
        QCOMPARE(table->currentIndex().row(), rowOf(QStringLiteral("Refund 2")));
        QVERIFY(field());
        QCOMPARE(field()->text(), QStringLiteral("12..50"));
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Amount));
        // Corrected, it records.
        type(QStringLiteral("8"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(value("SELECT amount FROM split JOIN txn ON txn.id = txn_id WHERE payee = 'Refund 2'"),
                     QStringLiteral("800"));
        // The same for a date, on a new transaction: nothing is added.
        // (Opened directly: a window shortcut needs an active window, which
        // a slow Wayland desktop can take a moment to give back.)
        const auto count = value("SELECT count(*) FROM txn");
        table->setCurrentIndex(model->index(static_cast<RegisterModel*>(model)->transactions(), RegisterModel::Date));
        QTest::keyClick(table, Qt::Key_F2);
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Date));
        type(QStringLiteral("99/99/9999"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QVERIFY(field());
        QCOMPARE(field()->text(), QStringLiteral("99/99/9999"));
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Date));
        QCOMPARE(value("SELECT count(*) FROM txn"), count);
        QTest::keyClick(keys(), Qt::Key_Escape);
        QCOMPARE(value("SELECT count(*) FROM txn"), count);

        // 9. The smallest amount there is has no opposite, so it couldn't be
        //    shown as a payment: refused, and the field keeps it to correct.
        //    (The overflow it would cause shows under the sanitizers.)
        auto* register_ = static_cast<RegisterModel*>(model);
        const int newRow = register_->transactions();
        QVERIFY(!model->setData(model->index(newRow, RegisterModel::Amount), QStringLiteral("-92233720368547758.08")));
        QVERIFY(model->setData(model->index(newRow, RegisterModel::Amount), QStringLiteral("-92233720368547758.07")));
        QVERIFY(model->index(newRow, RegisterModel::Payment).data().toString().contains(QStringLiteral("758.07")));
        register_->discard();
        QCOMPARE(value("SELECT count(*) FROM txn"), count);

        QCOMPARE(value("SELECT count(*) FROM review"), QStringLiteral("0"));
        QVERIFY(window.openLedger({}));
    }

    // Phase 3b step 4: the Split window edits a transaction's lines from the
    // keyboard. Its total follows the lines, a transfer line keeps its other
    // side, Cancel changes nothing, a refused change saves nothing, and what
    // was recorded is there after reopening.
    void splitEditing()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Split.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec(R"(
                    INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Card','credit_card'),(3,'Savings','bank');
                    INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense'),(2,'Household','expense');
                    INSERT INTO txn(id,account_id,date,payee) VALUES (1,1,'2025-01-02','Opening'),(2,1,'2025-02-01','Market');
                    INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES (1,1,0,NULL,100000),(2,2,0,1,-5000);
                )");
            });
        }
        const auto value = [&path](const std::string& sql) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            auto query = db.prepare(sql);
            return query.step() ? QString::fromStdString(query.text(0)) : QString{};
        };
        // Market's lines: category or [account], amount, and a transfer's
        // other side's account and amount.
        const auto market = [&] {
            return value("SELECT group_concat(ifnull(c.name, '[' || a.name || ']') || ' ' || s.amount "
                         "|| ifnull(' -> ' || pa.name || ' ' || p.amount, ''), ', ') FROM "
                         "(SELECT * FROM split WHERE txn_id = (SELECT id FROM txn WHERE payee = 'Market' AND account_id = 1) "
                         "ORDER BY seq) s LEFT JOIN category c ON c.id = s.category_id LEFT JOIN account a ON a.id = s.transfer_account_id "
                         "LEFT JOIN split p ON p.id = s.partner_id LEFT JOIN txn pt ON pt.id = p.txn_id "
                         "LEFT JOIN account pa ON pa.id = pt.account_id");
        };

        auto window = std::make_unique<MainWindow>();
        window->show();
        QVERIFY(QTest::qWaitForWindowActive(window.get()));
        QVERIFY(window->openLedger(path));
        auto* table = window->findChild<RegisterView*>();
        auto* model = table->model();
        const auto rowOf = [&model](const QString& payee) {
            for (int row = 0; row < model->rowCount(); ++row)
                if (model->index(row, RegisterModel::Payee).data().toString() == payee)
                    return row;
            return -1;
        };
        // Opens the Split window with Ctrl+S and runs `act` in it.
        const auto inSplit = [&](const std::function<void(QDialog*, QTableWidget*)>& act) {
            window->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(window.get()));
            bool ran = false;
            QTimer::singleShot(0, [&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                act(dialog, dialog->findChild<QTableWidget*>());
                ran = true;
            });
            QTest::keyClick(focused(table), Qt::Key_S, Qt::ControlModifier);
            QVERIFY(ran);
            window->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(window.get()));
        };
        // The field open on a cell of the Split window, opened if need be.
        const auto fieldAt = [](QTableWidget* lines, int row, int column) {
            lines->setCurrentCell(row, column);
            const QModelIndex index = lines->model()->index(row, column);
            if (!lines->indexWidget(index))
                lines->editItem(lines->item(row, column));
            return qobject_cast<QLineEdit*>(lines->indexWidget(index));
        };
        const auto typeAt = [&](QTableWidget* lines, int row, int column, const QString& text) {
            auto* field = fieldAt(lines, row, column);
            QVERIFY(field);
            field->selectAll();
            QTest::keyClicks(field, text);
        };
        const auto text = [](QTableWidget* lines, int row, int column) { return lines->item(row, column)->text(); };
        // Split total, remainder and transaction total, as shown.
        const auto total = [](QDialog* dialog) {
            QStringList shown;
            for (const char* name : {"total", "remainder", "transactionTotal"})
                shown << dialog->findChild<QLabel*>(QLatin1String(name))->text().section(QStringLiteral(": "), 1);
            return shown.join(u' ');
        };

        // 1. A simple payment opens as one line, as Quicken shows it, with a
        //    blank line below. Cancel (Escape) changes nothing.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Market")), RegisterModel::Payee));
        inSplit([&](QDialog* dialog, QTableWidget* lines) {
            QVERIFY(lines->alternatingRowColors()); // Contrasting lines, as in the register.
            QCOMPARE(lines->rowCount(), 2);
            QCOMPARE(text(lines, 0, 0), QStringLiteral("Groceries"));
            QCOMPARE(text(lines, 0, 2), QStringLiteral("50.00"));
            QCOMPARE(total(dialog), QStringLiteral("50.00 0.00 50.00"));
            typeAt(lines, 0, 2, QStringLiteral("99"));
            QTest::keyClick(fieldAt(lines, 0, 2), Qt::Key_Escape);
        });
        QCOMPARE(static_cast<RegisterModel*>(model)->draftRow(), -1);
        QCOMPARE(market(), QStringLiteral("Groceries -5000"));

        // 2. Typed from the keyboard: Tab moves along a line and on to the
        //    next; typing in the blank line adds another. The split total
        //    follows, and the remainder is what's left of the transaction's
        //    50.00. "card" becomes a transfer to Card; a refund is negative
        //    in a payment's split. Adjust makes the transaction's amount the
        //    lines' total; Enter puts the lines in the register's row.
        inSplit([&](QDialog* dialog, QTableWidget* lines) {
            typeAt(lines, 0, 2, QStringLiteral("30"));
            QTest::keyClick(fieldAt(lines, 0, 2), Qt::Key_Tab);
            QCOMPARE(lines->currentRow(), 1);
            QCOMPARE(lines->currentColumn(), 0);
            QCOMPARE(total(dialog), QStringLiteral("30.00 20.00 50.00"));
            typeAt(lines, 1, 0, QStringLiteral("card"));
            QTest::keyClick(fieldAt(lines, 1, 0), Qt::Key_Tab);
            QCOMPARE(lines->currentColumn(), 1);
            QCOMPARE(text(lines, 1, 0), QStringLiteral("[Card]"));
            QCOMPARE(lines->rowCount(), 3); // A new blank line.
            typeAt(lines, 1, 1, QStringLiteral("statement"));
            typeAt(lines, 1, 2, QStringLiteral("15"));
            typeAt(lines, 2, 0, QStringLiteral("Household"));
            typeAt(lines, 2, 2, QStringLiteral("-5"));
            QTest::keyClick(fieldAt(lines, 2, 2), Qt::Key_Tab);
            QCOMPARE(total(dialog), QStringLiteral("40.00 10.00 50.00"));
            auto* adjust = dialog->findChild<QPushButton*>(QStringLiteral("adjust"));
            QVERIFY(adjust->isEnabled());
            adjust->click();
            QCOMPARE(total(dialog), QStringLiteral("40.00 0.00 40.00"));
            QVERIFY(!adjust->isEnabled());
            QTest::keyClick(fieldAt(lines, 2, 2), Qt::Key_Return);
            QCOMPARE(dialog->result(), int(QDialog::Accepted));
        });
        const int marketRow = rowOf(QStringLiteral("Market"));
        QCOMPARE(model->index(marketRow, RegisterModel::Category).data().toString(), QStringLiteral("--Split--"));
        QCOMPARE(model->index(marketRow, RegisterModel::Payment).data().toString(), QStringLiteral("40.00"));
        QVERIFY(!(model->flags(model->index(marketRow, RegisterModel::Payment)) & Qt::ItemIsEditable));
        QCOMPARE(market(), QStringLiteral("Groceries -5000")); // Not recorded yet.
        // Enter in the register records it all.
        QTest::keyClick(focused(table), Qt::Key_Return);
        QTRY_COMPARE(market(), QStringLiteral("Groceries -3000, [Card] -1500 -> Card 1500, Household 500"));
        QCOMPARE(value("SELECT memo FROM split WHERE transfer_account_id = 2"), QStringLiteral("statement"));

        // 3. A new transaction is split from the blank row, before its payee.
        QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
        inSplit([&](QDialog*, QTableWidget* lines) {
            QCOMPARE(lines->rowCount(), 1);
            typeAt(lines, 0, 0, QStringLiteral("Groceries"));
            typeAt(lines, 0, 2, QStringLiteral("12"));
            typeAt(lines, 1, 0, QStringLiteral("Savings"));
            typeAt(lines, 1, 2, QStringLiteral("8"));
            QTest::keyClick(fieldAt(lines, 1, 2), Qt::Key_Return);
        });
        table->setCurrentIndex(model->index(static_cast<RegisterModel*>(model)->transactions(), RegisterModel::Payee));
        QTest::keyClick(table, Qt::Key_F2);
        auto* payee = qobject_cast<QLineEdit*>(QApplication::focusWidget());
        QVERIFY(payee);
        QTest::keyClicks(payee, QStringLiteral("Corner"));
        QTest::keyClick(payee, Qt::Key_Return);
        QTRY_COMPARE(value("SELECT group_concat(amount, ' ') FROM (SELECT amount FROM split WHERE txn_id = "
                           "(SELECT id FROM txn WHERE payee = 'Corner' AND account_id = 1) ORDER BY seq)"),
                     QStringLiteral("-1200 -800"));
        QCOMPARE(value("SELECT count(*) FROM txn WHERE account_id = 3 AND payee = 'Corner'"), QStringLiteral("1"));

        // 4. A line whose other side is reconciled in its account can't be
        //    removed: Ctrl+D takes it out of the window, but recording is
        //    refused with the reason, and nothing is saved.
        QVERIFY(window->openLedger({}));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("UPDATE txn SET cleared = 2 WHERE account_id = 2 AND payee = 'Market'");
            });
        }
        QVERIFY(window->openLedger(path));
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Market")), RegisterModel::Payee));
        inSplit([&](QDialog*, QTableWidget* lines) {
            QCOMPARE(text(lines, 1, 0), QStringLiteral("[Card]"));
            fieldAt(lines, 1, 1);
            QTest::keyClick(fieldAt(lines, 1, 1), Qt::Key_D, Qt::ControlModifier);
            QCOMPARE(lines->rowCount(), 3);
            QTest::keyClick(fieldAt(lines, 0, 1), Qt::Key_Return);
        });
        QString refusal;
        QTimer poll;
        poll.setInterval(10);
        QObject::connect(&poll, &QTimer::timeout, [&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); box && refusal.isEmpty()) {
                refusal = box->text();
                box->accept();
            }
        });
        poll.start();
        QCOMPARE(model->index(rowOf(QStringLiteral("Market")), RegisterModel::Payment).data().toString(), QStringLiteral("40.00"));
        QTest::keyClick(focused(table), Qt::Key_Return);
        QTRY_VERIFY(!refusal.isEmpty());
        poll.stop();
        QVERIFY2(refusal.contains(QStringLiteral("reconciled")), qPrintable(refusal));
        QCOMPARE(market(), QStringLiteral("Groceries -3000, [Card] -1500 -> Card 1500, Household 500"));
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window.get()));
        QTest::keyClick(focused(table), Qt::Key_Escape);
        QCOMPARE(static_cast<RegisterModel*>(model)->draftRow(), -1);

        // 5. After reopening, the Split window shows what was recorded.
        QVERIFY(window->openLedger({}));
        window = std::make_unique<MainWindow>();
        window->show();
        QVERIFY(QTest::qWaitForWindowActive(window.get()));
        QVERIFY(window->openLedger(path));
        table = window->findChild<RegisterView*>();
        model = table->model();
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Market")), RegisterModel::Payee));
        inSplit([&](QDialog* dialog, QTableWidget* lines) {
            QCOMPARE(lines->rowCount(), 4);
            QCOMPARE(text(lines, 0, 0), QStringLiteral("Groceries"));
            QCOMPARE(text(lines, 1, 0), QStringLiteral("[Card]"));
            QCOMPARE(text(lines, 1, 1), QStringLiteral("statement"));
            QCOMPARE(text(lines, 2, 2), QStringLiteral("-5.00"));
            QCOMPARE(total(dialog), QStringLiteral("40.00 0.00 40.00"));
            // 6. A remainder left at OK stays in the transaction, on a line
            //    with no category, as in Quicken.
            typeAt(lines, 0, 2, QStringLiteral("25"));
            QTest::keyClick(fieldAt(lines, 0, 2), Qt::Key_Tab);
            QCOMPARE(total(dialog), QStringLiteral("35.00 5.00 40.00"));
            QTest::keyClick(fieldAt(lines, 0, 1), Qt::Key_Return);
        });
        QCOMPARE(model->index(rowOf(QStringLiteral("Market")), RegisterModel::Payment).data().toString(), QStringLiteral("40.00"));
        QTest::keyClick(focused(table), Qt::Key_Return);
        QTRY_COMPARE(value("SELECT group_concat(ifnull(category_id, '-') || ' ' || amount, ', ') FROM (SELECT * FROM split "
                           "WHERE txn_id = (SELECT id FROM txn WHERE payee = 'Market' AND account_id = 1) ORDER BY seq)"),
                     QStringLiteral("1 -2500, - -1500, 2 500, - -500"));
        QVERIFY(window->openLedger({}));
    }

    // Undo and redo (step 6): Ctrl+Z and Ctrl+Y with either keyboard scheme,
    // the field's typing first, then a draft, then recorded changes; the
    // register shows where each happened; it survives a restart.
    void undoRedo()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Undo.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec(R"(
                    INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Card','credit_card');
                    INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');
                    INSERT INTO txn(id,account_id,date,payee) VALUES (1,1,'2025-01-02','Opening');
                    INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES (1,1,0,NULL,100000);
                )");
            }, core::Ledger::Mode::Bulk); // As an import: not a change to undo.
        }
        const auto value = [&path](const std::string& sql) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            auto query = db.prepare(sql);
            return query.step() ? QString::fromStdString(query.text(0)) : QString{};
        };
        for (const bool windowsKeys : {false, true}) {
            QSettings().setValue(QStringLiteral("windowsKeys"), windowsKeys);
            auto window = std::make_unique<MainWindow>();
            window->show();
            QVERIFY(QTest::qWaitForWindowActive(window.get()));
            QVERIFY(window->openLedger(path));
            auto* table = window->findChild<RegisterView*>();
            auto* model = static_cast<RegisterModel*>(table->model());
            auto* undo = window->findChild<QAction*>(QStringLiteral("undo"));
            auto* redo = window->findChild<QAction*>(QStringLiteral("redo"));
            auto* title = window->findChild<QLabel*>(QStringLiteral("registerTitle"));
            const auto field = [] { return qobject_cast<QLineEdit*>(QApplication::focusWidget()); };
            const auto keys = [&field]() -> QWidget* {
                if (auto* popup = QApplication::activePopupWidget())
                    return popup;
                return field();
            };
            const auto activate = [&] {
                if (!QApplication::activeWindow()) {
                    window->activateWindow();
                    QVERIFY(QTest::qWaitForWindowActive(window.get()));
                }
            };
            const auto type = [&](const QString& text) {
                activate();
                QVERIFY(field());
                field()->selectAll();
                for (const QChar c : text)
                    QTest::keyClick(keys(), c.toLatin1());
            };
            const auto tab = [&] { QTest::keyClick(keys(), Qt::Key_Tab); };
            const auto toColumn = [&](int column) {
                activate();
                table->setCurrentIndex(model->index(model->draftRow() >= 0 ? model->draftRow() : model->transactions(), column));
                if (!field())
                    QTest::keyClick(table, Qt::Key_F2);
                QVERIFY(field());
            };
            const auto press = [&](Qt::Key key, Qt::KeyboardModifiers modifiers) {
                activate();
                QTest::keyClick(focused(table), key, modifiers);
            };
            const auto count = [&](const char* payee) {
                return value("SELECT count(*) FROM txn WHERE payee = '" + std::string(payee) + "'").toInt();
            };
            const auto current = [&] {
                return model->index(table->currentIndex().row(), RegisterModel::Payee).data().toString();
            };

            if (!windowsKeys) {
                // 1. Nothing recorded since the import: nothing to undo.
                QVERIFY(!undo->isEnabled());
                QVERIFY(!redo->isEnabled());

                // 2. A recorded transaction: Ctrl+Z takes it back, Ctrl+Y puts
                //    it back. The menu names it.
                press(Qt::Key_N, Qt::ControlModifier);
                toColumn(RegisterModel::Payee);
                type(QStringLiteral("Market"));
                tab();
                type(QStringLiteral("groc"));
                toColumn(RegisterModel::Payment);
                type(QStringLiteral("12"));
                QTest::keyClick(keys(), Qt::Key_Return);
                QTRY_COMPARE(count("Market"), 1);
                const QString date = value("SELECT date FROM txn WHERE payee = 'Market'");
                QTRY_COMPARE(undo->text(), QStringLiteral("&Undo new transaction Market, %1").arg(date));
                press(Qt::Key_Z, Qt::ControlModifier);
                QTRY_COMPARE(count("Market"), 0);
                QVERIFY(window->statusBar()->currentMessage().startsWith(QStringLiteral("Undone: new transaction Market")));
                QCOMPARE(redo->text(), QStringLiteral("&Redo new transaction Market, %1").arg(date));
                press(Qt::Key_Y, Qt::ControlModifier);
                QTRY_COMPARE(count("Market"), 1);
                QCOMPARE(current(), QStringLiteral("Market")); // Shown where it happened.
                QVERIFY(!redo->isEnabled());

                // 3. Typing in a field is taken back first, by the field.
                press(Qt::Key_N, Qt::ControlModifier);
                toColumn(RegisterModel::Payee);
                type(QStringLiteral("abc"));
                QTest::keyClick(field(), Qt::Key_Z, Qt::ControlModifier);
                QVERIFY(field()->text().isEmpty());
                QCOMPARE(count("Market"), 1);

                // 4. Then a draft: the first Undo abandons it, the next takes
                //    back the last recorded change.
                type(QStringLiteral("Draft"));
                tab();
                QVERIFY(model->draftRow() >= 0);
                QTRY_COMPARE(undo->text(), QStringLiteral("&Undo Unrecorded Changes"));
                press(Qt::Key_Z, Qt::ControlModifier);
                QCOMPARE(model->draftRow(), -1);
                QCOMPARE(count("Market"), 1);
                press(Qt::Key_Z, Qt::ControlModifier);
                QTRY_COMPARE(count("Market"), 0);
                press(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
                QTRY_COMPARE(count("Market"), 1);

                // 5. Both sides of a transfer, from the other account's
                //    register; and a change in another account opens it.
                press(Qt::Key_N, Qt::ControlModifier);
                toColumn(RegisterModel::Payee);
                type(QStringLiteral("Pay card"));
                tab();
                type(QStringLiteral("card"));
                toColumn(RegisterModel::Payment);
                type(QStringLiteral("50"));
                QTest::keyClick(keys(), Qt::Key_Return);
                QTRY_COMPARE(count("Pay card"), 2);
                for (int row = 0; row < model->transactions(); ++row)
                    if (model->index(row, RegisterModel::Payee).data().toString() == QStringLiteral("Pay card"))
                        table->setCurrentIndex(model->index(row, RegisterModel::Payee));
                press(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
                QTRY_COMPARE(title->text(), QStringLiteral("Card"));
                press(Qt::Key_Z, Qt::ControlModifier);
                QTRY_COMPARE(count("Pay card"), 0);
                QCOMPARE(title->text(), QStringLiteral("Card"));
                press(Qt::Key_Y, Qt::ControlModifier);
                QTRY_COMPARE(count("Pay card"), 2);
                QCOMPARE(title->text(), QStringLiteral("Card"));
                QCOMPARE(current(), QStringLiteral("Pay card"));
                press(Qt::Key_Z, Qt::ControlModifier); // The transfer.
                QTRY_COMPARE(count("Pay card"), 0);
                press(Qt::Key_Z, Qt::ControlModifier); // Market, in Checking.
                QTRY_COMPARE(count("Market"), 0);
                QCOMPARE(title->text(), QStringLiteral("Card")); // Gone, so nothing to show elsewhere.
                press(Qt::Key_Y, Qt::ControlModifier); // Market again: shown in Checking.
                QTRY_COMPARE(title->text(), QStringLiteral("Checking"));
                QCOMPARE(current(), QStringLiteral("Market"));
                // Leave the transfer undone, to redo after a restart.
                QVERIFY(redo->text().startsWith(QStringLiteral("&Redo new transaction Pay card")));
            } else {
                // 6. After a restart, with Windows keys: the transfer can still
                //    be redone, and a new change then abandons it.
                QVERIFY(redo->isEnabled());
                QVERIFY(redo->text().startsWith(QStringLiteral("&Redo new transaction Pay card")));
                press(Qt::Key_Y, Qt::ControlModifier);
                QTRY_COMPARE(count("Pay card"), 2);
                press(Qt::Key_Z, Qt::ControlModifier);
                QTRY_COMPARE(count("Pay card"), 0);
                press(Qt::Key_N, Qt::ControlModifier);
                toColumn(RegisterModel::Payee);
                type(QStringLiteral("Bakery"));
                toColumn(RegisterModel::Payment);
                type(QStringLiteral("3"));
                QTest::keyClick(keys(), Qt::Key_Return);
                QTRY_COMPARE(count("Bakery"), 1);
                QTRY_VERIFY(!redo->isEnabled());
                QVERIFY(undo->text().startsWith(QStringLiteral("&Undo new transaction Bakery")));
            }
            QVERIFY(window->openLedger({}));
        }
    }

    // The step 6 review: Redo with typing in the first field asks about it,
    // after a restart, under both keyboard schemes. Cancel keeps the typing
    // and the redo; Discard goes on to redo; Record saves the typing and,
    // being a new change, leaves nothing to redo.
    void redoKeepsTyping()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Redo.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank');"
                          "INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');");
            }, core::Ledger::Mode::Bulk);
        }
        const auto value = [&path](const std::string& sql) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            auto query = db.prepare(sql);
            return query.step() ? QString::fromStdString(query.text(0)) : QString{};
        };
        const auto count = [&](const char* where) {
            return value(std::string("SELECT count(*) FROM txn WHERE ") + where).toInt();
        };
        for (const bool windowsKeys : {false, true}) {
            QSettings().setValue(QStringLiteral("windowsKeys"), windowsKeys);
            // A recorded change, undone, then the ledger reopened.
            {
                core::Database db(path.toStdString());
                core::Ledger ledger(db);
                core::saveEntry(ledger, core::Entry{0, 1, "2025-02-01", "", "Market", "", core::EntryLine{1, std::nullopt, "", -100}});
                core::undo(ledger);
            }
            MainWindow window;
            window.show();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QVERIFY(window.openLedger(path));
            auto* table = window.findChild<RegisterView*>();
            auto* model = static_cast<RegisterModel*>(table->model());
            auto* redo = window.findChild<QAction*>(QStringLiteral("redo"));
            QVERIFY(redo->isEnabled());
            const auto field = [] { return qobject_cast<QLineEdit*>(QApplication::focusWidget()); };
            const auto activate = [&] {
                if (!QApplication::activeWindow()) {
                    window.activateWindow();
                    QVERIFY(QTest::qWaitForWindowActive(&window));
                }
            };
            // Types in the blank row's memo, staying in the field.
            const auto typeMemo = [&] {
                activate();
                table->setCurrentIndex(model->index(model->transactions(), RegisterModel::Memo));
                if (!field())
                    QTest::keyClick(table, Qt::Key_F2);
                QVERIFY(field());
                field()->selectAll();
                QTest::keyClicks(field(), QStringLiteral("keepme"));
                QCOMPARE(model->draftRow(), -1); // Not yet a change to the row.
            };
            // Presses a redo key and answers the box about the typing.
            const auto redoAnswering = [&](QKeyCombination chord, QMessageBox::StandardButton answer) {
                QString asked;
                QTimer poll;
                poll.setInterval(10);
                QObject::connect(&poll, &QTimer::timeout, [&] {
                    if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); box && asked.isEmpty()) {
                        asked = box->text();
                        box->button(answer)->click();
                    }
                });
                poll.start();
                if (!QApplication::activeWindow()) {
                    window.activateWindow();
                    if (!QTest::qWaitForWindowActive(&window))
                        return QStringLiteral("(window not active)");
                }
                QTest::keyClick(field() ? static_cast<QWidget*>(field()) : table, chord.key(), chord.keyboardModifiers());
                (void)QTest::qWaitFor([&] { return !asked.isEmpty(); }, 3000); // Said below if not.
                return asked.isEmpty() ? QStringLiteral("(no box appeared)") : asked;
            };
            const auto ctrlY = QKeyCombination(Qt::ControlModifier, Qt::Key_Y);
            const auto ctrlShiftZ = QKeyCombination(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_Z);

            typeMemo();
            const QString asked = redoAnswering(ctrlY, QMessageBox::Cancel);
            QVERIFY2(asked.contains(QStringLiteral("haven't been recorded")), qPrintable(asked));
            QCOMPARE(model->index(model->draftRow(), RegisterModel::Memo).data().toString(), QStringLiteral("keepme"));
            QVERIFY(redo->isEnabled());
            QCOMPARE(count("payee = 'Market'"), 0);

            QVERIFY(redoAnswering(ctrlShiftZ, QMessageBox::Discard).contains(QStringLiteral("haven't been recorded")));
            QTRY_COMPARE(count("payee = 'Market'"), 1);
            QCOMPARE(count("memo = 'keepme'"), 0);
            activate();
            QTest::keyClick(field() ? static_cast<QWidget*>(field()) : table, Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(count("payee = 'Market'"), 0);

            typeMemo();
            QVERIFY(redoAnswering(windowsKeys ? ctrlShiftZ : ctrlY, QMessageBox::Save) // Record.
                        .contains(QStringLiteral("haven't been recorded")));
            QTRY_COMPARE(count("memo = 'keepme'"), 1);
            QCOMPARE(count("payee = 'Market'"), 0); // Nothing redone after a new change.
            QTRY_VERIFY(!redo->isEnabled());
            QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("nothing to redo")));
            QVERIFY(window.openLedger({}));
            // Ready for the next scheme: start again from no typing recorded.
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) { file.exec("DELETE FROM txn WHERE memo = 'keepme'"); });
        }
    }

    // Reconciled transactions are grey, in the system's disabled text color,
    // until they're being changed; others keep the normal color.
    void reconciledGrey()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Grey.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank');"
                          "INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');"
                          "INSERT INTO txn(id,account_id,date,payee,cleared) VALUES (1,1,'2025-01-01','Done',2),"
                          "(2,1,'2025-01-02','Cleared',1),(3,1,'2025-01-03','Open',0);"
                          "INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES (1,1,0,1,-100),(2,2,0,1,-200),"
                          "(3,3,0,1,-300);");
            }, core::Ledger::Mode::Bulk);
        }
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        auto* table = window.findChild<RegisterView*>();
        auto* model = static_cast<RegisterModel*>(table->model());
        const QBrush grey = QGuiApplication::palette().brush(QPalette::Disabled, QPalette::Text);
        for (int column = 0; column < model->columnCount(); ++column) {
            QCOMPARE(model->index(0, column).data(Qt::ForegroundRole).value<QBrush>(), grey);
            QVERIFY(!model->index(1, column).data(Qt::ForegroundRole).isValid());
            QVERIFY(!model->index(2, column).data(Qt::ForegroundRole).isValid());
            QVERIFY(!model->index(3, column).data(Qt::ForegroundRole).isValid()); // The blank row.
        }
        // Being changed: the normal color.
        QVERIFY(model->setData(model->index(0, RegisterModel::Memo), QStringLiteral("x")));
        QVERIFY(!model->index(0, RegisterModel::Payee).data(Qt::ForegroundRole).isValid());
    }

    // The date format: the system's short format or ISO, chosen in View →
    // Date Format, used in the register, its date field and the status bar,
    // and kept for the next window.
    void dateFormatPreference()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Dates.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank');"
                          "INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');"
                          "INSERT INTO txn(id,account_id,date,payee) VALUES (1,1,'2026-03-04','Shop');"
                          "INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES (1,1,0,1,-100);");
            }, core::Ledger::Mode::Bulk);
        }
        // US English, so the system's format isn't ISO wherever this runs.
        const QLocale before;
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        const auto back = qScopeGuard([before] {
            QLocale::setDefault(before);
            DateEdit::reload();
        });
        const QDate day(2026, 3, 4);
        const QString system = day.toString(DateEdit::formatFor(QLocale()));
        QCOMPARE(system, QStringLiteral("3/4/2026"));
        const QString iso = QStringLiteral("2026-03-04");
        const auto check = [&](MainWindow& window, const QString& shown) {
            auto* table = window.findChild<RegisterView*>();
            auto* model = static_cast<RegisterModel*>(table->model());
            QCOMPARE(model->index(0, RegisterModel::Date).data().toString(), shown);
            QVERIFY2(window.statusBar()->currentMessage().contains(QDate::currentDate().toString(DateEdit::format())),
                     qPrintable(window.statusBar()->currentMessage()));
            // The date field shows and reads the same format.
            table->setCurrentIndex(model->index(0, RegisterModel::Date));
            auto* field = qobject_cast<DateEdit*>(table->indexWidget(table->currentIndex()));
            QVERIFY(field);
            QCOMPARE(field->text(), shown);
            QCOMPARE(field->date(), day);
            QVERIFY(table->columnWidth(RegisterModel::Date) >= table->fontMetrics().horizontalAdvance(shown));
        };
        {
            MainWindow window;
            window.show();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QVERIFY(window.openLedger(path));
            QVERIFY(window.findChild<QAction*>(QStringLiteral("systemDates"))->isChecked());
            check(window, system);
            // Search finds a date as shown, and as ISO, in either format.
            auto* model = static_cast<RegisterModel*>(window.findChild<RegisterView*>()->model());
            QVERIFY(model->matches(0, system));
            QVERIFY(model->matches(0, iso));
            window.findChild<QAction*>(QStringLiteral("isoDates"))->trigger();
            QCOMPARE(DateEdit::format(), QStringLiteral("yyyy-MM-dd"));
            QVERIFY(model->matches(0, iso));
            window.findChild<RegisterView*>()->setCurrentIndex({});
            check(window, iso);
        }
        {
            MainWindow window; // Kept.
            window.show();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QVERIFY(window.openLedger(path));
            QVERIFY(window.findChild<QAction*>(QStringLiteral("isoDates"))->isChecked());
            check(window, iso);
            window.findChild<QAction*>(QStringLiteral("systemDates"))->trigger();
            window.findChild<RegisterView*>()->setCurrentIndex({});
            check(window, system);
        }
    }

    // Column widths: at a 1920-pixel screen's width at 100%, 150% and 200%,
    // Payee and Memo share what the fixed columns leave, and the columns
    // fill the register without scrolling. Widths the user sets are kept,
    // in a new window too, until reset.
    void columnWidths()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Widths.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank');");
            }, core::Ledger::Mode::Bulk);
        }
        const auto open = [&](MainWindow& window, int width) {
            window.resize(width, 700);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            QVERIFY(window.openLedger(path));
        };
        const auto widthOf = [](QTableView* table, int column) { return table->columnWidth(column); };
        const auto total = [](QTableView* table) {
            int sum = 0;
            for (int column = 0; column < table->model()->columnCount(); ++column)
                if (!table->isColumnHidden(column))
                    sum += table->columnWidth(column);
            return sum;
        };
        // Widest to narrowest: the register scrolls only once Payee, Memo and
        // Category are as narrow as they go (as at 960), which depends on
        // the font; at 1920 everything fits.
        std::map<int, std::array<int, 3>> flexible;
        std::map<int, bool> scrolled;
        for (const int width : {1920, 1280, 960}) {
            MainWindow window;
            open(window, width);
            auto* table = window.findChild<RegisterView*>();
            QTRY_VERIFY(table->viewport()->width() > 0);
            const int payee = widthOf(table, RegisterModel::Payee), memo = widthOf(table, RegisterModel::Memo);
            const int least = table->fontMetrics().horizontalAdvance(QStringLiteral("Corner cafe & bak"));
            QVERIFY2(payee >= least, qPrintable(QStringLiteral("%1: payee %2 < %3").arg(width).arg(payee).arg(least)));
            QVERIFY2(memo > table->fontMetrics().horizontalAdvance(QStringLiteral("Memo")),
                     qPrintable(QStringLiteral("%1: memo %2").arg(width).arg(memo)));
            scrolled[width] = total(table) > table->viewport()->width() + 1;
            if (!scrolled[width]) // It fits: no spare left over.
                QVERIFY2(std::abs(total(table) - table->viewport()->width()) <= 1,
                         qPrintable(QStringLiteral("%1: %2 of %3").arg(width).arg(total(table)).arg(table->viewport()->width())));
            flexible[width] = {payee, memo, widthOf(table, RegisterModel::Category)};
        }
        QVERIFY(!scrolled[1920]);
        for (const int width : {1920, 1280})
            if (scrolled[width])
                QVERIFY2(flexible[width] == flexible[960], qPrintable(QStringLiteral("%1 scrolls before its least").arg(width)));
        // The user widens Category and Payee: kept, in a new window too.
        int category = 0, payeeShare = 0;
        {
            MainWindow window;
            open(window, 1920); // Wide enough for the least widths in any font.
            auto* table = window.findChild<RegisterView*>();
            category = widthOf(table, RegisterModel::Category) + 40;
            table->horizontalHeader()->resizeSection(RegisterModel::Category, category);
            QCOMPARE(widthOf(table, RegisterModel::Category), category);
            QVERIFY(std::abs(total(table) - table->viewport()->width()) <= 1);
            const int wider = widthOf(table, RegisterModel::Payee) + 60;
            table->horizontalHeader()->resizeSection(RegisterModel::Payee, wider);
            QVERIFY(std::abs(widthOf(table, RegisterModel::Payee) - wider) <= 1);
            payeeShare = widthOf(table, RegisterModel::Payee);
        }
        {
            MainWindow window;
            open(window, 1920); // Wide enough for the least widths in any font.
            auto* table = window.findChild<RegisterView*>();
            QCOMPARE(widthOf(table, RegisterModel::Category), category);
            QVERIFY(std::abs(widthOf(table, RegisterModel::Payee) - payeeShare) <= 2);
            // Memo hidden: Payee takes it all.
            QSettings().setValue(QStringLiteral("hiddenColumns"), QStringList{QStringLiteral("Memo")});
            static_cast<RegisterView*>(table)->applyColumns();
            QVERIFY(std::abs(total(table) - table->viewport()->width()) <= 1);
            QSettings().remove(QStringLiteral("hiddenColumns"));
            static_cast<RegisterView*>(table)->applyColumns();
            // A Payee share of 85% in a narrow window still leaves Memo its
            // least, and the columns fit.
            QSettings().setValue(QStringLiteral("payeeShare"), 0.85);
            window.resize(1600, 700); // Narrower, though the least widths still fit.
            QTRY_VERIFY2(std::abs(total(table) - table->viewport()->width()) <= 1,
                         qPrintable(QStringLiteral("%1 of %2").arg(total(table)).arg(table->viewport()->width())));
            QVERIFY2(widthOf(table, RegisterModel::Memo)
                         >= table->fontMetrics().horizontalAdvance(QStringLiteral("Memo text")),
                     qPrintable(QString::number(widthOf(table, RegisterModel::Memo))));
            // Reset: as at first.
            std::unique_ptr<QMenu> menu(static_cast<RegisterView*>(table)->columnMenu());
            auto* reset = menu->findChild<QAction*>(QStringLiteral("resetWidths"));
            QVERIFY(reset);
            reset->trigger();
            QVERIFY(widthOf(table, RegisterModel::Category) < category);
            QVERIFY(!QSettings().contains(QStringLiteral("columnWidths")));
        }
    }

    // The step 7 review: the other sides of transfers. Changing a transfer
    // whose other side is reconciled warns, naming that account; so does
    // moving the other side to another account, or deleting it, in a simple
    // row or a split's line. Cancel keeps both sides and the draft; Record
    // changes both. A memo is this side's own: no warning.
    void transferWarnings()
    {
        answerWarnings_ = false;
        const auto restore = qScopeGuard([this] { answerWarnings_ = true; });
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Transfers.hasten"));
        const std::string today = QDate::currentDate().toString(Qt::ISODate).toStdString();
        qint64 simple = 0, split = 0;
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Home','bank'),(2,'Savings','bank'),(3,'Other','bank');"
                          "INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');");
            }, core::Ledger::Mode::Bulk);
            simple = core::saveEntry(ledger, core::Entry{0, 1, today, "", "Move", "", core::EntryLine{std::nullopt, 2, "", -100}});
            core::Entry entry{0, 1, today, "", "Mixed", "", std::nullopt};
            entry.lines = std::vector<core::EntryLine>{core::EntryLine{std::nullopt, 2, "", -300},
                                                       core::EntryLine{1, std::nullopt, "", -50}};
            split = core::saveEntry(ledger, entry);
            ledger.write([](core::Database& file) { file.exec("UPDATE txn SET cleared = 2 WHERE account_id = 2"); },
                         core::Ledger::Mode::Bulk); // Reconciled in Savings only.
        }
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        auto* table = window.findChild<RegisterView*>();
        auto* model = static_cast<RegisterModel*>(table->model());
        QCOMPARE(window.findChild<QLabel*>(QStringLiteral("registerTitle"))->text(), QStringLiteral("Home"));
        const int row = model->findTransaction(simple);
        QVERIFY(row >= 0);
        const auto warned = [&] { return model->warnings().join(QStringLiteral(" | ")); };
        const auto value = [&](const std::string& sql) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            return db.queryInt(sql);
        };
        const auto partner = [&](qint64 txn) {
            return "(SELECT p.txn_id FROM split s JOIN split p ON p.id = s.partner_id WHERE s.txn_id = "
                   + std::to_string(txn) + " AND s.transfer_account_id IS NOT NULL)";
        };

        // A memo: this side's own.
        QVERIFY(model->setData(model->index(row, RegisterModel::Memo), QStringLiteral("note")));
        QVERIFY2(warned().isEmpty(), qPrintable(warned()));
        model->discard();
        // The amount: the reconciled other side in Savings changes.
        QVERIFY(model->setData(model->index(row, RegisterModel::Payment), QStringLiteral("25")));
        QVERIFY2(warned().contains(QStringLiteral("in Savings, has been reconciled")), qPrintable(warned()));
        model->discard();
        // The payee, where both sides agree: so does the other side's.
        QVERIFY(model->setData(model->index(row, RegisterModel::Payee), QStringLiteral("Moved")));
        QVERIFY2(warned().contains(QStringLiteral("in Savings, has been reconciled")), qPrintable(warned()));
        model->discard();

        // The box, by Enter: Cancel keeps both sides and the draft; Record
        // changes both.
        const auto enterAnswering = [&](const QString& button) {
            QString asked;
            QTimer poll;
            poll.setInterval(5);
            QObject::connect(&poll, &QTimer::timeout, [&] {
                if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); box && asked.isEmpty()) {
                    asked = box->text();
                    for (auto* each : box->buttons())
                        if (each->text().remove(QLatin1Char('&')) == button)
                            each->click();
                }
            });
            poll.start();
            window.activateWindow();
            (void)QTest::qWaitForWindowActive(&window);
            QTest::keyClick(QApplication::focusWidget() ? QApplication::focusWidget() : table, Qt::Key_Return);
            (void)QTest::qWaitFor([&] { return !asked.isEmpty(); }, 3000); // Said below if not.
            return asked.isEmpty() ? QStringLiteral("(no box appeared)") : asked;
        };
        table->setCurrentIndex(model->index(row, RegisterModel::Payment));
        QTest::keyClick(table, Qt::Key_F2);
        QTRY_VERIFY(qobject_cast<QLineEdit*>(QApplication::focusWidget()));
        auto* field = qobject_cast<QLineEdit*>(QApplication::focusWidget());
        field->selectAll();
        QTest::keyClicks(field, QStringLiteral("25"));
        QString asked = enterAnswering(QStringLiteral("Cancel"));
        QVERIFY2(asked.contains(QStringLiteral("in Savings, has been reconciled")), qPrintable(asked));
        QTRY_COMPARE(model->draftRow(), row);
        QCOMPARE(value("SELECT amount FROM split WHERE txn_id = " + partner(simple)), 100);
        asked = enterAnswering(QStringLiteral("Record"));
        QTRY_COMPARE(value("SELECT amount FROM split WHERE txn_id = " + partner(simple)), 2500);
        QCOMPARE(value("SELECT amount FROM split WHERE txn_id = " + std::to_string(simple)), -2500);

        // Moving the other side, both uncleared, to Other: says from where
        // to where. Cancel leaves it in Savings; Record moves it.
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) { file.exec("UPDATE txn SET cleared = 0"); }, core::Ledger::Mode::Bulk);
        }
        window.openLedger(path);
        const int moving = model->findTransaction(simple);
        QVERIFY(model->setData(model->index(moving, RegisterModel::Category), QStringLiteral("Other")));
        QVERIFY2(warned() == QStringLiteral("This moves the other side of the transfer from Savings to Other."),
                 qPrintable(warned()));
        model->discard();
        QVERIFY(model->setData(model->index(moving, RegisterModel::Category), QStringLiteral("Groceries")));
        QVERIFY2(warned() == QStringLiteral("This deletes the other side of the transfer, in Savings."), qPrintable(warned()));
        model->discard();
        window.activateWindow(); // The offscreen platform drops activation after a box; not needed below.
        (void)QTest::qWaitForWindowActive(&window);
        table->setCurrentIndex(model->index(moving, RegisterModel::Category));
        if (!table->indexWidget(table->currentIndex()))
            QTest::keyClick(table, Qt::Key_F2);
        QTRY_VERIFY(qobject_cast<QLineEdit*>(table->indexWidget(table->currentIndex())));
        field = qobject_cast<QLineEdit*>(table->indexWidget(table->currentIndex()));
        field->setFocus();
        field->setText(QStringLiteral("[Other]"));
        asked = enterAnswering(QStringLiteral("Cancel"));
        QVERIFY2(asked.contains(QStringLiteral("from Savings to Other")), qPrintable(asked));
        QCOMPARE(value("SELECT account_id FROM txn WHERE id = " + partner(simple)), 2);
        asked = enterAnswering(QStringLiteral("Record"));
        QTRY_COMPARE(value("SELECT account_id FROM txn WHERE id = " + partner(simple)), 3);

        // A split's transfer line moved in the Split window.
        const int mixed = model->findTransaction(split);
        std::vector<RegisterModel::SplitLine> lines;
        for (const auto& part : model->line(mixed).parts)
            lines.push_back({part.split, part.category, part.memo, part.cents, part.partnerFixed, part.unpaired});
        QCOMPARE(lines.front().category, QStringLiteral("[Savings]"));
        lines.front().category = QStringLiteral("[Other]");
        model->setSplitLines(mixed, lines);
        QVERIFY2(warned() == QStringLiteral("This moves the other side of the transfer from Savings to Other."),
                 qPrintable(warned()));
        // Its memo alone: none.
        lines.front().category = QStringLiteral("[Savings]");
        lines.front().memo = QStringLiteral("note");
        model->setSplitLines(mixed, lines);
        QVERIFY2(warned().isEmpty(), qPrintable(warned()));
        model->discard();

        // From Savings, the other side of Home's split, now reconciled: a
        // split there keeps its own payee, so changing this payee alone
        // warns of nothing and leaves Home's as it was.
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([split](core::Database& file) {
                file.exec("UPDATE txn SET cleared = 2 WHERE id = " + std::to_string(split));
            }, core::Ledger::Mode::Bulk);
        }
        window.openLedger(path);
        auto* accounts = window.findChild<QTreeWidget*>();
        const auto found = accounts->findItems(QStringLiteral("Savings"), Qt::MatchRecursive | Qt::MatchExactly);
        QCOMPARE(found.size(), 1);
        emit accounts->itemClicked(found.front(), 0);
        QCOMPARE(window.findChild<QLabel*>(QStringLiteral("registerTitle"))->text(), QStringLiteral("Savings"));
        int side = -1;
        for (int each = 0; each < model->transactions(); ++each)
            if (model->line(each).payee == QStringLiteral("Mixed"))
                side = each;
        QVERIFY(side >= 0);
        QVERIFY(model->line(side).parts.front().partnerFixed);
        QVERIFY(model->setData(model->index(side, RegisterModel::Payee), QStringLiteral("Mine")));
        QVERIFY2(warned().isEmpty(), qPrintable(warned()));
        QVERIFY(model->record() != 0);
        QCOMPARE(value("SELECT count(*) FROM txn WHERE id = " + std::to_string(split) + " AND payee = 'Mixed'"), 1);
        QCOMPARE(value("SELECT count(*) FROM txn WHERE account_id = 2 AND payee = 'Mine'"), 1);
        // The ordinary transfer still warns: its reconciled other side's
        // payee follows.
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) { file.exec("UPDATE txn SET cleared = 2 WHERE account_id = 3"); },
                         core::Ledger::Mode::Bulk);
        }
        window.openLedger(path);
        emit accounts->itemClicked(accounts->findItems(QStringLiteral("Home"), Qt::MatchRecursive | Qt::MatchExactly).front(), 0);
        const int plain = model->findTransaction(simple);
        QVERIFY(model->setData(model->index(plain, RegisterModel::Payee), QStringLiteral("Renamed")));
        QVERIFY2(warned().contains(QStringLiteral("in Other, has been reconciled")), qPrintable(warned()));
        model->discard();
    }

    // Payees and categories get a capital first letter as typed, and each
    // subcategory's; the rest is as typed, and a capital typed stays.
    void capitalsAsTyped()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Caps.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank');"
                          "INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');");
            }, core::Ledger::Mode::Bulk);
        }
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        auto* table = window.findChild<RegisterView*>();
        auto* model = static_cast<RegisterModel*>(table->model());
        const auto typeInto = [&](int column, const QString& text) {
            table->setCurrentIndex(model->index(model->transactions(), column));
            auto* field = qobject_cast<QLineEdit*>(QApplication::focusWidget());
            if (!field) {
                QTest::keyClick(table, Qt::Key_F2);
                field = qobject_cast<QLineEdit*>(QApplication::focusWidget());
            }
            if (!field)
                return QStringLiteral("(no field)");
            field->selectAll();
            QTest::keyClicks(field, text);
            return field->text();
        };
        QCOMPARE(typeInto(RegisterModel::Payee, QStringLiteral("corner cafe")), QStringLiteral("Corner cafe"));
        QCOMPARE(typeInto(RegisterModel::Payee, QStringLiteral("McDonald")), QStringLiteral("McDonald"));
        QCOMPARE(typeInto(RegisterModel::Category, QStringLiteral("dining:lunch")), QStringLiteral("Dining:Lunch"));
        // Completing an existing name keeps its spelling.
        QCOMPARE(typeInto(RegisterModel::Category, QStringLiteral("gro")).left(3), QStringLiteral("Gro"));
        // Other fields are as typed.
        QCOMPARE(typeInto(RegisterModel::Memo, QStringLiteral("note")), QStringLiteral("note"));
        // A letter with no capital of its own (ĸ) is typed once, as it is:
        // counted as it reaches each field, at the start and after ":".
        struct Count : QObject {
            int presses = 0;
            bool eventFilter(QObject*, QEvent* event) override
            {
                if (event->type() == QEvent::KeyPress)
                    ++presses;
                return presses > 20; // Stops a runaway rather than hanging.
            }
        };
        for (const auto& [column, before] : {std::pair{int(RegisterModel::Payee), QString()},
                                             std::pair{int(RegisterModel::Category), QString()},
                                             std::pair{int(RegisterModel::Category), QStringLiteral("Dining:")}}) {
            table->setCurrentIndex(model->index(model->transactions(), column));
            auto* field = qobject_cast<QLineEdit*>(table->indexWidget(table->currentIndex()));
            if (!field) {
                QTest::keyClick(table, Qt::Key_F2);
                field = qobject_cast<QLineEdit*>(table->indexWidget(table->currentIndex()));
            }
            QVERIFY(field);
            field->setText(before);
            field->end(false);
            Count count;
            field->installEventFilter(&count); // Installed last: sees each press first.
            QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(QChar(0x0138)));
            QApplication::sendEvent(field, &press);
            field->removeEventFilter(&count);
            QCOMPARE(count.presses, 1);
            QCOMPARE(field->text(), before + QChar(0x0138));
        }
        model->discard();
    }

    // Warnings before recording: a date more than a year back or three months
    // ahead, a check number already used in the account, a change to a
    // reconciled transaction; only what the row changes. Cancel keeps the
    // changes to correct; Record records.
    void recordWarnings()
    {
        answerWarnings_ = false;
        const auto restore = qScopeGuard([this] { answerWarnings_ = true; });
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Warn.hasten"));
        const QDate today = QDate::currentDate();
        const auto iso = [](const QDate& date) { return date.toString(Qt::ISODate).toStdString(); };
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([&](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Savings','bank');"
                          "INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');"
                          "INSERT INTO txn(id,account_id,date,num,payee,cleared) VALUES "
                          "(1,1,'" + iso(today.addYears(-3)) + "','101','Old',0),"
                          "(2,1,'" + iso(today.addDays(-2)) + "','ATM','Recent',2),"
                          "(3,2,'" + iso(today.addDays(-1)) + "','202','Elsewhere',0);"
                          "INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES (1,1,0,1,-100),(2,2,0,1,-200),"
                          "(3,3,0,1,-300);");
            }, core::Ledger::Mode::Bulk);
        }
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        auto* table = window.findChild<RegisterView*>();
        auto* model = static_cast<RegisterModel*>(table->model());
        const int blank = model->transactions();
        const auto draft = [&](int row, int column, const QVariant& value) {
            QVERIFY(model->setData(model->index(row, column), value));
        };
        const auto warned = [&] { return model->warnings().join(QStringLiteral(" | ")); };

        // The logic, row by row.
        draft(blank, RegisterModel::Date, today.addYears(-1).addDays(-1));
        QVERIFY2(warned().contains(QStringLiteral("more than a year ago")), qPrintable(warned()));
        draft(blank, RegisterModel::Date, today.addYears(-1).addDays(1));
        QVERIFY2(warned().isEmpty(), qPrintable(warned()));
        draft(blank, RegisterModel::Date, today.addMonths(3).addDays(1));
        QVERIFY2(warned().contains(QStringLiteral("three months ahead")), qPrintable(warned()));
        draft(blank, RegisterModel::Date, today.addMonths(3));
        QVERIFY2(warned().isEmpty(), qPrintable(warned()));
        draft(blank, RegisterModel::Num, QStringLiteral("101"));
        QVERIFY2(warned().contains(QStringLiteral("Check number 101 is already used")), qPrintable(warned()));
        draft(blank, RegisterModel::Num, QStringLiteral("202")); // Used in another account only.
        QVERIFY2(warned().isEmpty(), qPrintable(warned()));
        draft(blank, RegisterModel::Num, QStringLiteral("ATM")); // Not a check number.
        QVERIFY2(warned().isEmpty(), qPrintable(warned()));
        model->discard();
        // An old transaction changed in its memo only: nothing to warn about.
        draft(0, RegisterModel::Memo, QStringLiteral("note"));
        QVERIFY2(warned().isEmpty(), qPrintable(warned()));
        model->discard();
        // The reconciled one, whatever changes; with an old date, both.
        draft(1, RegisterModel::Memo, QStringLiteral("note"));
        QVERIFY2(warned().contains(QStringLiteral("has been reconciled")), qPrintable(warned()));
        draft(1, RegisterModel::Date, today.addYears(-2));
        QCOMPARE(model->warnings().size(), 2);
        model->discard();

        // The box: Cancel keeps the changes, Record records them.
        const auto enterAnswering = [&](const QString& button) {
            QString asked;
            QTimer poll;
            poll.setInterval(5);
            QObject::connect(&poll, &QTimer::timeout, [&] {
                if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); box && asked.isEmpty()) {
                    asked = box->objectName() + QStringLiteral(": ") + box->text();
                    for (auto* each : box->buttons())
                        if (each->text().remove(QLatin1Char('&')) == button)
                            each->click();
                }
            });
            poll.start();
            window.activateWindow();
            if (!QTest::qWaitForWindowActive(&window))
                return QStringLiteral("(window not active)");
            QTest::keyClick(QApplication::focusWidget() ? QApplication::focusWidget() : table, Qt::Key_Return);
            (void)QTest::qWaitFor([&] { return !asked.isEmpty(); }, 3000); // Said below if not.
            return asked.isEmpty() ? QStringLiteral("(no box appeared)") : asked;
        };
        const auto count = [&](const char* where) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            return db.queryInt(std::string("SELECT count(*) FROM txn WHERE ") + where);
        };
        table->setCurrentIndex(model->index(1, RegisterModel::Memo));
        QTest::keyClick(table, Qt::Key_F2);
        QTRY_VERIFY(qobject_cast<QLineEdit*>(QApplication::focusWidget()));
        QTest::keyClicks(QApplication::focusWidget(), QStringLiteral("changed"));
        QString asked = enterAnswering(QStringLiteral("Cancel"));
        QVERIFY2(asked.startsWith(QStringLiteral("recordWarning:")) && asked.contains(QStringLiteral("reconciled")),
                 qPrintable(asked));
        QTRY_COMPARE(model->draftRow(), 1);
        QCOMPARE(count("memo LIKE '%changed%'"), 0);
        asked = enterAnswering(QStringLiteral("Record"));
        QVERIFY2(asked.startsWith(QStringLiteral("recordWarning:")), qPrintable(asked));
        QTRY_COMPARE(count("memo LIKE '%changed%'"), 1);
        QCOMPARE(model->draftRow(), -1);
        // Deleting a reconciled transaction says so; No keeps it.
        QString deleting;
        QTimer watch;
        watch.setInterval(5);
        QObject::connect(&watch, &QTimer::timeout, [&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); box && deleting.isEmpty()) {
                deleting = box->text();
                box->button(QMessageBox::No)->click();
            }
        });
        watch.start();
        table->setCurrentIndex(model->index(model->findTransaction(2), RegisterModel::Payee));
        QAction* remove = nullptr; // Triggered directly: no need for the window to be active again.
        for (auto* action : window.findChildren<QAction*>())
            if (action->text() == QStringLiteral("&Delete Transaction"))
                remove = action;
        QVERIFY(remove);
        remove->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!deleting.isEmpty(), 3000);
        QVERIFY2(deleting.contains(QStringLiteral("has been reconciled")), qPrintable(deleting));
        QCOMPARE(count("id = 2"), 1);
    }

    // The step 6 re-review: Redo with a field refused, then corrected without
    // leaving it, asks about the corrected value; one still not valid asks to
    // correct or discard it. Also typed with no pause at all.
    void redoKeepsCorrection()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Correct.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank');"
                          "INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense');");
            }, core::Ledger::Mode::Bulk);
        }
        const auto count = [&](const char* payee) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            auto query = db.prepare(std::string("SELECT count(*) FROM txn WHERE payee = '") + payee + "'");
            return query.step() ? query.integer(0) : -1;
        };
        for (const bool windowsKeys : {false, true}) {
            QSettings().setValue(QStringLiteral("windowsKeys"), windowsKeys);
            {
                core::Database db(path.toStdString());
                core::Ledger ledger(db);
                core::saveEntry(ledger, core::Entry{0, 1, "2025-02-01", "", "One", "", core::EntryLine{1, std::nullopt, "", -100}});
                core::undo(ledger);
            }
            MainWindow window;
            window.show();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QVERIFY(window.openLedger(path));
            auto* table = window.findChild<RegisterView*>();
            auto* model = static_cast<RegisterModel*>(table->model());
            auto* redo = window.findChild<QAction*>(QStringLiteral("redo"));
            const auto field = [] { return qobject_cast<QLineEdit*>(QApplication::focusWidget()); };
            const auto activate = [&] {
                if (!QApplication::activeWindow()) {
                    window.activateWindow();
                    QVERIFY(QTest::qWaitForWindowActive(&window));
                }
            };
            const auto toPayment = [&] {
                activate();
                table->setCurrentIndex(model->index(model->transactions(), RegisterModel::Payment));
                if (!field())
                    QTest::keyClick(table, Qt::Key_F2);
                QVERIFY(field());
            };
            // Types text that isn't an amount and presses Enter: refused.
            const auto refuse = [&](const QString& text, bool pause) {
                toPayment();
                field()->selectAll();
                QTest::keyClicks(field(), text);
                QTest::keyClick(field(), Qt::Key_Return);
                if (pause)
                    QTRY_VERIFY(field() && field()->property("rejected").toBool());
            };
            const auto redoAnswering = [&](QKeyCombination chord, QMessageBox::StandardButton answer) {
                QString asked;
                QTimer poll;
                poll.setInterval(10);
                QObject::connect(&poll, &QTimer::timeout, [&] {
                    if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); box && asked.isEmpty()) {
                        asked = box->text();
                        box->button(answer)->click();
                    }
                });
                poll.start();
                if (!QApplication::activeWindow()) {
                    window.activateWindow();
                    if (!QTest::qWaitForWindowActive(&window))
                        return QStringLiteral("(window not active)");
                }
                QTest::keyClick(field() ? static_cast<QWidget*>(field()) : table, chord.key(), chord.keyboardModifiers());
                (void)QTest::qWaitFor([&] { return !asked.isEmpty(); }, 3000); // Said below if not.
                return asked.isEmpty() ? QStringLiteral("(no box appeared)") : asked;
            };
            const auto ctrlY = QKeyCombination(Qt::ControlModifier, Qt::Key_Y);
            const auto ctrlShiftZ = QKeyCombination(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_Z);
            const auto undoKey = [&] {
                activate();
                QTest::keyClick(field() ? static_cast<QWidget*>(field()) : table, Qt::Key_Z, Qt::ControlModifier);
            };

            // 1. Refused, then corrected in the field: Redo asks about 12.50.
            //    Cancel keeps it and the redo; Discard goes on to redo.
            refuse(QStringLiteral("12..50"), true);
            QCOMPARE(model->draftRow(), -1);
            field()->selectAll();
            QTest::keyClicks(field(), QStringLiteral("12.50"));
            QString asked = redoAnswering(windowsKeys ? ctrlShiftZ : ctrlY, QMessageBox::Cancel);
            QVERIFY2(asked.contains(QStringLiteral("haven't been recorded")), qPrintable(asked));
            QCOMPARE(model->index(model->draftRow(), RegisterModel::Payment).data().toString(), QStringLiteral("12.50"));
            QVERIFY(redo->isEnabled());
            QCOMPARE(count("One"), 0);
            asked = redoAnswering(windowsKeys ? ctrlY : ctrlShiftZ, QMessageBox::Discard);
            QVERIFY2(asked.contains(QStringLiteral("haven't been recorded")), qPrintable(asked));
            QTRY_COMPARE(count("One"), 1);
            undoKey();
            QTRY_COMPARE(count("One"), 0);

            // 2. Still not valid: Redo asks to correct or discard it. Cancel
            //    keeps the text to correct; Discard goes on to redo.
            refuse(QStringLiteral("abc"), true);
            asked = redoAnswering(ctrlY, QMessageBox::Cancel);
            QVERIFY2(asked.contains(QStringLiteral("isn't valid")), qPrintable(asked));
            activate(); // The offscreen platform drops the window's activation after a box.
            auto* kept = qobject_cast<QLineEdit*>(table->indexWidget(table->currentIndex()));
            QVERIFY(kept); // Still open, to correct.
            QCOMPARE(kept->text(), QStringLiteral("abc"));
            QVERIFY(kept->property("rejected").toBool());
            QVERIFY(redo->isEnabled());
            QCOMPARE(count("One"), 0);
            asked = redoAnswering(ctrlShiftZ, QMessageBox::Discard);
            QVERIFY2(asked.contains(QStringLiteral("isn't valid")), qPrintable(asked));
            QTRY_COMPARE(count("One"), 1);
            undoKey();
            QTRY_COMPARE(count("One"), 0);

            // 3. The same with no pause between the refusal and the correction
            //    (the review saw a crash this way). The Enter's queued handling
            //    then takes the corrected 12.50 and records it, as a new change
            //    after which nothing can be redone; or it's left as a change to
            //    ask about. Either way it isn't lost, and nothing crashes.
            refuse(QStringLiteral("12..50"), false);
            if (field()) {
                field()->selectAll();
                QTest::keyClicks(field(), QStringLiteral("12.50"));
            }
            {
                QTimer poll;
                poll.setInterval(5);
                QObject::connect(&poll, &QTimer::timeout, [] {
                    if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                        box->button(QMessageBox::Cancel) ? box->button(QMessageBox::Cancel)->click() : box->reject();
                });
                poll.start();
                QTest::keyClick(field() ? static_cast<QWidget*>(field()) : table, Qt::Key_Y, Qt::ControlModifier);
                QTest::qWait(100);
            }
            const auto recorded = [&] {
                core::Database db(path.toStdString(), core::Database::Mode::Inspect);
                return db.queryInt("SELECT count(*) FROM split WHERE amount = -1250");
            };
            QVERIFY(recorded() == 1
                    || (model->draftRow() >= 0
                        && model->index(model->draftRow(), RegisterModel::Payment).data().toString() == QStringLiteral("12.50")));
            if (model->draftRow() >= 0) {
                activate();
                QTest::keyClick(field() ? static_cast<QWidget*>(field()) : table, Qt::Key_Escape);
            }
            QVERIFY(window.openLedger({}));
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("DELETE FROM txn WHERE payee = 'One' OR id IN (SELECT txn_id FROM split WHERE amount = -1250)");
            });
        }
    }

    // Payee autofill: the payee field completes from payees used in the last
    // 12 months; leaving it in a new transaction fills the category and memo,
    // or a split's lines, from the payee's most recent transaction or its
    // memorized payee. Never the amount. New payees are memorized.
    void payeeAutofill()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Autofill.hasten"));
        const auto ago = [](int days) { return QDate::currentDate().addDays(-days).toString(Qt::ISODate); };
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            const std::string sql = QStringLiteral(R"(
                INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Card','credit_card');
                INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense'),(2,'Salary','income'),
                  (3,'Taxes','expense'),(4,'Health','expense');
                INSERT INTO txn(id,account_id,date,payee,memo) VALUES (1,1,'%1','Grocery Mart',''),(2,1,'%2','Grocery Mart',''),
                  (3,1,'%3','Employer','june'),(4,2,'%3','Employer',''),(5,1,'%4','Old Diner','');
                INSERT INTO split(id,txn_id,seq,category_id,transfer_account_id,partner_id,amount,memo) VALUES
                  (1,1,0,1,NULL,NULL,-4000,'weekly'),(2,2,0,1,NULL,NULL,-2500,'produce'),
                  (3,3,0,2,NULL,NULL,500000,'gross'),(4,3,1,3,NULL,NULL,-80000,'fed'),(5,3,2,NULL,2,6,-10000,'pay card'),
                  (6,4,0,NULL,1,5,10000,''),(7,5,0,1,NULL,NULL,-900,'');
                INSERT INTO memorized_payee(id,payee,memo) VALUES (1,'Dentist','checkup');
                INSERT INTO memorized_line(memorized_id,seq,category_id,memo) VALUES (1,0,4,'cleaning');
                -- A transfer to Savings; transfers to Vault, now closed, one in a split.
                INSERT INTO account(id,name,kind,closed) VALUES (3,'Savings','bank',0),(4,'Vault','bank',1);
                INSERT INTO txn(id,account_id,date,payee) VALUES (6,1,'%5','Save'),(7,3,'%5','Save'),
                  (8,1,'%6','Stash'),(9,4,'%6','Stash'),(10,1,'%7','Mixed'),(11,4,'%7','Mixed');
                INSERT INTO split(id,txn_id,seq,category_id,transfer_account_id,partner_id,amount,memo) VALUES
                  (8,6,0,NULL,3,9,-1000,'old memo'),(9,7,0,NULL,1,8,1000,''),(10,8,0,NULL,4,11,-500,''),
                  (11,9,0,NULL,1,10,500,''),(12,10,0,1,NULL,NULL,-300,'food'),(13,10,1,NULL,4,14,-200,'stash'),
                  (14,11,0,NULL,1,13,200,'');
                -- Dated later than today, and either side of a year ago.
                INSERT INTO txn(id,account_id,date,payee,memo) VALUES (12,1,'%8','Grocery Mart','future'),
                  (13,1,'%9','Tomorrow Inc',''),(14,1,'%10','Year Edge',''),(15,1,'%11','Too Old','');
                INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES (15,12,0,4,-1),(16,13,0,1,-1),
                  (17,14,0,1,-1),(18,15,0,1,-1);
            )").arg(ago(60), ago(30), ago(20), ago(500), ago(10), ago(15), ago(12), ago(-30), ago(-1))
                                        .arg(QDate::currentDate().addYears(-1).toString(Qt::ISODate),
                                             QDate::currentDate().addYears(-1).addDays(-1).toString(Qt::ISODate))
                                        .toStdString();
            ledger.write([&sql](core::Database& file) { file.exec(sql); });
        }
        const auto value = [&path](const std::string& sql) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            auto query = db.prepare(sql);
            return query.step() ? QString::fromStdString(query.text(0)) : QString{};
        };
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        auto* table = window.findChild<RegisterView*>();
        auto* model = static_cast<RegisterModel*>(table->model());
        const auto field = [] { return qobject_cast<QLineEdit*>(QApplication::focusWidget()); };
        const auto keys = [&field]() -> QWidget* {
            if (auto* popup = QApplication::activePopupWidget())
                return popup;
            return field();
        };
        const auto activate = [&window] {
            if (!QApplication::activeWindow()) {
                window.activateWindow();
                QVERIFY(QTest::qWaitForWindowActive(&window));
            }
        };
        // Typed one key at a time, each where a keyboard would send it.
        const auto type = [&](const QString& text) {
            activate();
            QVERIFY(field());
            field()->selectAll();
            for (const QChar c : text)
                QTest::keyClick(keys(), c.toLatin1());
        };
        const auto tab = [&] { QTest::keyClick(keys(), Qt::Key_Tab); };
        const auto blank = [&](int column) { return model->index(model->transactions(), column).data().toString(); };
        const auto toColumn = [&](int column) {
            activate();
            table->setCurrentIndex(model->index(model->draftRow() >= 0 ? model->draftRow() : model->transactions(), column));
            if (!field())
                QTest::keyClick(table, Qt::Key_F2);
            QVERIFY(field());
        };
        const auto newTransaction = [&] {
            activate();
            QTest::keyClick(focused(table), Qt::Key_N, Qt::ControlModifier);
            toColumn(RegisterModel::Payee);
        };
        const auto lines = [&](const char* payee) {
            return value("SELECT t.memo || ': ' || group_concat(ifnull(c.name, ifnull('[' || a.name || ']', '-')) || ' ' "
                         "|| s.amount || ' ' || s.memo, ', ') FROM txn t JOIN (SELECT * FROM split ORDER BY seq) s "
                         "ON s.txn_id = t.id LEFT JOIN category c ON c.id = s.category_id LEFT JOIN account a ON "
                         "a.id = s.transfer_account_id WHERE t.account_id = 1 AND t.payee = '" + std::string(payee)
                         + "' GROUP BY t.id ORDER BY t.id DESC LIMIT 1");
        };

        // 1. Payees from the last 12 months through today are offered, in
        //    any account; older ones, ones only dated later, and memorized
        //    payees never used, aren't.
        QCOMPARE(model->payees().join(u','), QStringLiteral("Employer,Grocery Mart,Mixed,Save,Stash,Year Edge"));

        // 2. "groc" completes to Grocery Mart; leaving it fills the most
        //    recent transaction's category and memo, but no amount. One
        //    dated later than today doesn't count as the most recent.
        newTransaction();
        type(QStringLiteral("groc"));
        QCOMPARE(field()->text().toLower(), QStringLiteral("grocery mart")); // As typed, then spelled as listed.
        tab();
        QCOMPARE(blank(RegisterModel::Payee), QStringLiteral("Grocery Mart"));
        QCOMPARE(blank(RegisterModel::Category), QStringLiteral("Groceries"));
        QCOMPARE(blank(RegisterModel::Memo), QStringLiteral("produce"));
        QCOMPARE(blank(RegisterModel::Payment), QString());
        QCOMPARE(blank(RegisterModel::Deposit), QString());
        toColumn(RegisterModel::Payment);
        type(QStringLiteral("31"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(lines("Grocery Mart"), QStringLiteral("produce: Groceries -3100 "));

        // 3. A split payee fills its lines, without amounts. The amount is
        //    typed in the register; Enter opens the Split window to divide
        //    it, and Enter again records.
        newTransaction();
        type(QStringLiteral("Employer"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QStringLiteral("--Split--"));
        QCOMPARE(blank(RegisterModel::Memo), QStringLiteral("june"));
        // Tab, with the list of matches open, skips the category, which is
        // locked: its lines change in the Split window.
        QCOMPARE(table->currentIndex().column(), int(RegisterModel::Memo));
        QVERIFY(field());
        QCOMPARE(blank(RegisterModel::Deposit), QString());
        QVERIFY(!(model->flags(model->index(model->draftRow(), RegisterModel::Category)) & Qt::ItemIsEditable));
        toColumn(RegisterModel::Deposit);
        type(QStringLiteral("410"));
        bool divided = false;
        QTimer poll;
        poll.setInterval(10);
        QObject::connect(&poll, &QTimer::timeout, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            poll.stop();
            auto* split = dialog->findChild<QTableWidget*>();
            QCOMPARE(split->rowCount(), 4);
            QStringList shown;
            for (int row = 0; row < 3; ++row)
                shown << split->item(row, 0)->text() + u' ' + split->item(row, 1)->text() + u' ' + split->item(row, 2)->text();
            QCOMPARE(shown.join(u'|'), QStringLiteral("Salary gross 0.00|Taxes fed 0.00|[Card] pay card 0.00"));
            QCOMPARE(dialog->findChild<QLabel*>(QStringLiteral("remainder"))->text(), QStringLiteral("Remainder: 410.00"));
            for (const auto& [row, amount] : {std::pair{0, "500"}, std::pair{1, "-80"}, std::pair{2, "-10"}}) {
                split->setCurrentCell(row, 2);
                split->editItem(split->item(row, 2));
                auto* edit = qobject_cast<QLineEdit*>(split->indexWidget(split->model()->index(row, 2)));
                QVERIFY(edit);
                edit->selectAll();
                QTest::keyClicks(edit, QString::fromLatin1(amount));
                QTest::keyClick(edit, Qt::Key_Tab);
            }
            QCOMPARE(dialog->findChild<QLabel*>(QStringLiteral("remainder"))->text(), QStringLiteral("Remainder: 0.00"));
            QTest::keyClick(qobject_cast<QWidget*>(split->indexWidget(split->currentIndex())) ? split->indexWidget(split->currentIndex()) : split,
                            Qt::Key_Return);
            divided = dialog->result() == QDialog::Accepted;
        });
        poll.start();
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_VERIFY(divided); // The field's Enter is handled on the next turn of the event loop.
        QCOMPARE(value("SELECT count(*) FROM txn WHERE payee = 'Employer'"), QStringLiteral("2"));
        activate();
        QTest::keyClick(focused(table), Qt::Key_Return);
        QTRY_COMPARE(lines("Employer"), QStringLiteral("june: Salary 50000 gross, Taxes -8000 fed, [Card] -1000 pay card"));
        QCOMPARE(value("SELECT count(*) FROM txn WHERE payee = 'Employer' AND account_id = 2"), QStringLiteral("2"));

        // 4. A memorized payee never used, as imported from Quicken, fills
        //    from its memorized lines; one older than a year isn't offered
        //    but still fills when typed in full.
        newTransaction();
        type(QStringLiteral("Dentist"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QStringLiteral("Health"));
        QCOMPARE(blank(RegisterModel::Memo), QStringLiteral("cleaning"));
        QCOMPARE(blank(RegisterModel::Payment), QString());
        QTest::keyClick(keys(), Qt::Key_Escape);
        QCOMPARE(model->draftRow(), -1);
        newTransaction();
        type(QStringLiteral("Old"));
        QCOMPARE(field()->text(), QStringLiteral("Old"));
        type(QStringLiteral("Old Diner"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QStringLiteral("Groceries"));
        QTest::keyClick(keys(), Qt::Key_Escape);

        // 5. A new payee is memorized when recorded, then offered and filled.
        newTransaction();
        type(QStringLiteral("Bike Shop"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QString());
        type(QStringLiteral("health"));
        tab();
        type(QStringLiteral("tube"));
        toColumn(RegisterModel::Payment);
        type(QStringLiteral("12"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(value("SELECT p.memo || ' ' || c.name FROM memorized_payee p JOIN memorized_line l ON "
                           "l.memorized_id = p.id JOIN category c ON c.id = l.category_id WHERE p.payee = 'Bike Shop'"),
                     QStringLiteral("tube Health"));
        QVERIFY(model->payees().contains(QStringLiteral("Bike Shop")));
        newTransaction();
        type(QStringLiteral("bik"));
        QCOMPARE(field()->text().toLower(), QStringLiteral("bike shop"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QStringLiteral("Health"));
        QCOMPARE(blank(RegisterModel::Memo), QStringLiteral("tube"));
        QTest::keyClick(keys(), Qt::Key_Escape);

        // 7. A different payee replaces what the first one filled in, where
        //    it's untouched; what was typed, and the amount, stay. A payee
        //    with nothing to fill in, or none, leaves those fields empty, so
        //    no transfer is recorded that wasn't asked for.
        const auto inAccount = [&](int account) {
            return value("SELECT count(*) FROM txn WHERE account_id = " + std::to_string(account));
        };
        const QString savings = inAccount(3), vault = inAccount(4);
        newTransaction();
        type(QStringLiteral("Save"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QStringLiteral("[Savings]"));
        QCOMPARE(blank(RegisterModel::Memo), QStringLiteral("old memo"));
        toColumn(RegisterModel::Payee);
        type(QStringLiteral("New Vendor"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QString());
        QCOMPARE(blank(RegisterModel::Memo), QString());
        toColumn(RegisterModel::Payment);
        type(QStringLiteral("25"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(lines("New Vendor"), QStringLiteral(": - -2500 "));
        QCOMPARE(inAccount(3), savings);

        newTransaction();
        type(QStringLiteral("Grocery Mart"));
        tab();
        toColumn(RegisterModel::Memo);
        type(QStringLiteral("mine"));
        tab();
        toColumn(RegisterModel::Payment);
        type(QStringLiteral("7"));
        tab();
        const auto shows = [&] {
            return QStringList{blank(RegisterModel::Payee), blank(RegisterModel::Category), blank(RegisterModel::Memo),
                               blank(RegisterModel::Payment)}.join(u'|');
        };
        QCOMPARE(shows(), QStringLiteral("Grocery Mart|Groceries|mine|7.00"));
        toColumn(RegisterModel::Payee);
        type(QStringLiteral("Dentist"));
        tab();
        QCOMPARE(shows(), QStringLiteral("Dentist|Health|mine|7.00")); // Health replaces Groceries; "mine" stays.
        toColumn(RegisterModel::Payee);
        type(QStringLiteral("Employer"));
        tab();
        QCOMPARE(shows(), QStringLiteral("Employer|--Split--|mine|7.00"));
        toColumn(RegisterModel::Payee);
        type(QStringLiteral("Dentist"));
        tab();
        QCOMPARE(shows(), QStringLiteral("Dentist|Health|mine|7.00")); // The undivided split's lines are taken back.
        QVERIFY(model->flags(model->index(model->draftRow(), RegisterModel::Category)) & Qt::ItemIsEditable);
        toColumn(RegisterModel::Payee);
        field()->clear();
        tab();
        QCOMPARE(shows(), QStringLiteral("||mine|7.00"));
        QTest::keyClick(keys(), Qt::Key_Escape);

        // 8. A transfer to a closed account isn't filled in, alone or in a
        //    split, as it isn't offered in the category field.
        newTransaction();
        type(QStringLiteral("Stash"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QString());
        toColumn(RegisterModel::Payment);
        type(QStringLiteral("42"));
        QTest::keyClick(keys(), Qt::Key_Return);
        QTRY_COMPARE(lines("Stash"), QStringLiteral(": - -4200 "));
        newTransaction();
        type(QStringLiteral("Mixed"));
        tab();
        QStringList filled;
        for (const auto& line : model->splitLines(model->draftRow()))
            filled << line.category + u' ' + line.memo;
        QCOMPARE(filled.join(u'|'), QStringLiteral("Groceries food| stash"));
        QTest::keyClick(keys(), Qt::Key_Escape);
        QCOMPARE(inAccount(4), vault);

        // 9. A payee only dated later than today isn't offered, but typed in
        //    full it fills from that transaction.
        newTransaction();
        type(QStringLiteral("Tomorrow"));
        QCOMPARE(field()->text(), QStringLiteral("Tomorrow"));
        type(QStringLiteral("Tomorrow Inc"));
        tab();
        QCOMPARE(blank(RegisterModel::Category), QStringLiteral("Groceries"));
        QTest::keyClick(keys(), Qt::Key_Escape);

        // Nothing unwanted after reopening: no other side in Savings or Vault.
        QVERIFY(window.openLedger({}));
        QVERIFY(window.openLedger(path));
        QCOMPARE(inAccount(3), savings);
        QCOMPARE(inAccount(4), vault);
        table = window.findChild<RegisterView*>();
        model = static_cast<RegisterModel*>(table->model());

        // 6. Only a new transaction is filled: changing an existing one's
        //    payee leaves its category and memo alone.
        activate();
        table->setCurrentIndex(model->index(model->findTransaction(1), RegisterModel::Payee));
        if (!field())
            QTest::keyClick(table, Qt::Key_F2);
        type(QStringLiteral("Dentist"));
        tab();
        QCOMPARE(model->index(model->draftRow(), RegisterModel::Category).data().toString(), QStringLiteral("Groceries"));
        QCOMPARE(model->index(model->draftRow(), RegisterModel::Memo).data().toString(), QStringLiteral("weekly"));
        QTest::keyClick(keys(), Qt::Key_Escape);
        QVERIFY(window.openLedger({}));
    }

    // The step 4 review: Go to Transfer after deleting a line, a new
    // category's type in a mixed split, and a remainder too large to keep.
    void splitReviewFindings()
    {
        QTemporaryDir settings, dir;
        QVERIFY(settings.isValid() && dir.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        const auto path = dir.filePath(QStringLiteral("Review.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec(R"(
                    INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Card','credit_card');
                    INSERT INTO category(id,name,kind) VALUES (1,'Groceries','expense'),(2,'Salary','income'),(3,'Household','expense');
                    INSERT INTO txn(id,account_id,date,payee) VALUES (1,1,'2025-01-02','Opening'),(2,1,'2025-02-01','Shop'),
                      (3,2,'2025-02-01','Shop'),(4,1,'2025-02-02','Tiny'),(5,1,'2025-02-03','Paycheck'),(6,1,'2025-02-04','Store');
                    INSERT INTO split(id,txn_id,seq,category_id,transfer_account_id,partner_id,amount) VALUES
                      (1,1,0,NULL,NULL,NULL,100000),(2,2,0,1,NULL,NULL,-1000),(3,2,1,NULL,2,4,-2000),(4,3,0,NULL,1,3,2000),
                      (5,2,2,3,NULL,NULL,-500),(6,4,0,1,NULL,NULL,-1),(7,5,0,2,NULL,NULL,400000),(8,6,0,1,NULL,NULL,-3000);
                )");
            });
        }
        const auto value = [&path](const std::string& sql) {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            auto query = db.prepare(sql);
            return query.step() ? QString::fromStdString(query.text(0)) : QString{};
        };
        const auto lines = [&](const char* payee) {
            return value("SELECT group_concat(ifnull(c.name, ifnull('[' || a.name || ']', '-')) || ' ' || s.amount, ', ') FROM "
                         "(SELECT * FROM split WHERE txn_id = (SELECT id FROM txn WHERE account_id = 1 AND payee = '"
                         + std::string(payee) + "') ORDER BY seq) s LEFT JOIN category c ON c.id = s.category_id "
                         "LEFT JOIN account a ON a.id = s.transfer_account_id");
        };
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        auto* table = window.findChild<RegisterView*>();
        auto* model = table->model();
        auto* title = window.findChild<QLabel*>(QStringLiteral("registerTitle"));
        const auto rowOf = [&model](const QString& payee) {
            for (int row = 0; row < model->rowCount(); ++row)
                if (model->index(row, RegisterModel::Payee).data().toString() == payee)
                    return row;
            return -1;
        };
        const auto inSplit = [&](const std::function<void(QDialog*, QTableWidget*)>& act) {
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            bool ran = false;
            QTimer::singleShot(0, [&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                act(dialog, dialog->findChild<QTableWidget*>());
                ran = true;
            });
            QTest::keyClick(focused(table), Qt::Key_S, Qt::ControlModifier);
            QVERIFY(ran);
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
        };
        const auto fieldAt = [](QTableWidget* split, int row, int column) {
            split->setCurrentCell(row, column);
            const QModelIndex index = split->model()->index(row, column);
            if (!split->indexWidget(index))
                split->editItem(split->item(row, column));
            return qobject_cast<QLineEdit*>(split->indexWidget(index));
        };
        const auto typeAt = [&](QTableWidget* split, int row, int column, const QString& text) {
            auto* field = fieldAt(split, row, column);
            QVERIFY(field);
            // Set, not typed: on a Windows desktop in use, the window may not
            // get the foreground, and the list of matches a key opens then
            // takes the focus and closes the field. Typing is tested elsewhere.
            field->setText(text);
            QTest::keyClick(field, Qt::Key_Tab);
        };
        // Records with Enter in the register, answering each box that
        // appears with its first button (Create); returns their text.
        const auto record = [&] {
            // Each box counted once: on a desktop a box answered can stay
            // the active window for a moment after.
            QStringList texts;
            QList<QPointer<QMessageBox>> answered;
            QTimer poll;
            poll.setInterval(10);
            QObject::connect(&poll, &QTimer::timeout, [&] {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                // Warnings before recording are answered Record by the test case.
                if (box && !answered.contains(box) && box->objectName() != QStringLiteral("recordWarning")) {
                    answered << box;
                    texts << box->text();
                    (box->button(QMessageBox::Yes) ? box->button(QMessageBox::Yes) : box->buttons().front())->click();
                }
            });
            poll.start();
            QTest::keyClick(focused(table), Qt::Key_Return);
            QTest::qWait(50);
            window.activateWindow();
            if (!QTest::qWaitForWindowActive(&window))
                texts << QStringLiteral("(window not active)");
            return texts;
        };

        // 2. Deleting a line before a transfer leaves Go to Transfer off,
        //    by button or key, while the deletion is pending; the draft keeps
        //    it. Recorded, the transfer goes to its own other side.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Shop")), RegisterModel::Payee));
        inSplit([&](QDialog* dialog, QTableWidget* split) {
            auto* go = dialog->findChild<QPushButton*>();
            for (auto* button : dialog->findChildren<QPushButton*>())
                if (button->text().contains(QStringLiteral("Transfer")))
                    go = button;
            QTest::keyClick(fieldAt(split, 0, 1), Qt::Key_D, Qt::ControlModifier);
            QCOMPARE(split->item(0, 0)->text(), QStringLiteral("[Card]"));
            fieldAt(split, 0, 1);
            QVERIFY(!go->isEnabled());
            go->click();
            QTest::keyClick(fieldAt(split, 0, 1), Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
            QVERIFY(dialog->isVisible());
            dialog->findChild<QPushButton*>(QStringLiteral("adjust"))->click();
            QTest::keyClick(fieldAt(split, 0, 1), Qt::Key_Return);
            QCOMPARE(dialog->result(), int(QDialog::Accepted));
        });
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(model->index(rowOf(QStringLiteral("Shop")), RegisterModel::Payment).data().toString(), QStringLiteral("25.00"));
        QVERIFY(record().isEmpty());
        QTRY_COMPARE(lines("Shop"), QStringLiteral("[Card] -2000, Household -500"));
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Shop")), RegisterModel::Payee));
        inSplit([&](QDialog*, QTableWidget* split) {
            QTest::keyClick(fieldAt(split, 0, 1), Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
        });
        QCOMPARE(title->text(), QStringLiteral("Card"));
        QCOMPARE(model->index(table->currentIndex().row(), RegisterModel::Payee).data().toString(), QStringLiteral("Shop"));
        QTest::keyClick(focused(table), Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(title->text(), QStringLiteral("Checking"));

        // 3. A new category takes its own line's direction: withholding in a
        //    paycheck is an expense, a refund in a purchase is income.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Paycheck")), RegisterModel::Payee));
        inSplit([&](QDialog*, QTableWidget* split) {
            typeAt(split, 0, 2, QStringLiteral("5000"));
            typeAt(split, 1, 0, QStringLiteral("Withholding"));
            typeAt(split, 1, 2, QStringLiteral("-800"));
            typeAt(split, 2, 0, QStringLiteral("Health"));
            typeAt(split, 2, 2, QStringLiteral("-200"));
            QTest::keyClick(fieldAt(split, 2, 1), Qt::Key_Return);
        });
        auto asked = record();
        QVERIFY2(asked.size() == 2, qPrintable(asked.join(u'|')));
        QVERIFY2(asked.value(0).contains(QStringLiteral("expense")) && asked.value(1).contains(QStringLiteral("expense")),
                 qPrintable(asked.join(u'|')));
        QTRY_COMPARE(value("SELECT group_concat(kind) FROM (SELECT kind FROM category WHERE name IN ('Withholding', 'Health'))"),
                     QStringLiteral("expense,expense"));
        QTRY_COMPARE(lines("Paycheck"), QStringLiteral("Salary 500000, Withholding -80000, Health -20000"));
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Store")), RegisterModel::Payee));
        inSplit([&](QDialog* dialog, QTableWidget* split) {
            typeAt(split, 0, 2, QStringLiteral("35"));
            typeAt(split, 1, 0, QStringLiteral("Returns"));
            typeAt(split, 1, 2, QStringLiteral("-5"));
            dialog->findChild<QPushButton*>(QStringLiteral("adjust"))->click();
            QTest::keyClick(fieldAt(split, 1, 1), Qt::Key_Return);
        });
        asked = record();
        QVERIFY2(asked.size() == 1 && asked.value(0).contains(QStringLiteral("income")), qPrintable(asked.join(u'|')));
        QCOMPARE(value("SELECT kind FROM category WHERE name = 'Returns'"), QStringLiteral("income"));
        QTRY_COMPARE(lines("Store"), QStringLiteral("Groceries -3500, Returns 500"));

        // 5. Following a transfer with a field still being typed in is
        //    refused, keeping the text and the window: the memo, category
        //    and amount, by Ctrl+Shift+X and by Quicken's Ctrl+X.
        struct Typed {
            int column;
            QString text;
            bool quickenKeys;
        };
        for (const Typed& typed : {Typed{1, QStringLiteral("statement"), false}, Typed{0, QStringLiteral("Household"), true},
                                   Typed{2, QStringLiteral("19"), false}, Typed{1, QStringLiteral("statement"), true}}) {
            QSettings().setValue(QStringLiteral("windowsKeys"), !typed.quickenKeys);
            table->setCurrentIndex(model->index(rowOf(QStringLiteral("Shop")), RegisterModel::Payee));
            inSplit([&](QDialog* dialog, QTableWidget* split) {
                auto* field = fieldAt(split, 0, typed.column);
                QVERIFY(field);
                field->selectAll();
                QTest::keyClicks(field, typed.text);
                const auto modifiers = typed.quickenKeys ? Qt::KeyboardModifiers(Qt::ControlModifier)
                                                         : Qt::KeyboardModifiers(Qt::ControlModifier | Qt::ShiftModifier);
                QTest::keyClick(field, Qt::Key_X, modifiers);
                QVERIFY2(dialog->isVisible(), qPrintable(typed.text));
                QCOMPARE(field->text(), typed.text);
                QVERIFY(dialog->findChild<QLabel*>(QStringLiteral("problem"))->text().contains(QStringLiteral("OK or Cancel")));
                QTest::keyClick(field, Qt::Key_Escape);
            });
            QCOMPARE(title->text(), QStringLiteral("Checking"));
            QCOMPARE(static_cast<RegisterModel*>(model)->draftRow(), -1);
        }
        QSettings().setValue(QStringLiteral("windowsKeys"), true);
        QCOMPARE(lines("Shop"), QStringLiteral("[Card] -2000, Household -500"));

        // 6. A new subcategory typed with spaces, "Home: Repairs", is offered
        //    once and created as Home:Repairs, an expense in a purchase that
        //    also holds a refund; the line keeps it after reopening.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Store")), RegisterModel::Payee));
        inSplit([&](QDialog* dialog, QTableWidget* split) {
            // Set as a paste would: typing ":" completes, which drops the space.
            auto* field = fieldAt(split, 2, 0);
            QVERIFY(field);
            field->setText(QStringLiteral("Home: Repairs"));
            QTest::keyClick(field, Qt::Key_Tab);
            typeAt(split, 2, 2, QStringLiteral("10"));
            dialog->findChild<QPushButton*>(QStringLiteral("adjust"))->click();
            QTest::keyClick(fieldAt(split, 2, 1), Qt::Key_Return);
        });
        asked = record();
        QVERIFY2(asked.size() == 1 && asked.value(0).contains(QStringLiteral("Home:Repairs"))
                     && asked.value(0).contains(QStringLiteral("expense")),
                 qPrintable(asked.join(u'|')));
        QCOMPARE(value("SELECT p.name || ':' || c.name || ' ' || c.kind FROM category c JOIN category p ON p.id = c.parent_id "
                       "WHERE c.name = 'Repairs'"),
                 QStringLiteral("Home:Repairs expense"));
        QTRY_COMPARE(lines("Store"), QStringLiteral("Groceries -3500, Returns 500, Repairs -1000"));
        QVERIFY(window.openLedger({}));
        QVERIFY(window.openLedger(path));
        table = window.findChild<RegisterView*>();
        model = table->model();
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Store")), RegisterModel::Payee));
        inSplit([&](QDialog*, QTableWidget* split) {
            QCOMPARE(split->item(2, 0)->text(), QStringLiteral("Home:Repairs"));
            QTest::keyClick(fieldAt(split, 0, 1), Qt::Key_Escape);
        });

        // 4. A remainder of the smallest amount there is has no opposite, so
        //    it can't be kept as a line: OK is refused with the reason, the
        //    window stays open, and nothing changes.
        table->setCurrentIndex(model->index(rowOf(QStringLiteral("Tiny")), RegisterModel::Payee));
        inSplit([&](QDialog* dialog, QTableWidget* split) {
            typeAt(split, 0, 2, QStringLiteral("-92233720368547758.07"));
            QTest::keyClick(fieldAt(split, 0, 1), Qt::Key_Return);
            QVERIFY(dialog->isVisible());
            QVERIFY(dialog->findChild<QLabel*>(QStringLiteral("problem"))->text().contains(QStringLiteral("remainder")));
            QTest::keyClick(fieldAt(split, 0, 1), Qt::Key_Escape);
        });
        QCOMPARE(static_cast<RegisterModel*>(model)->draftRow(), -1);
        QCOMPARE(lines("Tiny"), QStringLiteral("Groceries -1"));
        QVERIFY(window.openLedger({}));
    }

    // Steps 1-3 re-review: a transaction already in a ledger can total the
    // smallest amount there is, from two lines that each fit. Its payment
    // shows, with no overflow (which the sanitizers would catch).
    void registerTotalLimits()
    {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        ledger.write([](core::Database& file) {
            file.exec(R"(
                INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank');
                INSERT INTO category(id,name,kind) VALUES (1,'Big','expense');
                INSERT INTO txn(id,account_id,date,payee) VALUES (1,1,'2025-01-02','Huge');
                INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES
                  (1,1,0,1,-4611686018427387904),(2,1,1,1,-4611686018427387904);
            )");
        });
        RegisterModel model(nullptr);
        model.load(ledger, 1);
        QCOMPARE(model.index(0, RegisterModel::Payment).data().toString(), QStringLiteral("92,233,720,368,547,758.08"));
        QCOMPARE(model.index(0, RegisterModel::Deposit).data().toString(), QString{});
        QCOMPARE(model.index(0, RegisterModel::Amount).data().toString(), QStringLiteral("-92,233,720,368,547,758.08"));
    }

    void importFromMenu()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto source = dir.filePath(QStringLiteral("Résumé.qif"));
        const auto destination = dir.filePath(QStringLiteral("Résumé.hasten"));
        const auto csv = dir.filePath(QStringLiteral("balances.csv"));
        const auto portfolio = dir.filePath(QStringLiteral("portfolio.txt"));
        const auto put = [](const QString& name, const QByteArray& bytes) {
            QFile file(name);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        QVERIFY(put(source, "!Account\nNWallet\nTBank\n^\n!Type:Bank\nD1/2'24\nT12.34\nPRefund\nL[Missing]\n^\n"
                            "!Account\nNBroker\nTInvst\n^\n!Type:Invst\nD1/2'24\nNCash\nT5.00\n^\n"));
        QVERIFY(put(csv, "Account Balances - As of 1/3/2024,,\n,Wallet,12.34\n,Broker,5.00\n"));
        QVERIFY(put(portfolio, "Portfolio Value - As of 1/3/2024\n\tBroker\n\t-Cash-\t\t\t\t\t\t\t5.00\n"));
        MainWindow window;
        window.show();
        auto* action = window.findChild<QAction*>(QStringLiteral("newLedger"));
        QVERIFY(action);
        action->trigger();
        QPointer<NewLedgerDialog> dialog = window.findChild<NewLedgerDialog*>();
        QVERIFY(dialog && dialog->isModal());
        dialog->findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
        place(*dialog, destination);
        dialog->findChild<QLineEdit*>(QStringLiteral("balanceReport"))->setText(csv);
        dialog->findChild<QLineEdit*>(QStringLiteral("portfolioReport"))->setText(portfolio);
        auto* save = dialog->findChild<QPushButton*>(QStringLiteral("saveImport"));
        auto* run = dialog->findChild<QPushButton*>(QStringLiteral("runImport"));
        auto* status = dialog->findChild<QLabel*>(QStringLiteral("importStatus"));
        auto* details = dialog->findChild<QPlainTextEdit*>();
        run->click();
        QTRY_VERIFY(save->isVisible() || run->isVisible() || details->isVisible());
        QVERIFY2(save->isVisible(), qPrintable(status->text() + details->toPlainText()));
        const auto results = details->toPlainText();
        QCOMPARE(results.count(QStringLiteral("Passed —")), 5);
        QVERIFY(results.contains(QStringLiteral("unknown_account")));
        QVERIFY(results.contains(QStringLiteral("Missing")));
        QVERIFY(!QFile::exists(destination));
        QVERIFY2(!window.windowTitle().contains(QStringLiteral("Résumé")), "the ledger opened before saving");
        save->click();
        QTRY_VERIFY(dialog.isNull());
        QVERIFY(window.windowTitle().contains(QStringLiteral("Résumé.hasten")));
        auto* table = window.findChild<RegisterView*>();
        QCOMPARE(table->model()->rowCount(), 2); // And the blank row.
        QCOMPARE(table->model()->index(0, 8).data().toString(), QStringLiteral("12.34"));
        // The ledger reopens on the account last viewed in it.
        auto* tree = window.findChild<QTreeWidget*>();
        const auto broker = tree->findItems(QStringLiteral("Broker"), Qt::MatchExactly | Qt::MatchRecursive);
        QCOMPARE(broker.size(), 1);
        emit tree->itemClicked(broker.first(), 0);
        auto* title = window.findChild<QLabel*>(QStringLiteral("registerTitle"));
        QCOMPARE(title->text(), QStringLiteral("Broker"));
        {
            QVERIFY(window.openLedger({})); // Let it go, as quitting would.
            MainWindow next;
            next.openLast();
            QCOMPARE(next.findChild<QLabel*>(QStringLiteral("registerTitle"))->text(), QStringLiteral("Broker"));
        }
        core::Database db(destination.toStdString(), core::Database::Mode::Inspect);
        QCOMPARE(db.queryInt("SELECT count(*) FROM review WHERE kind='unknown_account'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM txn"), 2);
    }

    void importSafeguards()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto source = dir.filePath(QStringLiteral("test.qif"));
        const auto destination = dir.filePath(QStringLiteral("test.hasten"));
        QFile input(source);
        QVERIFY(input.open(QIODevice::WriteOnly));
        input.write("!Account\nNWallet\nTBank\n^\n!Type:Bank\nD1/2'24\nT12.34\nPRefund\n^\n");
        input.close();
        MainWindow window;
        const auto initial = window.windowTitle();
        {
            NewLedgerDialog dialog(&window);
            dialog.show();
            auto* run = dialog.findChild<QPushButton*>(QStringLiteral("runImport"));
            auto* save = dialog.findChild<QPushButton*>(QStringLiteral("saveImport"));
            auto* status = dialog.findChild<QLabel*>(QStringLiteral("importStatus"));
            auto* report = dialog.findChild<QLineEdit*>(QStringLiteral("balanceReport"));
            dialog.findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
            place(dialog, destination);
            QFile csv(dir.filePath(QStringLiteral("report.csv")));
            QVERIFY(csv.open(QIODevice::WriteOnly));
            csv.write("Account Balances - As of 1/3/2024,,\n,Wallet,\n");
            csv.close();
            report->setText(csv.fileName());
            run->click();
            QTRY_VERIFY(run->isVisible());
            QVERIFY(status->text().contains(QStringLiteral("unreadable amount")));
            QVERIFY(!QFile::exists(destination));
            QVERIFY(csv.open(QIODevice::WriteOnly));
            csv.write("Account Balances - As of 1/3/2024,,\n,Wallet,12.35\n");
            csv.close();
            run->click();
            QTRY_VERIFY(save->isVisible());
            QVERIFY(save->text().contains(QStringLiteral("despite differences")));
            const auto results = dialog.findChild<QPlainTextEdit*>()->toPlainText();
            QVERIFY(results.contains(QStringLiteral("Failed —")));
            QVERIFY(results.contains(QStringLiteral("12.35")));
            QVERIFY(results.contains(QStringLiteral("no report supplied")));
            // Another writer claims the requested filename during review.
            QFile winner(destination);
            QVERIFY(winner.open(QIODevice::WriteOnly));
            winner.write("existing data");
            winner.close();
            save->click();
            QVERIFY(dialog.isVisible());
            QVERIFY(winner.open(QIODevice::ReadOnly));
            QCOMPARE(winner.readAll(), QByteArray("existing data"));
            winner.close();
            dialog.reject();
            QVERIFY(winner.remove());
        }
        {
            NewLedgerDialog dialog(&window);
            dialog.show();
            dialog.findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
            place(dialog, destination);
            dialog.findChild<QPushButton*>(QStringLiteral("runImport"))->click();
            dialog.reject();
            QTRY_VERIFY(!dialog.isVisible());
        }
        {
            // A file already at the destination is refused before anything is built.
            QFile existing(destination);
            QVERIFY(existing.open(QIODevice::WriteOnly));
            existing.write("mine");
            existing.close();
            NewLedgerDialog dialog(&window);
            dialog.show();
            auto* run = dialog.findChild<QPushButton*>(QStringLiteral("runImport"));
            auto* status = dialog.findChild<QLabel*>(QStringLiteral("importStatus"));
            dialog.findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
            place(dialog, destination);
            run->click();
            QTRY_VERIFY(run->isVisible());
            QVERIFY2(status->text().contains(QStringLiteral("already exists")), qPrintable(status->text()));
            QVERIFY(existing.open(QIODevice::ReadOnly));
            QCOMPARE(existing.readAll(), QByteArray("mine"));
            existing.close();
            QVERIFY(existing.remove());

            // An export with no accounts or transactions says so and saves nothing.
            const auto empty = dir.filePath(QStringLiteral("empty.qif"));
            QFile blank(empty);
            QVERIFY(blank.open(QIODevice::WriteOnly));
            blank.write("!Type:Cat\nNGroceries\nE\n^\n");
            blank.close();
            dialog.findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(empty);
            run->click();
            QTRY_VERIFY(run->isVisible());
            QVERIFY2(status->text().contains(QStringLiteral("no accounts or transactions")), qPrintable(status->text()));
            QVERIFY(!QFile::exists(destination));

            // Back from the results returns to the files, and importing again works.
            dialog.findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
            auto* save = dialog.findChild<QPushButton*>(QStringLiteral("saveImport"));
            run->click();
            QTRY_VERIFY(save->isVisible());
            QVERIFY(dialog.findChild<QPlainTextEdit*>()->toPlainText().contains(QStringLiteral("Account balances not compared")));
            dialog.findChild<QPushButton*>(QStringLiteral("backImport"))->click();
            QVERIFY(run->isVisible() && !save->isVisible());
            run->click();
            QTRY_VERIFY(save->isVisible());
            dialog.reject();
        }
        QVERIFY(!QFile::exists(destination));
        QCOMPARE(window.windowTitle(), initial);
        QVERIFY(QDir(dir.path()).entryList({QStringLiteral(".hasten-*")}, QDir::Dirs | QDir::Hidden).isEmpty());
    }

    void transfersAndDocking()
    {
        // Fresh settings: the import tests above saved a window layout.
        QTemporaryDir settings;
        QVERIFY(settings.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto* dock = window.findChild<QDockWidget*>();
        auto* accounts = window.findChild<QTreeWidget*>();
        auto* table = window.findChild<RegisterView*>();
        QVERIFY(dock && accounts && table);
        QCOMPARE(window.dockWidgetArea(dock), Qt::LeftDockWidgetArea);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Checking"));
        // One row per transaction; the two-line allocation is one "--Split--" row.
        QCOMPARE(table->model()->rowCount(), 7); // And the blank row.
        QCOMPARE(table->model()->index(4, 3).data().toString(), QStringLiteral("--Split--"));
        QCOMPARE(table->model()->index(4, 8).data().toString(), QStringLiteral("-400.00"));
        // Windows Standard keys by default: Ctrl+X is left for cutting, and
        // Ctrl+Shift+X follows a transfer.
        const auto profile = [&window](const QString& name) {
            for (auto* action : window.findChildren<QAction*>())
                if (action->text() == name)
                    return action;
            return static_cast<QAction*>(nullptr);
        };
        QVERIFY(profile(QStringLiteral("Windows Standard"))->isChecked());
        {
            auto* title = window.findChild<QLabel*>(QStringLiteral("registerTitle"));
            table->setCurrentIndex(table->model()->index(5, 0));
            QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier);
            QCOMPARE(title->text(), QStringLiteral("Checking"));
            // Ctrl+X cut the date's text: following the transfer asks about
            // the empty field first. Cancel stays, with the field to correct.
            QString asked;
            const auto answer = [&](QMessageBox::StandardButton button) {
                QTimer::singleShot(0, [&asked, button] {
                    if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                        asked = box->text();
                        box->button(button)->click();
                    }
                });
            };
            answer(QMessageBox::Cancel);
            QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
            QVERIFY2(asked.contains(QStringLiteral("can't be left empty")), qPrintable(asked));
            QCOMPARE(title->text(), QStringLiteral("Checking"));
            QVERIFY(qobject_cast<QLineEdit*>(table->indexWidget(table->currentIndex())));
            window.activateWindow(); // The offscreen platform doesn't reactivate a window when a dialog closes.
            QVERIFY(QTest::qWaitForWindowActive(&window));
            asked.clear();
            answer(QMessageBox::Discard);
            QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
            QVERIFY2(asked.contains(QStringLiteral("can't be left empty")), qPrintable(asked));
            QCOMPARE(title->text(), QStringLiteral("Old savings (closed)"));
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QTest::keyClick(focused(table), Qt::Key_Left, Qt::AltModifier);
            QCOMPARE(title->text(), QStringLiteral("Checking"));
        }
        // Quicken Standard adds Ctrl+X, and the choice is kept.
        profile(QStringLiteral("Quicken Standard"))->trigger();
        QCOMPARE(QSettings().value(QStringLiteral("windowsKeys")).toBool(), false);
        // Grouped with totals; the closed account is hidden until asked for.
        const auto headings = [accounts] {
            QStringList names;
            for (int i = 0; i < accounts->topLevelItemCount(); ++i)
                names << accounts->topLevelItem(i)->text(0);
            return names;
        };
        QCOMPARE(headings(), (QStringList{"Banking", "Investing", "Retirement"}));
        QVERIFY(accounts->findItems(QStringLiteral("Old savings"), Qt::MatchRecursive).isEmpty());
        QAction* showClosed = nullptr;
        for (auto* action : window.findChildren<QAction*>())
            if (action->text() == QStringLiteral("Show &closed accounts"))
                showClosed = action;
        QVERIFY(showClosed);
        showClosed->setChecked(true);
        QCOMPARE(headings().last(), QStringLiteral("Closed accounts"));
        QCOMPARE(accounts->findItems(QStringLiteral("Old savings"), Qt::MatchRecursive).size(), 1);
        showClosed->setChecked(false);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Checking"));
        // A transfer to a closed account opens it, though the list doesn't show it.
        auto* title = window.findChild<QLabel*>(QStringLiteral("registerTitle"));
        table->setCurrentIndex(table->model()->index(5, 0));
        QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(title->text(), QStringLiteral("Old savings (closed)"));
        QCOMPARE(table->currentIndex().siblingAtColumn(3).data().toString(), QStringLiteral("[Checking]"));
        QVERIFY(accounts->selectedItems().isEmpty());
        QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(table->currentIndex().row(), 5);
        QTest::keyClick(focused(table), Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(title->text(), QStringLiteral("Old savings (closed)"));
        QTest::keyClick(focused(table), Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Checking"));

        // Find: as you type, then next and previous with wrapping; amounts ignore commas.
        auto* findText = window.findChild<QLineEdit*>(QStringLiteral("findText"));
        auto* findStatus = window.findChild<QLabel*>(QStringLiteral("findStatus"));
        QVERIFY(findText && findStatus);
        table->setCurrentIndex(table->model()->index(0, 0));
        QTest::keyClick(focused(table), Qt::Key_F, Qt::ControlModifier);
        QVERIFY(findText->isVisible() && findText->hasFocus());
        QTest::keyClicks(findText, QStringLiteral("TRANSFER"));
        QCOMPARE(table->currentIndex().row(), 2);
        QCOMPARE(findStatus->text(), QStringLiteral("1 of 2"));
        QTest::keyClick(findText, Qt::Key_Return);
        QCOMPARE(table->currentIndex().row(), 5);
        QTest::keyClick(findText, Qt::Key_Return);
        QCOMPARE(table->currentIndex().row(), 2);
        QTest::keyClick(findText, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(table->currentIndex().row(), 5);
        QTest::keyClick(findText, Qt::Key_F3);
        QCOMPARE(table->currentIndex().row(), 2);
        findText->clear();
        QTest::keyClicks(findText, QStringLiteral("[Brokerage]")); // Inside a split.
        QCOMPARE(table->currentIndex().row(), 4);
        findText->clear();
        QTest::keyClicks(findText, QStringLiteral("3,200"));
        QCOMPARE(table->currentIndex().row(), 0);
        findText->clear();
        QTest::keyClicks(findText, QStringLiteral("no such thing"));
        QCOMPARE(findStatus->text(), QStringLiteral("No matches"));
        QTest::keyClick(findText, Qt::Key_Escape);
        QVERIFY(!findText->isVisible() && inRegister(table));

        // Go to Date (dates shown in the system's format): the date field starts at the selected line's date, and the
        // one-key shortcuts change the date shown, as in a transaction. It goes to
        // the first line on or after the date, and Back returns.
        const auto goToDate = [&](const std::function<void(QLineEdit*)>& type) {
            // The offscreen platform doesn't reactivate a window when a dialog closes.
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QTimer::singleShot(0, [type] {
                auto* dialog = QApplication::activeModalWidget();
                QVERIFY(dialog);
                auto* edit = dialog->findChild<QLineEdit*>();
                QVERIFY(edit);
                type(edit);
                QTest::keyClick(edit, Qt::Key_Return);
            });
            QTest::keyClick(focused(table), Qt::Key_G, Qt::ControlModifier);
        };
        QString shown;
        table->setCurrentIndex(table->model()->index(1, 0));
        goToDate([&](QLineEdit* edit) {
            shown = edit->text();
            edit->setText(QStringLiteral("2026-01-07"));
        });
        QCOMPARE(shown, QDate(2026, 1, 4).toString(DateEdit::format()));
        QCOMPARE(table->currentIndex().row(), 3);
        goToDate([&](QLineEdit* edit) {
            QTest::keyClick(edit, Qt::Key_Plus);
            QTest::keyClick(edit, Qt::Key_Plus);
            shown = edit->text();
            QTest::keyClick(edit, Qt::Key_T);
        });
        QCOMPARE(shown, QDate(2026, 1, 12).toString(DateEdit::format()));
        QCOMPARE(table->currentIndex().row(), 5);
        goToDate([&](QLineEdit* edit) {
            QTest::keyClick(edit, Qt::Key_M);
            shown = edit->text();
        });
        QCOMPARE(shown, QDate(2026, 1, 1).toString(DateEdit::format())); // From the selected line's date, Jan 20.
        QCOMPARE(table->currentIndex().row(), 0);
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        for (int back = 0; back < 3; ++back)
            QTest::keyClick(focused(table), Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(table->currentIndex().row(), 1);

        // A dialog opened by a key: `act` runs inside it.
        const auto inDialog = [&](const std::function<void(QWidget*)>& act, const std::function<void()>& press) {
            window.activateWindow(); // The offscreen platform doesn't reactivate a window when a dialog closes.
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QTimer::singleShot(0, [act] {
                auto* dialog = QApplication::activeModalWidget();
                QVERIFY(dialog);
                act(dialog);
            });
            press();
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
        };

        // The Split window lists the lines, a blank one to add another, and
        // the total, as Quicken shows a payment's; Escape closes it.
        table->setCurrentIndex(table->model()->index(4, 0));
        int lines = 0;
        QString total;
        inDialog([&](QWidget* dialog) {
            auto* split = dialog->findChild<QTableWidget*>();
            lines = split->rowCount();
            total = dialog->findChild<QLabel*>(QStringLiteral("total"))->text();
            QTest::keyClick(split, Qt::Key_Escape);
        }, [&] { QTest::keyClick(focused(table), Qt::Key_S, Qt::ControlModifier); });
        QCOMPARE(lines, 3);
        QCOMPARE(total, QStringLiteral("Split total: 400.00"));
        QCOMPARE(table->currentIndex().row(), 4);

        // Ctrl+X on a split with two transfers opens the Split window to choose one.
        for (int line : {0, 1}) {
            inDialog([line](QWidget* dialog) {
                auto* split = dialog->findChild<QTableWidget*>();
                QCOMPARE(split->currentRow(), 0);
                if (line == 1)
                    QTest::keyClick(split, Qt::Key_Down);
                QTest::keyClick(split, Qt::Key_Return);
            }, [&] { QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier); });
            QCOMPARE(accounts->currentItem()->text(0), line == 0 ? QStringLiteral("Savings") : QStringLiteral("Brokerage"));
            QCOMPARE(table->currentIndex().siblingAtColumn(3).data().toString(), QStringLiteral("[Checking]"));
            QTest::keyClick(focused(table), Qt::Key_Left, Qt::AltModifier);
            QCOMPARE(table->currentIndex().row(), 4);
        }
        QTest::keyClick(focused(table), Qt::Key_Right, Qt::AltModifier);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Brokerage"));
        // From the other side, the jump lands on the split and says which line.
        QTest::keyClick(focused(table), Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(table->currentIndex().row(), 4);
        QVERIFY(window.statusBar()->currentMessage().startsWith(QStringLiteral("Line 2 of 2 in this split: [Brokerage]")));
        QTest::keyClick(focused(table), Qt::Key_A, Qt::ControlModifier);
        QVERIFY(accounts->hasFocus());
        QTest::keyClick(accounts, Qt::Key_Down);
        QTest::keyClick(accounts, Qt::Key_Return);
        QCOMPARE(table->model()->rowCount(), 3); // And the blank row.
        QVERIFY(inRegister(table));
        const auto path = settings.filePath(QStringLiteral("example.db"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](core::Database& file) {
                file.exec("INSERT INTO account(id,name,kind) VALUES (1,'Portfolio','investment');"
                          "INSERT INTO security(id,name) VALUES (1,'Example');"
                          "INSERT INTO txn(id,account_id,date) VALUES (1,1,'2026-01-01');"
                          "INSERT INTO invest(txn_id,action,security_id,ratio_new,ratio_old)"
                          " VALUES (1,'StkSplit',1,2,1);");
            });
        }
        QVERIFY(window.openLedger(path));
        QCOMPARE(table->model()->rowCount(), 2); // And the blank row.
        QCOMPARE(table->model()->index(0, 3).data().toString(), QStringLiteral("StkSplit"));
        QVERIFY(table->model()->index(0, 8).data().toString().isEmpty());
        window.addDockWidget(Qt::RightDockWidgetArea, dock);
        window.close();
        MainWindow reopened;
        QCOMPARE(reopened.dockWidgetArea(reopened.findChild<QDockWidget*>()), Qt::RightDockWidgetArea);
    }

    // Phase 4 step 3: Connect Accounts, with a provider that never touches a network.
    void connectAccounts()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("Feeds.hasten"));
        core::createLedger(QFileInfo(path).filesystemAbsoluteFilePath());
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Everyday Checking','bank'),(2,'Savings','bank');"
                "INSERT INTO feed_connection(id,kind,credential_name,created) VALUES ('simplefin','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z');"
                "INSERT INTO feed_sync(provider,last_download) VALUES ('simplefin',strftime('%Y-%m-%dT%H:%M:%SZ','now'))");
        core::FeedBatch batch{"simplefin", {{"a", "Everyday Checking x1111", {}, "Some Bank", core::Money::fromCents(1000), ""},
                                            {"b", "Rainy day x2222", {}, "Some Bank", core::Money::fromCents(2000), ""},
                                            {"c", "Card x3333", {}, "Some Bank", core::Money::fromCents(-300), ""}},
                              {}};
        // A box nobody expected fails the test at once, not after a hang.
        QString unexpected;
        QTimer watch;
        watch.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                box && box->objectName() != QStringLiteral("linkRefused") &&
                box->windowTitle() != QStringLiteral("Review link changes")) {
                unexpected = box->text();
                box->reject();
            }
        });
        watch.start(5);
        const auto comboFor = [](QDialog& dialog, const char* id) {
            return dialog.findChild<QComboBox*>(QStringLiteral("choice-%1").arg(QString::fromLatin1(id)));
        };
        const auto pick = [](QComboBox* combo, const QString& part) {
            for (int i = 0; i < combo->count(); ++i)
                if (combo->itemText(i).contains(part)) {
                    combo->setCurrentIndex(i);
                    return true;
                }
            return false;
        };
        const auto links = [&] { return db.queryInt("SELECT count(*) FROM feed_link"); };

        // Keyboard only: arrows choose, Tab moves, Enter saves.
        {
            ConnectAccountsDialog dialog(ledger, batch, nullptr);
            dialog.show();
            QVERIFY(QTest::qWaitForWindowActive(&dialog));
            auto* a = comboFor(dialog, "a");
            auto* b = comboFor(dialog, "b");
            QVERIFY(a && b && comboFor(dialog, "c"));
            QCOMPARE(a->currentIndex(), 0); // Nothing is chosen for the person
            QCOMPARE(a->itemText(0), QStringLiteral("Decide later"));
            const int suggested = a->findText(QStringLiteral("Suggested: Everyday Checking"), Qt::MatchContains);
            QVERIFY(suggested >= 0);
            QVERIFY(a->itemData(suggested, Qt::ToolTipRole).toString().startsWith(QStringLiteral("Evidence:")));
            QCOMPARE(b->currentIndex(), 0);
            QVERIFY(b->itemText(0).contains(QStringLiteral("kind unknown")));
            QCOMPARE(QApplication::focusWidget(), a);
            QTest::keyClick(a, Qt::Key_Down); // Ignore
            QTest::keyClick(a, Qt::Key_Down); // Create new account
            QVERIFY(a->currentText().startsWith(QStringLiteral("Create new account")));
            QTest::keyClick(a, Qt::Key_Tab);
            auto* createdName = dialog.findChild<QLineEdit*>(QStringLiteral("newName-a"));
            QCOMPARE(QApplication::focusWidget(), createdName);
            createdName->setText(QStringLiteral("Daily Checking"));
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
            QCOMPARE(QApplication::focusWidget(), dialog.findChild<QComboBox*>(QStringLiteral("newType-a")));
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
            QCOMPARE(QApplication::focusWidget(), b);
            for (int i = 0; i < 4; ++i)
                QTest::keyClick(b, Qt::Key_Down);
            QVERIFY2(b->currentText().contains(QStringLiteral("Link to")), qPrintable(b->currentText()));
            QTest::keyClick(b, Qt::Key_Return);
            QTRY_VERIFY(!dialog.isVisible());
            QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        }
        QCOMPARE(links(), 2);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Daily Checking'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_link WHERE external_account_id='c'"), 0); // Left for later
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_account_ignore"), 0);
        // One step takes back both links and the new account.
        core::undo(ledger);
        QCOMPARE(links(), 0);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account"), 2);
        core::redo(ledger);
        QCOMPARE(links(), 2);
        core::undo(ledger);

        // Cancelling writes nothing, Escape included.
        {
            const auto logged = db.queryInt("SELECT count(*) FROM change_log");
            ConnectAccountsDialog dialog(ledger, batch, nullptr);
            dialog.show();
            QVERIFY(pick(comboFor(dialog, "a"), QStringLiteral("Create new")));
            QVERIFY(pick(comboFor(dialog, "b"), QStringLiteral("Ignore")));
            QTest::keyClick(&dialog, Qt::Key_Escape);
            QTRY_VERIFY(!dialog.isVisible());
            QCOMPARE(dialog.result(), static_cast<int>(QDialog::Rejected));
            QCOMPARE(db.queryInt("SELECT count(*) FROM change_log"), logged);
            QCOMPARE(links(), 0);
        }
        // Saving with every account left for later writes nothing either.
        {
            const auto logged = db.queryInt("SELECT count(*) FROM change_log");
            ConnectAccountsDialog dialog(ledger, batch, nullptr);
            dialog.show();
            dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
            QCOMPARE(db.queryInt("SELECT count(*) FROM change_log"), logged);
        }

        // The same Hasten account for two feed accounts is refused with the reason, and nothing changes.
        {
            ConnectAccountsDialog dialog(ledger, batch, nullptr);
            dialog.show();
            QVERIFY(pick(comboFor(dialog, "a"), QStringLiteral("Link to Savings")));
            QVERIFY(pick(comboFor(dialog, "b"), QStringLiteral("Link to Savings")));
            QString reason;
            QTimer answer;
            answer.callOnTimeout([&] {
                if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                    box && box->objectName() == QStringLiteral("linkRefused")) {
                    reason = box->text();
                    box->accept();
                }
            });
            answer.start(5);
            dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
            QVERIFY2(reason.contains(QStringLiteral("Savings")) && reason.contains(QStringLiteral("only one")), qPrintable(reason));
            QVERIFY(dialog.isVisible()); // Still there to choose again
            QCOMPARE(links(), 0);
            QCOMPARE(db.queryInt("SELECT count(*) FROM account"), 2);
            QVERIFY(pick(comboFor(dialog, "b"), QStringLiteral("Link to Everyday Checking")));
            dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
            QCOMPARE(links(), 2);
        }
        core::undo(ledger);

        // Ignored accounts are hidden until asked for, and linking one removes its ignore.
        {
            core::linkFeedAccounts(ledger, "simplefin", {{"b", "b", core::LinkChoice::Kind::Ignore, 0, {}}},
                                   std::chrono::year{2026} / 3 / 31, std::chrono::year{2026} / 1 / 2);
            ConnectAccountsDialog dialog(ledger, batch, nullptr);
            dialog.show();
            QVERIFY(comboFor(dialog, "a") && !comboFor(dialog, "b"));
            auto* show = dialog.findChild<QCheckBox*>(QStringLiteral("showIgnored"));
            QVERIFY(show);
            QTest::keyClick(show, Qt::Key_Space);
            QVERIFY(show->isChecked());
            QVERIFY(comboFor(dialog, "b"));
            QCOMPARE(comboFor(dialog, "b")->itemText(0), QStringLiteral("Keep ignored"));
            QVERIFY(pick(comboFor(dialog, "a"), QStringLiteral("Suggested: Everyday Checking"))); // Kept across the refill
            show->setChecked(false);
            show->setChecked(true);
            QVERIFY(comboFor(dialog, "a")->currentText().startsWith(QStringLiteral("Suggested: Everyday Checking")));
            QVERIFY(pick(comboFor(dialog, "b"), QStringLiteral("Link to Savings")));
            dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
            QCOMPARE(db.queryInt("SELECT count(*) FROM feed_account_ignore"), 0);
            QCOMPARE(links(), 2);
            core::undo(ledger); // Both the links and the un-ignore
            QCOMPARE(links(), 0);
            QCOMPARE(db.queryInt("SELECT count(*) FROM feed_account_ignore"), 1);
        }

        // Existing links can be repaired in the same pane, with a preview
        // before pending downloads follow the new destination.
        {
            core::linkFeedAccounts(ledger, "simplefin", {{"a", "Everyday Checking x1111", core::LinkChoice::Kind::Existing, 1, {}}},
                                   std::chrono::year{2026} / 3 / 31, std::chrono::year{2026} / 1 / 2);
            auto maintenanceBatch = batch;
            maintenanceBatch.accounts.front().items.push_back(
                {"pending-repair", "2026-03-30", core::Money::fromCents(-1200), "Market", "{}"});
            QCOMPARE(core::storeFeed(db, maintenanceBatch), std::size_t{1});
            ConnectAccountsDialog dialog(ledger, maintenanceBatch, nullptr);
            dialog.show();
            QVERIFY(pick(comboFor(dialog, "a"), QStringLiteral("Move link to Savings")));
            QString preview;
            QTimer answer;
            answer.callOnTimeout([&] {
                if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                    box && box->windowTitle() == QStringLiteral("Review link changes")) {
                    preview = box->informativeText();
                    box->button(QMessageBox::Save)->click();
                }
            });
            answer.start(5);
            dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
            QTRY_VERIFY(!dialog.isVisible());
            QVERIFY2(preview.contains(QStringLiteral("1 pending downloads move")), qPrintable(preview));
            QCOMPARE(db.queryInt("SELECT account_id FROM feed_link WHERE external_account_id='a'"), 2);
            QCOMPARE(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='pending-repair'"), 2);
            core::undo(ledger);
            QCOMPARE(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='pending-repair'"), 1);
        }
        {
            core::FeedBatch replacementBatch{"simplefin", {
                {"new-a", "Everyday Checking x1111", {
                    {"replacement-download", "2026-03-30", core::Money::fromCents(-300), "Market", "{}"}
                }, "Some Bank", core::Money::fromCents(1000), "2026-03-30"}
            }};
            ConnectAccountsDialog dialog(ledger, replacementBatch, nullptr);
            dialog.show();
            auto* oldLink = comboFor(dialog, "a");
            QVERIFY(oldLink && pick(oldLink, QStringLiteral("Replace bank ID with Everyday Checking")));
            QString preview;
            QTimer answer;
            answer.callOnTimeout([&] {
                if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                    box && box->windowTitle() == QStringLiteral("Review link changes")) {
                    preview = box->informativeText();
                    box->button(QMessageBox::Save)->click();
                }
            });
            answer.start(5);
            dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
            QTRY_VERIFY(!dialog.isVisible());
            QVERIFY(preview.contains(QStringLiteral("new-a")));
            QCOMPARE(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin' AND external_account_id='new-a' AND account_id=1"), 1);
            QCOMPARE(db.queryInt("SELECT count(*) FROM feed_item WHERE provider_txn_id='replacement-download'"), 1);
            core::undo(ledger);
            QCOMPARE(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin' AND external_account_id='a'"), 1);
            core::redo(ledger);
        }
        QVERIFY2(unexpected.isEmpty(), qPrintable(unexpected));
    }

    void createFeedAccountDetails()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("CreateFeedAccount.hasten"));
        core::createLedger(QFileInfo(path).filesystemAbsoluteFilePath());
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES "
                "('simplefin','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z')");
        core::FeedBatch batch{"simplefin", {
            {"hsa", "Health Savings Account (1234)", {}},
            {"visa", "Rewards Visa x5678", {}},
            {"broker", "Personal Brokerage 9012", {}},
            {"unknown", "Rainy Day", {}},
            {"cash", "Travel Wallet", {}},
            {"asset", "Home Value Asset", {}},
            {"loan", "Mortgage Loan", {}},
            {"plain", "Everyday Checking", {}},
            {"plan", "Retirement Plan 2026", {}},
            {"ira", "Traditional IRA ...3456", {}}
        }};
        ConnectAccountsDialog dialog(ledger, batch, nullptr);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        for (const auto* id : {"hsa", "visa", "broker", "unknown", "cash", "asset", "loan", "plain", "plan", "ira"}) {
            auto* action = dialog.findChild<QComboBox*>(QStringLiteral("choice-%1").arg(QString::fromLatin1(id)));
            QVERIFY(action);
            int create = -1;
            for (int i = 0; i < action->count(); ++i)
                if (action->itemText(i).startsWith(QStringLiteral("Create new account"))) create = i;
            QVERIFY(create >= 0);
            action->setCurrentIndex(create);
            auto* name = dialog.findChild<QLineEdit*>(QStringLiteral("newName-%1").arg(QString::fromLatin1(id)));
            auto* type = dialog.findChild<QComboBox*>(QStringLiteral("newType-%1").arg(QString::fromLatin1(id)));
            QVERIFY2(name && type, "creating a feed account must expose editable name and type");
        }
        auto* hsaName = dialog.findChild<QLineEdit*>(QStringLiteral("newName-hsa"));
        auto* hsaType = dialog.findChild<QComboBox*>(QStringLiteral("newType-hsa"));
        auto* hsaTax = dialog.findChild<QComboBox*>(QStringLiteral("newTax-hsa"));
        QVERIFY(hsaName && hsaType && hsaTax);
        QCOMPARE(hsaName->text(), QStringLiteral("Health Savings Account"));
        QCOMPARE(hsaType->currentData().toString(), QStringLiteral("investment"));
        QCOMPARE(hsaTax->currentData().toString(), QStringLiteral("tax_free"));
        QVERIFY(hsaTax->isVisible());
        hsaTax->setCurrentIndex(hsaTax->findData(QStringLiteral("tax_deferred")));
        hsaName->setText(QStringLiteral("Family HSA"));
        auto* visaName = dialog.findChild<QLineEdit*>(QStringLiteral("newName-visa"));
        auto* visaType = dialog.findChild<QComboBox*>(QStringLiteral("newType-visa"));
        QCOMPARE(visaName->text(), QStringLiteral("Rewards Visa"));
        QCOMPARE(visaType->currentData().toString(), QStringLiteral("credit_card"));
        auto* brokerName = dialog.findChild<QLineEdit*>(QStringLiteral("newName-broker"));
        auto* brokerType = dialog.findChild<QComboBox*>(QStringLiteral("newType-broker"));
        QCOMPARE(brokerName->text(), QStringLiteral("Personal Brokerage"));
        QCOMPARE(brokerType->currentData().toString(), QStringLiteral("investment"));
        auto* unknownType = dialog.findChild<QComboBox*>(QStringLiteral("newType-unknown"));
        QCOMPARE(unknownType->currentData().toString(), QStringLiteral("bank"));
        unknownType->setCurrentIndex(unknownType->findData(QStringLiteral("cash")));
        QCOMPARE(dialog.findChild<QComboBox*>(QStringLiteral("newType-cash"))->currentData().toString(), QStringLiteral("cash"));
        QCOMPARE(dialog.findChild<QComboBox*>(QStringLiteral("newType-asset"))->currentData().toString(), QStringLiteral("asset"));
        QCOMPARE(dialog.findChild<QComboBox*>(QStringLiteral("newType-loan"))->currentData().toString(), QStringLiteral("liability"));
        QCOMPARE(dialog.findChild<QLineEdit*>(QStringLiteral("newName-plain"))->text(), QStringLiteral("Everyday Checking"));
        QCOMPARE(dialog.findChild<QLineEdit*>(QStringLiteral("newName-plan"))->text(), QStringLiteral("Retirement Plan 2026"));
        QCOMPARE(dialog.findChild<QLineEdit*>(QStringLiteral("newName-ira"))->text(), QStringLiteral("Traditional IRA"));
        QCOMPARE(dialog.findChild<QComboBox*>(QStringLiteral("newTax-ira"))->currentData().toString(), QStringLiteral("tax_deferred"));
        dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
        QVERIFY(!dialog.isVisible());
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Family HSA' AND kind='investment' AND tax_treatment='tax_deferred'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Rewards Visa' AND kind='credit_card'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Personal Brokerage' AND kind='investment' AND tax_treatment='taxable'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Rainy Day' AND kind='cash'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Travel Wallet' AND kind='cash'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Home Value Asset' AND kind='asset'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Mortgage Loan' AND kind='liability'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Retirement Plan 2026'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Traditional IRA' AND kind='investment' AND tax_treatment='tax_deferred'"), 1);
        core::undo(ledger);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account"), 0);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_link"), 0);
        core::redo(ledger);
        QCOMPARE(db.queryInt("SELECT count(*) FROM account WHERE name='Family HSA' AND tax_treatment='tax_deferred'"), 1);
    }

    void duplicateCreatedFeedAccountName()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("DuplicateFeedAccount.hasten"));
        core::createLedger(QFileInfo(path).filesystemAbsoluteFilePath());
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        db.exec("INSERT INTO account(name,kind) VALUES ('Existing Name','bank');"
                "INSERT INTO feed_connection(id,kind,credential_name,created) VALUES "
                "('simplefin','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z')");
        ConnectAccountsDialog dialog(ledger, {"simplefin", {{"new", "New Savings", {}}}}, nullptr);
        dialog.show();
        auto* action = dialog.findChild<QComboBox*>(QStringLiteral("choice-new"));
        QVERIFY(action);
        for (int i = 0; i < action->count(); ++i)
            if (action->itemText(i).startsWith(QStringLiteral("Create new account"))) action->setCurrentIndex(i);
        auto* name = dialog.findChild<QLineEdit*>(QStringLiteral("newName-new"));
        QVERIFY(name);
        name->setText(QStringLiteral("Existing Name"));
        QString message;
        QTimer answer;
        answer.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                message = box->text();
                box->accept();
            }
        });
        answer.start(5);
        dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
        QVERIFY2(message.contains(QStringLiteral("already exists")), qPrintable(message));
        QVERIFY(dialog.isVisible());
        QCOMPARE(db.queryInt("SELECT count(*) FROM account"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_link"), 0);
    }

    void emptyCreatedFeedAccountNameIsRejected()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("EmptyFeedAccountName.hasten"));
        core::createLedger(QFileInfo(path).filesystemAbsoluteFilePath());
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES "
                "('simplefin','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z')");
        ConnectAccountsDialog dialog(ledger, {"simplefin", {{"new", "New Savings", {}}}}, nullptr);
        dialog.show();
        auto* action = dialog.findChild<QComboBox*>(QStringLiteral("choice-new"));
        QVERIFY(action);
        for (int i = 0; i < action->count(); ++i)
            if (action->itemText(i).startsWith(QStringLiteral("Create new account"))) action->setCurrentIndex(i);
        auto* name = dialog.findChild<QLineEdit*>(QStringLiteral("newName-new"));
        QVERIFY(name);
        name->clear();
        QString message;
        QTimer answer;
        answer.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                message = box->text();
                box->accept();
            }
        });
        answer.start(5);
        dialog.findChild<QPushButton*>(QStringLiteral("saveLinks"))->click();
        QVERIFY(message.contains(QStringLiteral("needs a name")));
        QVERIFY(dialog.isVisible());
        QCOMPARE(db.queryInt("SELECT count(*) FROM account"), 0);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_link"), 0);
    }

    void failedClaimSave()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("Denied.hasten"));
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        db.exec("CREATE TRIGGER fail_save BEFORE INSERT ON feed_connection BEGIN SELECT RAISE(ABORT,'cannot save'); END");
        QString message;
        QTimer poll;
        poll.callOnTimeout([&] {
            if (auto* token = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                token->setTextValue(QStringLiteral("trial"));
                token->accept();
            } else if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                message = box->text();
                box->reject();
            }
        });
        poll.start(5);
        std::string saved, removed;
        MainWindow window;
        window.setFeedServices({{}, [&](const auto& c, const auto&) { saved = c.credentialName; },
                               [&](const auto& c) { removed = c.credentialName; }});
        window.show();
        QVERIFY(window.openLedger(path));
        window.findChild<QAction*>(QStringLiteral("connections"))->trigger();
        auto* manager = window.findChild<ConnectionsDialog*>();
        QVERIFY(manager);
        manager->findChild<QPushButton*>(QStringLiteral("addConnection"))->click();
        QTRY_VERIFY(message.contains(QStringLiteral("cannot save")));
        QVERIFY(!saved.empty());
        QCOMPARE(removed, saved);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_connection"), 0);
        QVERIFY(window.close());
    }

    void missingFeedCredential()
    {
        struct EmptyStore final : core::CredentialStore {
            std::optional<std::string> read() override { return std::nullopt; }
            void write(const std::string&) override {}
            void remove() override {}
        };
        feedclient::SimpleFinClient client(std::make_shared<EmptyStore>(), "p");
        const auto today = std::chrono::year{2026}/1/1;
        QVERIFY_THROWS_EXCEPTION(core::FeedError, client.download(today, today));
    }

    void claimStaysInLedger()
    {
        QTemporaryDir dir;
        const auto a = dir.filePath(QStringLiteral("A.hasten"));
        const auto b = dir.filePath(QStringLiteral("B.hasten"));
        core::createLedger(QFileInfo(a).filesystemAbsoluteFilePath());
        core::createLedger(QFileInfo(b).filesystemAbsoluteFilePath());
        QSemaphore release;
        std::atomic<int> downloads{0};
        MainWindow window;
        window.setFeedServices({[&](const auto& c, core::Date, core::Date) {
            ++downloads;
            return feedclient::FeedDownload{{}, {c.id, {{"x","Example",{}}}}};
        }, [&](const auto&, const auto&) { release.tryAcquire(1, 3000); }});
        window.show();
        QVERIFY(window.openLedger(a));
        QString error;
        QTimer poll;
        poll.callOnTimeout([&] {
            if (auto* input = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                input->setTextValue(QStringLiteral("fake"));
                input->accept();
            } else if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                error = box->text();
                box->reject();
            }
        });
        poll.start(5);
        window.findChild<QAction*>(QStringLiteral("connections"))->trigger();
        auto* manager = window.findChild<ConnectionsDialog*>();
        QVERIFY(manager);
        manager->findChild<QPushButton*>(QStringLiteral("addConnection"))->click();
        const bool switched = window.openLedger(b);
        const bool closed = window.close();
        release.release();
        QTRY_VERIFY(window.findChild<QAction*>(QStringLiteral("downloadNow"))->isEnabled());
        core::Database check(b.toStdString(), core::Database::Mode::Inspect);
        QCOMPARE(check.queryInt("SELECT count(*) FROM feed_connection"), 0);
        QCOMPARE(check.queryInt("SELECT count(*) FROM feed_sync"), 0);
        QVERIFY(!switched && !closed);
        QCOMPARE(downloads.load(), 1);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        auto* dialog = window.findChild<ConnectionsDialog*>();
        QVERIFY(dialog);
        dialog->reject();
        QVERIFY(window.openLedger(b));
    }

    void emptyFeed_data()
    {
        QTest::addColumn<QString>("message");
        QTest::newRow("empty") << QString();
        QTest::newRow("notice") << QStringLiteral("Please reconnect");
    }

    void emptyFeed()
    {
        QFETCH(QString, message);
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("Empty.hasten"));
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z');"
                "INSERT INTO feed_sync(provider,last_download) VALUES('p',strftime('%Y-%m-%dT%H:%M:%SZ','now'))");
        std::atomic<int> calls{0};
        MainWindow window;
        window.setFeedServices({[&](const auto& c, core::Date, core::Date) {
            if (++calls > 1)
                throw core::FeedError("Repeated download");
            feedclient::FeedDownload result;
            result.batch.provider = c.id;
            if (!message.isEmpty())
                result.batch.messages.push_back(message.toStdString());
            return result;
        }, {}});
        QString error;
        QTimer poll;
        poll.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                error = box->text();
                box->reject();
            }
        });
        poll.start(5);
        window.show();
        QVERIFY(window.openLedger(path));
        window.findChild<QAction*>(QStringLiteral("connections"))->trigger();
        auto* download = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        download->trigger();
        QTRY_VERIFY(download->isEnabled());
        QCOMPARE(calls.load(), 1);
        QVERIFY(window.statusBar()->currentMessage().contains(message));
        window.findChild<QAction*>(QStringLiteral("connections"))->trigger();
        QVERIFY(download->isEnabled());
        QCOMPARE(calls.load(), 1);
        QVERIFY(error.isEmpty());
        QVERIFY(!window.findChild<ConnectAccountsDialog*>());
        QVERIFY(window.close());
    }

    void recoveryAfterRestart()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("Recover.hasten"));
        const auto today = QDate::currentDate();
        const auto todayText = today.toString(Qt::ISODate).toStdString();
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z');"
                    "INSERT INTO feed_sync(provider,last_download) VALUES('p','" + QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString() + "');"
                    "INSERT INTO account(id,name,kind) VALUES(1,'Everyday','bank');"
                    "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','A',1,'" + todayText + "')");
        } // A new window starts with no cached batch.
        std::atomic<int> calls{0};
        core::Date requestedFirst{};
        MainWindow window;
        window.setFeedServices({[&](const auto& connection, core::Date first, core::Date) {
            ++calls;
            requestedFirst = first;
            const auto old = today.addDays(-30);
            core::FeedAccount account{"A", "Everyday", {{"old", old.toString(Qt::ISODate).toStdString(),
                core::Money::fromCents(-300), "MARKET", ""}}, {}, std::nullopt, {}};
            core::FeedBatch batch{connection.id, {account}};
            return feedclient::FeedDownload{{}, std::move(batch)};
        }, {}});
        window.show();
        QVERIFY(window.openLedger(path));
        auto* review = window.findChild<QAction*>(QStringLiteral("connections"));
        auto* notice = window.findChild<QWidget*>(QStringLiteral("feedNotice"));
        QVERIFY(notice && notice->isVisible());
        auto* noticeButton = window.findChild<QPushButton*>(QStringLiteral("feedReview"));
        QVERIFY(noticeButton && noticeButton->text().contains(QStringLiteral("Include earlier")));
        review->trigger();
        auto* dialog = window.findChild<ConnectionsDialog*>();
        QVERIFY(dialog);
        auto* include = dialog->findChild<QPushButton*>(QStringLiteral("includeEarlier-A"));
        QVERIFY(include);
        include->click();
        auto* download = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        QTRY_VERIFY(download->isEnabled());
        QCOMPARE(calls.load(), 1);
        const auto reach = today.addDays(1 - core::kSimpleFinReachDays);
        QCOMPARE(requestedFirst, std::chrono::year{reach.year()} / reach.month() / reach.day());
        core::Database verify(path.toStdString(), core::Database::Mode::Inspect);
        QCOMPARE(verify.queryInt("SELECT count(*) FROM feed_item WHERE provider_txn_id='old'"), 1);
        auto restored = verify.prepare("SELECT start_date FROM feed_link WHERE external_account_id='A'");
        QVERIFY(restored.step());
        QCOMPARE(QString::fromStdString(restored.text(0)), reach.toString(Qt::ISODate));
        QVERIFY(window.close());
    }

    void downloadAllConnections()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("AllFeeds.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO feed_connection(id,kind,credential_name,created,name) VALUES"
                    "('one','simplefin','c1','2026-01-01T00:00:00Z','One'),"
                    "('two','simplefin','c2','2026-01-02T00:00:00Z','Two'),"
                    "('three','simplefin','c3','2026-01-03T00:00:00Z','Three');"
                    "INSERT INTO feed_sync(provider,last_download) SELECT id,strftime('%Y-%m-%dT%H:%M:%SZ','now') FROM feed_connection");
        }
        QStringList calls;
        MainWindow window;
        window.setFeedServices({[&](const auto& c, core::Date, core::Date) {
            calls << QString::fromStdString(c.id);
            if (c.id == "two")
                throw core::FeedError("fake network error");
            feedclient::FeedDownload download;
            download.batch.provider = c.id;
            return download;
        }, {}});
        QVERIFY(window.openLedger(path));
        auto* action = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        action->trigger();
        QTRY_VERIFY(action->isEnabled());
        QCOMPARE(calls, (QStringList{"three", "two", "one"}));
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("couldn't be reached")));
        QVERIFY(!QApplication::activeModalWidget());
        QVERIFY(window.close());
    }

    void startupCatchup()
    {
        QTemporaryDir dir;
        QStringList called;
        const auto prepare = [&](const QString& name, const QString& age) {
            const auto path = dir.filePath(name);
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','cred','2026-01-01T00:00:00Z');"
                    "INSERT INTO feed_sync(provider,last_download) VALUES('p',strftime('%Y-%m-%dT%H:%M:%SZ','now','" + age.toStdString() + "'))");
            return path;
        };
        MainWindow window;
        window.setFeedServices({[&](const auto& c, core::Date, core::Date) {
            called << QString::fromStdString(c.id);
            feedclient::FeedDownload download;
            download.batch.provider = c.id;
            return download;
        }, {}});
        const auto fresh = prepare(QStringLiteral("Fresh.hasten"), "-23 hours");
        QVERIFY(window.openLedger(fresh));
        QTest::qWait(100);
        QVERIFY(called.isEmpty());
        QVERIFY(window.close());
        const auto stale = prepare(QStringLiteral("Stale.hasten"), "-25 hours");
        MainWindow next;
        next.setFeedServices({[&](const auto& c, core::Date, core::Date) {
            called << QString::fromStdString(c.id);
            feedclient::FeedDownload download;
            download.batch.provider = c.id;
            return download;
        }, {}});
        QVERIFY(next.openLedger(stale));
        const auto* action = next.findChild<QAction*>(QStringLiteral("downloadNow"));
        QTRY_COMPARE(called.size(), 1);
        QTRY_VERIFY(action->isEnabled());
        QTest::qWait(100);
        QCOMPARE(called.size(), 1);
        QVERIFY(next.close());
    }

    void staleProviderLinkOpensConnectionsForReview()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("StaleProvider.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            core::FeedConnection connection{"p", "simplefin", "cred", "Checking link"};
            core::addFeedConnection(ledger, connection);
            db.exec("INSERT INTO account(id,name,kind) VALUES(1,'Fictional Checking x1111','bank'),(2,'Other Checking x2222','bank')");
            core::FeedBatch initial{connection.id, {
                {"old-id", "Fictional Checking x1111", {}, "Sample Bank", core::Money::fromCents(100000), "2026-12-18"},
                {"old-id-2", "Other Checking x2222", {}, "Sample Bank", core::Money::fromCents(200000), "2026-12-18"}
            }, {}, true};
            core::storeDownload(db, initial);
            core::linkFeedAccounts(ledger, connection.id,
                {{"old-id", "Fictional Checking x1111", core::LinkChoice::Kind::Existing, 1, {}},
                 {"old-id-2", "Other Checking x2222", core::LinkChoice::Kind::Existing, 2, {}}},
                feedclient::dateOf(QDate::currentDate()), feedclient::dateOf(QDate::currentDate().addDays(-89)));
            db.exec("UPDATE feed_sync SET last_download=strftime('%Y-%m-%dT%H:%M:%SZ','now')");
        }
        MainWindow window;
        window.setFeedServices({[](const auto& connection, core::Date, core::Date) {
            core::FeedBatch batch{connection.id, {
                {"new-id", "Fictional Checking x1111", {}, "Sample Bank", core::Money::fromCents(100000), "2026-12-19"},
                {"new-id-2", "Other Checking x2222", {}, "Sample Bank", core::Money::fromCents(200000), "2026-12-19"}
            }};
            batch.accountListComplete = true;
            return feedclient::FeedDownload{{}, std::move(batch)};
        }, {}});
        QVERIFY(window.openLedger(path));
        bool promptShown = false;
        QTimer answer;
        answer.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                box && box->windowTitle() == QStringLiteral("Provider accounts changed")) {
                promptShown = true;
                box->button(QMessageBox::Yes)->click();
            }
        });
        answer.start(5);
        window.findChild<QAction*>(QStringLiteral("downloadNow"))->trigger();
        QTRY_VERIFY(promptShown);
        auto* connections = window.findChild<ConnectionsDialog*>(QStringLiteral("connectionsWindow"));
        QTRY_VERIFY(connections);
        auto* oldName = connections->findChild<QLabel*>(QStringLiteral("feedAccountName-old-id"));
        QVERIFY(oldName);
        QVERIFY(oldName->toolTip().contains(QStringLiteral("no longer reported")) ||
                oldName->accessibleName().contains(QStringLiteral("no longer reported")));
        auto* repair = connections->findChild<QComboBox*>(QStringLiteral("choice-old-id"));
        QVERIFY(repair);
        QVERIFY(repair->findText(QStringLiteral("Replace bank ID with"), Qt::MatchContains) >= 0);
        QVERIFY(repair->findText(QStringLiteral("Move link to"), Qt::MatchContains) >= 0);
        QVERIFY(repair->findText(QStringLiteral("Remove this link")) >= 0);
        auto* accounts = connections->findChild<ConnectionAccountsPane*>();
        QVERIFY(accounts);
        accounts->setAccountFilter({});
        auto* occupied = connections->findChild<QComboBox*>(QStringLiteral("choice-old-id-2"));
        QVERIFY(occupied);
        QVERIFY(occupied->findText(QStringLiteral("Replace bank ID with"), Qt::MatchContains) >= 0);
        connections->close();
        QVERIFY(window.close());
        core::Database verify(path.toStdString(), core::Database::Mode::Inspect);
        QCOMPARE(verify.queryInt("SELECT count(*) FROM feed_link WHERE provider='p' AND external_account_id IN ('old-id','old-id-2')"), 2);
        QCOMPARE(verify.queryInt("SELECT count(*) FROM feed_link WHERE provider='p' AND external_account_id IN ('new-id','new-id-2')"), 0);
    }

    void connectionsShowUnknownAccountCountBeforeFirstCompleteDownload()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("UnknownAccountCount.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            core::addFeedConnection(ledger, {"p", "simplefin", "cred", "Count check"});
        }
        MainWindow window;
        QVERIFY(window.openLedger(path));
        window.findChild<QAction*>(QStringLiteral("connections"))->trigger();
        auto* dialog = window.findChild<ConnectionsDialog*>(QStringLiteral("connectionsWindow"));
        QVERIFY(dialog);
        auto* counts = dialog->findChild<QLabel*>(QStringLiteral("connectionAccountCounts"));
        QVERIFY(counts);
        QVERIFY(counts->text().contains(QStringLiteral("not downloaded yet")));
        QVERIFY(window.close());
    }

    void disconnectReenablesFeedActions()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("Disconnect.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','cred','2026-01-01T00:00:00Z');"
                    "INSERT INTO feed_sync(provider,last_download) VALUES('p',strftime('%Y-%m-%dT%H:%M:%SZ','now'))");
        }
        std::atomic<int> removed{0};
        MainWindow window;
        window.setFeedServices({[](const auto& c, core::Date, core::Date) {
            feedclient::FeedDownload download;
            download.batch.provider = c.id;
            return download;
        }, {}, [&](const auto&) { ++removed; }, {}});
        QVERIFY(window.openLedger(path));
        auto* download = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        QVERIFY(download->isEnabled());
        window.findChild<QAction*>(QStringLiteral("connections"))->trigger();
        auto* manager = window.findChild<ConnectionsDialog*>();
        QVERIFY(manager);
        auto* disconnect = manager->findChild<QPushButton*>(QStringLiteral("disconnectConnection"));
        QVERIFY(disconnect && disconnect->isEnabled());
        QTimer answer;
        answer.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                       box && box->text().contains(QStringLiteral("Disconnect SimpleFIN?"))) {
                box->button(QMessageBox::Yes)->click();
            }
        });
        answer.start(5);
        disconnect->click();
        QTRY_COMPARE(removed.load(), 1);
        QTRY_VERIFY(download->isEnabled());
        answer.stop();
        QTRY_VERIFY(!disconnect->isEnabled());
        manager->reject();
        QVERIFY(window.close());
    }

    void replacingTokenKeepsConnectionLinks()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("ReplaceToken.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO account(id,name,kind) VALUES(1,'Everyday','bank');"
                    "INSERT INTO feed_connection(id,kind,credential_name,created,name) "
                    "VALUES('p','simplefin','credential:p','2026-01-01T00:00:00Z','Daily');"
                    "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) "
                    "VALUES('p','A',1,'2026-01-01')");
        }
        std::atomic<bool> replaced{false};
        std::string claimedToken;
        std::string originalId;
        std::string temporaryId;
        std::string originalCredential;
        std::string temporaryCredential;
        MainWindow window;
        window.setFeedServices({[](const core::FeedConnection& connection, core::Date, core::Date) {
                                    return feedclient::FeedDownload{{}, {connection.id, {}}};
                                },
                                [&](const core::FeedConnection& connection, const std::string& token) {
                                    temporaryId = connection.id;
                                    claimedToken = token;
                                },
                                [](const core::FeedConnection&) {},
                                [](const core::FeedConnection&) { return FeedCredentialState::Present; },
                                [&](const core::FeedConnection& original, const core::FeedConnection& temporary) {
                                    originalId = original.id;
                                    temporaryId = temporary.id;
                                    originalCredential = original.credentialName;
                                    temporaryCredential = temporary.credentialName;
                                    replaced.store(true, std::memory_order_release);
                                }});
        QVERIFY(window.openLedger(path));
        window.findChild<QAction*>(QStringLiteral("connections"))->trigger();
        auto* manager = window.findChild<ConnectionsDialog*>();
        QVERIFY(manager);
        QTimer answer;
        answer.callOnTimeout([&] {
            if (auto* input = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                input->setTextValue(QStringLiteral("fresh-token"));
                input->accept();
            }
        });
        answer.start(5);
        manager->findChild<QPushButton*>(QStringLiteral("replaceConnectionToken"))->click();
        QTRY_VERIFY(replaced.load(std::memory_order_acquire));
        answer.stop();
        QCOMPARE(claimedToken, std::string("fresh-token"));
        QCOMPARE(originalId, std::string("p"));
        QCOMPARE(temporaryId, originalId);
        QVERIFY(temporaryCredential != originalCredential);
        core::Database check(path.toStdString(), core::Database::Mode::Inspect);
        QCOMPARE(check.queryInt("SELECT count(*) FROM feed_connection WHERE id='p'"), 1);
        QCOMPARE(check.queryInt("SELECT count(*) FROM feed_link WHERE provider='p' AND external_account_id='A'"), 1);
        QTRY_VERIFY(manager->findChild<QPushButton*>(QStringLiteral("replaceConnectionToken"))->isEnabled());
        manager->reject();
        QVERIFY(window.close());
    }

    void downloadKeepsLedgerOpenUntilFailureRecorded()
    {
        QTemporaryDir dir;
        const auto activePath = dir.filePath(QStringLiteral("SlowDownload.hasten"));
        const auto otherPath = dir.filePath(QStringLiteral("Other.hasten"));
        {
            core::Database db(activePath.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) "
                    "VALUES('p','simplefin','credential:p','2026-01-01T00:00:00Z');"
                    "INSERT INTO feed_sync(provider,last_download) VALUES('p',strftime('%Y-%m-%dT%H:%M:%SZ','now'))");
        }
        core::createLedger(QFileInfo(otherPath).filesystemAbsoluteFilePath());
        QSemaphore entered;
        QSemaphore release;
        MainWindow window;
        window.setFeedServices({[&](const core::FeedConnection&, core::Date, core::Date) -> feedclient::FeedDownload {
                                    entered.release();
                                    release.acquire();
                                    throw core::FeedError("simulated failure");
                                }, {}});
        QVERIFY(window.openLedger(activePath));
        auto* download = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        QVERIFY(download && download->isEnabled());
        QTimer dismiss;
        dismiss.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                box->accept();
        });
        dismiss.start(5);
        download->trigger();
        QVERIFY(entered.tryAcquire(1, 3000));
        QVERIFY(!window.openLedger(otherPath));
        QVERIFY(!window.close());
        release.release();
        QTRY_VERIFY(download->isEnabled());
        dismiss.stop();
        core::Database check(activePath.toStdString(), core::Database::Mode::Inspect);
        QCOMPARE(check.queryInt("SELECT count(*) FROM feed_sync_failure WHERE provider='p' AND failure='download_failed'"), 1);
        QVERIFY(window.close());
    }

    void firstDownload()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("First.hasten"));
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z');"
                "INSERT INTO feed_sync(provider,last_download) VALUES('p',strftime('%Y-%m-%dT%H:%M:%SZ','now'));"
                "INSERT INTO account(id,name,kind) VALUES(1,'Home','bank');"
                "INSERT INTO txn(id,account_id,date,payee) VALUES(1,1,date('now','localtime','-70 days'),'Shop');"
                "INSERT INTO split(txn_id,seq,amount) VALUES(1,0,-300)");
        const auto today = QDate::currentDate();
        const auto day = [&](int offset){ return today.addDays(offset).toString(Qt::ISODate).toStdString(); };
        std::atomic<int> calls{0};
        std::vector<std::pair<core::Date,core::Date>> ranges;
        MainWindow window;
        window.setFeedServices({[&](const auto& c, core::Date first, core::Date last) {
            ++calls;
            ranges.emplace_back(first,last);
            core::FeedAccount home{"x","Home",{}, "Bank", core::Money::fromCents(500), day(0)};
            const auto amount = core::Money::fromCents(-300);
            if (calls != 2)
                home.items = {{"recent",day(-1),amount,"SHOP","r"},{"early",day(-70),amount,"Old","r"}};
            if (calls != 1)
                home.items.push_back({"older",day(-69),amount,"SHOP","r"});
            auto ignored = home;
            ignored.externalId = "y";
            return feedclient::FeedDownload{{}, {c.id, {home,ignored}}};
        }, {}});
        QString error;
        QTimer poll;
        poll.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                error = box->text();
                box->reject();
            }
        });
        poll.start(5);
        window.show();
        QVERIFY(window.openLedger(path));
        auto* review = window.findChild<QAction*>(QStringLiteral("connections"));
        review->trigger();
        QPointer<ConnectionsDialog> dialog;
        QTRY_VERIFY((dialog = window.findChild<ConnectionsDialog*>()));
        dialog->reject();
        QTRY_VERIFY(dialog.isNull());
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_item"), 0);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_link"), 0);
        auto* downloadNow = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        downloadNow->trigger();
        QTRY_COMPARE(calls.load(), 1);
        QTRY_VERIFY(downloadNow->isEnabled());
        review->trigger();
        QTRY_VERIFY((dialog = window.findChild<ConnectionsDialog*>()));
        auto* choice = dialog->findChild<QComboBox*>(QStringLiteral("choice-x"));
        QVERIFY(choice);
        choice->setCurrentIndex(choice->findText(QStringLiteral("Link to Home"), Qt::MatchStartsWith));
        dialog->findChild<QComboBox*>(QStringLiteral("choice-y"))->setCurrentIndex(1);
        dialog->findChild<QPushButton*>(QStringLiteral("saveConnectionAccounts"))->click();
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_item WHERE provider_txn_id='recent'"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_balance WHERE external_account_id='x' AND balance=500"), 1);
        auto* panel = window.findChild<QTableWidget*>(QStringLiteral("downloads"));
        QVERIFY(panel && panel->isVisible());
        QCOMPARE(panel->rowCount(), 2); // The overlapping 70-day entry is offered for matching too.
        QVERIFY(!panel->isEnabled());
        for (const auto* name : {"acceptDownload","matchDownload","ignoreDownload","acceptAllDownloads"}) {
            auto* button = window.findChild<QPushButton*>(QString::fromLatin1(name));
            QVERIFY(button && !button->isEnabled());
            button->click();
        }
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_ignore"), 0);
        auto* download = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        QTRY_VERIFY(download->isEnabled());
        QCOMPARE(calls.load(), 2);
        QVERIFY(panel->isEnabled());
        const auto cutoff = today.addDays(1 - core::kSimpleFinReachDays);
        QVERIFY(ranges[1].first == std::chrono::year{cutoff.year()} / cutoff.month() / cutoff.day());
        QVERIFY(ranges[1].second == core::Date(std::chrono::sys_days(ranges[0].first) - std::chrono::days{1}));
        QCOMPARE(panel->rowCount(), 3);
        QVERIFY(panel->item(0,3)->text().contains(QStringLiteral("Shop")));
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_match"), 0);
        QCOMPARE(db.queryInt("SELECT count(*) FROM txn"), 1);
        download->trigger();
        download->trigger();
        QVERIFY(!window.close());
        QTRY_VERIFY(download->isEnabled());
        QCOMPARE(calls.load(), 3);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_item"), 3);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_balance"), 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_account_ignore"), 1);
        QVERIFY2(error.isEmpty(), qPrintable(error));
    }

    void conflictDownload()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("Conflict.hasten"));
        core::Database db(path.toStdString());
        core::Ledger schema(db);
        db.exec(R"(
            INSERT INTO account(id,name,kind) VALUES(1,'Home','bank');
            INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw)
              VALUES(1,1,'p','a','2026-01-01',-300,'Cafe','raw');
            INSERT INTO feed_conflict(feed_item_id,external_account_id,posted,amount,description,raw,received)
              VALUES(1,'A','2026-01-01',-500,'Shop','raw','2026-02-01T00:00:00Z');
        )");
        MainWindow window;
        window.show();
        QVERIFY(window.openLedger(path));
        auto* list = window.findChild<QTableWidget*>(QStringLiteral("downloads"));
        QVERIFY(list && list->rowCount() == 1);
        QCOMPARE(list->item(0, 1)->text(), QStringLiteral("Shop"));
        QVERIFY(list->item(0, 3)->text().contains(QStringLiteral("Needs review")));
        QVERIFY(list->item(0, 3)->text().contains(QStringLiteral("Cafe")));
        QVERIFY(!window.findChild<QPushButton*>(QStringLiteral("acceptDownload"))->isEnabled());
        QVERIFY(!window.findChild<QPushButton*>(QStringLiteral("ignoreDownload"))->isEnabled());
        QTimer resolve;
        resolve.callOnTimeout([&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* latest = dialog->findChild<QPushButton*>(QStringLiteral("useLatestConflict"));
            if (!latest) {
                dialog->reject();
                return;
            }
            QVERIFY(dialog->findChild<QTableWidget*>(QStringLiteral("conflictVersions"))->rowCount() == 2);
            latest->click();
        });
        resolve.start(10);
        list->setCurrentCell(0, 0);
        window.findChild<QPushButton*>(QStringLiteral("reviewDownloadConflict"))->click();
        QTRY_COMPARE(db.queryInt("SELECT amount FROM effective_feed_item WHERE id=1"), -500);
        QCOMPARE(db.queryInt("SELECT resolved FROM feed_conflict"), 1);
        QVERIFY(!list->item(0, 3)->text().contains(QStringLiteral("Needs review")));
    }

    void duplicateDownload()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("Duplicate.hasten"));
        core::Database db(path.toStdString());
        core::Ledger schema(db);
        db.exec(R"(
            INSERT INTO account(id,name,kind) VALUES(1,'Home','bank');
            INSERT INTO txn(id,account_id,date,payee,cleared) VALUES(1,1,'2026-01-01','Cafe',1);
            INSERT INTO split(txn_id,seq,amount) VALUES(1,0,-300);
            INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw)
              VALUES(1,1,'p','a','2026-01-01',-300,'Cafe','raw'),(2,1,'q','b','2026-01-02',-300,'Cafe','raw');
            INSERT INTO feed_match VALUES(1,1);
        )");
        MainWindow window;
        QTimer poll;
        int questions = 0;
        poll.callOnTimeout([&] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                if (auto* box = qobject_cast<QMessageBox*>(dialog);
                    box && box->windowTitle() == QStringLiteral("Possible duplicate") && questions < 2)
                    box->button(++questions == 1 ? QMessageBox::No : QMessageBox::Yes)->click();
                else if (auto* payee = dialog->findChild<QLineEdit*>(QStringLiteral("acceptDownloadPayee")))
                    QTest::keyClick(payee, Qt::Key_Return);
                else
                    dialog->reject();
            }
        });
        poll.start(10);
        window.show();
        QVERIFY(window.openLedger(path));
        auto* list = window.findChild<QTableWidget*>(QStringLiteral("downloads"));
        auto* accept = window.findChild<QPushButton*>(QStringLiteral("acceptDownload"));
        QVERIFY(list && accept && list->rowCount() == 1);
        QVERIFY(list->item(0, 3)->text().contains(QStringLiteral("#1")));
        accept->click();
        QCOMPARE(questions, 1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM txn"), 1);
        accept->click();
        QCOMPARE(questions, 2);
        QCOMPARE(db.queryInt("SELECT count(*) FROM txn"), 2);
    }

    void transferDownloads()
    {
        for (const auto& profile : {QStringLiteral("Windows Standard"), QStringLiteral("Quicken Standard")}) {
            QTemporaryDir dir;
            const auto path = dir.filePath(QStringLiteral("Transfers.hasten"));
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            ledger.write([](auto& d) {
                d.exec(R"(
                    INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank'),(2,'Visa','credit_card');
                    INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','A',1,'2025-01-01'),('p','B',2,'2025-01-01');
                    INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw)
                      VALUES(1,1,'p','a','2026-01-01',-300,'Debit','raw'),
                            (2,2,'p','b','2026-01-03',300,'Payment','raw');
                )");
            }, core::Ledger::Mode::Bulk);
            MainWindow window;
            window.show();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QVERIFY(window.openLedger(path));
            for (auto* action : window.findChildren<QAction*>())
                if (action->text() == profile)
                    action->trigger();
            auto* list = window.findChild<QTableWidget*>(QStringLiteral("downloads"));
            auto* reject = window.findChild<QPushButton*>(QStringLiteral("rejectTransfer"));
            auto* all = window.findChild<QPushButton*>(QStringLiteral("acceptAllDownloads"));
            QVERIFY(list && reject && all && all->isEnabled() && reject->isVisible());
            const auto detail = list->item(0, 3)->text();
            QVERIFY(detail.contains(QStringLiteral("Transfer to Visa")) && detail.contains(QStringLiteral("Payment")));
            if (profile == QStringLiteral("Windows Standard")) {
                QTest::keyClick(reject, Qt::Key_Space);
                QVERIFY(!reject->isVisible() && !all->isEnabled());
                QCOMPARE(db.queryInt("SELECT count(*) FROM txn"), 0);
            } else {
                QTimer confirm;
                confirm.callOnTimeout([&] {
                    auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                    if (box && box->windowTitle() == QStringLiteral("Accept all downloads"))
                        box->button(QMessageBox::Yes)->click();
                });
                confirm.start(10);
                QTest::keyClick(all, Qt::Key_Space);
                QCOMPARE(db.queryInt("SELECT count(*) FROM feed_match"), 2);
            }
        }
    }

    void reconcileStatement_data()
    {
        QTest::addColumn<bool>("windows");
        QTest::newRow("Windows") << true;
        QTest::newRow("Quicken") << false;
    }

    void reconcileStatement()
    {
        QFETCH(bool, windows);
        QSettings().setValue(QStringLiteral("windowsKeys"),windows);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path=dir.filePath(QStringLiteral("Statement.hasten"));
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        ledger.write([](auto& d){
            d.exec(R"(
                INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank');
                INSERT INTO txn(id,account_id,date,payee,cleared) VALUES
                    (1,1,'2026-01-01','Opening',2),(2,1,'2026-01-15','Market',0);
                INSERT INTO split(id,txn_id,seq,amount) VALUES(1,1,0,1000),(2,2,0,-150);
                INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','a',1,'2026-01-01');
            )");
        },core::Ledger::Mode::Bulk);
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        QString unexpectedMessage;
        QTimer unexpected;
        unexpected.callOnTimeout([&]{
            if (auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                unexpectedMessage=box->text();
                box->reject();
            }
        });
        unexpected.start(50);
        auto* action=window.findChild<QAction*>(QStringLiteral("reconcileAccount"));
        QVERIFY(action && action->isEnabled());
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTest::keyClick(focused(window.findChild<RegisterView*>()),Qt::Key_R,Qt::ControlModifier);
        QTRY_VERIFY(window.findChild<QDialog*>(QStringLiteral("reconcileDialog")));
        QPointer<QDialog> dialog=window.findChild<QDialog*>(QStringLiteral("reconcileDialog"));
        QVERIFY(QTest::qWaitForWindowActive(dialog));
        auto* date=dialog->findChild<DateEdit*>(QStringLiteral("statementDate"));
        auto* ending=dialog->findChild<QLineEdit*>(QStringLiteral("statementEnding"));
        auto* list=dialog->findChild<QTreeWidget*>(QStringLiteral("reconcileCandidates"));
        QVERIFY(date && ending && list);
        date->setFocus();
        QTest::keyClick(date,Qt::Key_A,Qt::ControlModifier);
        QTest::keyClicks(date,QStringLiteral("2026-01-31"));
        QTest::keyClick(date,Qt::Key_Tab);
        QCOMPARE(date->date(),QDate(2026,1,31));
        QVERIFY(ending->text().isEmpty());
        auto* offer = dialog->findChild<QPushButton*>(QStringLiteral("statementBankOffer"));
        QVERIFY(offer && !offer->isVisible());
        // A download arrives during the statement, while the window is active.
        ledger.write([](auto& d) {
            d.exec("INSERT INTO feed_balance VALUES('p','a','2026-01-31',850);"
                   "INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw) "
                   "VALUES(1,'p','new','2026-02-01',-50,'Later download','raw')");
        }, core::Ledger::Mode::Bulk);
        // The same refresh path used when a background delivery is stored.
        window.findChild<DownloadPanel*>()->filterChanged();
        QVERIFY(offer->isVisible());
        QVERIFY(ending->text().isEmpty());
        offer->setFocus();
        QTest::keyClick(offer,Qt::Key_Space);
        QCOMPARE(ending->text(),QStringLiteral("8.50"));
        list->setFocus();
        QTest::keyClick(list,Qt::Key_Space);
        QCOMPARE(list->currentItem()->checkState(0),Qt::Checked);
        auto* later=dialog->findChild<QPushButton*>(QStringLiteral("reconcileLater"));
        later->setFocus();
        QTest::keyClick(later,Qt::Key_Space);
        QTRY_VERIFY(!dialog);
        QCOMPARE(db.queryInt("SELECT cleared FROM txn WHERE id=2"),1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM reconciliation"),0);
        QVERIFY(window.findChild<QLabel*>(QStringLiteral("bankBalanceCheck"))->text().contains(QStringLiteral("Matches the bank on")));
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTest::keyClick(focused(window.findChild<RegisterView*>()),Qt::Key_R,Qt::ControlModifier);
        dialog=window.findChild<QDialog*>(QStringLiteral("reconcileDialog"));
        QVERIFY(dialog);
        list=dialog->findChild<QTreeWidget*>(QStringLiteral("reconcileCandidates"));
        QCOMPARE(list->topLevelItem(0)->checkState(0),Qt::Checked);
        auto* edit = dialog->findChild<QPushButton*>(QStringLiteral("reconcileEdit"));
        QVERIFY(edit && edit->isEnabled());
        edit->setFocus();
        QTest::keyClick(edit,Qt::Key_Space);
        auto* registerView=window.findChild<RegisterView*>();
        auto* model=static_cast<RegisterModel*>(registerView->model());
        QCOMPARE(model->line(registerView->currentIndex().row()).txn,2);
        action->trigger();
        QVERIFY(QTest::qWaitForWindowActive(dialog));
        const auto historyBeforeCancel = db.queryInt("SELECT count(*) FROM change_log");
        list->setFocus();
        QTest::keyClick(list,Qt::Key_Space);
        QCOMPARE(list->currentItem()->checkState(0),Qt::Unchecked);
        QTest::keyClick(list,Qt::Key_Escape);
        QTRY_VERIFY(!dialog);
        QCOMPARE(db.queryInt("SELECT count(*) FROM change_log"),historyBeforeCancel);
        QCOMPARE(db.queryInt("SELECT cleared FROM txn WHERE id=2"),1);
        action->trigger();
        dialog=window.findChild<QDialog*>(QStringLiteral("reconcileDialog"));
        QVERIFY(dialog);
        list=dialog->findChild<QTreeWidget*>(QStringLiteral("reconcileCandidates"));
        QCOMPARE(list->topLevelItem(0)->checkState(0),Qt::Checked);
        ending=dialog->findChild<QLineEdit*>(QStringLiteral("statementEnding"));
        ending->setFocus();
        QTest::keyClicks(ending,QStringLiteral("8.50"));
        auto* finish=dialog->findChild<QPushButton*>(QStringLiteral("reconcileFinish"));
        QVERIFY(finish->isEnabled());
        finish->setFocus();
        QTest::keyClick(finish,Qt::Key_Space);
        QTRY_VERIFY(!dialog);
        QCOMPARE(db.queryInt("SELECT cleared FROM txn WHERE id=2"),2);
        QCOMPARE(db.queryInt("SELECT count(*) FROM reconciliation"),1);
        QCOMPARE(db.queryInt("SELECT count(*) FROM feed_item"),1);
        ledger.write([](auto& d){d.exec("UPDATE split SET amount=-200 WHERE id=2");});
        QVERIFY(window.openLedger(path));
        auto* warning=window.findChild<QLabel*>(QStringLiteral("statementWarning"));
        QVERIFY(warning->isVisible());
        QVERIFY(warning->text().contains(QStringLiteral("-0.50")));
        core::undo(ledger);
        QVERIFY(window.openLedger(path));
        QVERIFY(!warning->isVisible());
        QVERIFY2(unexpectedMessage.isEmpty(),qPrintable(unexpectedMessage));
    }

    void bankBalanceUsesRegister()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("RegisterBalance.hasten"));
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO account(id,name,kind) VALUES(1,'Everyday Card','credit_card');"
                    "INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','credential','2026-01-01T00:00:00Z');"
                    "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','A',1,'2025-01-01');"
                    "INSERT INTO feed_balance(provider,external_account_id,balance_date,balance) VALUES('p','A','2026-01-31',990);");
            db.exec("INSERT INTO txn(id,account_id,date,payee,cleared) VALUES(1,1,'2025-02-01','Opening',2);"
                    "INSERT INTO split(txn_id,seq,amount) VALUES(1,0,1100)");
            const std::vector<std::string> dates{
                "2025-03-01", "2025-04-01", "2025-05-01", "2025-06-01", "2025-07-01", "2025-08-01",
                "2025-09-01", "2025-10-01", "2025-11-01", "2025-12-01", "2026-01-01"};
            int id = 2;
            for (const auto& date : dates) {
                db.exec("INSERT INTO txn(id,account_id,date,payee,cleared) VALUES(" + std::to_string(id) +
                        ",1,'" + date + "','Card payment',0); INSERT INTO split(txn_id,seq,amount) VALUES(" +
                        std::to_string(id) + ",0,-10)");
                ++id;
            }
            db.exec("INSERT INTO txn(id,account_id,date,payee,cleared,void) VALUES(13,1,'2026-01-15','Voided',2,1);"
                    "INSERT INTO split(txn_id,seq,amount) VALUES(13,0,-990);"
                    "INSERT INTO txn(id,account_id,date,payee,cleared) VALUES(14,1,'2026-02-01','Future payment',0);"
                    "INSERT INTO split(txn_id,seq,amount) VALUES(14,0,-10)");
        }
        MainWindow window;
        window.show();
        QVERIFY(window.openLedger(path));
        auto* footer = window.findChild<QLabel*>(QStringLiteral("bankBalanceCheck"));
        QVERIFY(footer);
        const auto footerText = footer->text();
        QVERIFY(footerText.contains(QStringLiteral("Matches the bank on")));
        QVERIFY(footerText.contains(QStringLiteral("11 entries not yet cleared")));
        QVERIFY(window.close());
    }

    void downloadedPanel()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("Panel.hasten"));
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        ledger.write([](auto& d) {
            d.exec(R"(
              INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank');
              INSERT INTO txn(id,account_id,date,payee) VALUES(1,1,'2026-01-02','My entry');
              INSERT INTO split(txn_id,seq,amount) VALUES(1,0,-400);
              INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES(1,1,'p','a','2026-01-01',-300,'SQ *SHOP','raw'),
                (2,1,'p','b','2026-01-02',-400,'CAFE','raw');
              INSERT INTO rename_rule(pattern,match_kind,payee) VALUES('Shop','exact','My shop');
            )");
        }, core::Ledger::Mode::Bulk);
        MainWindow window;
        QString unexpected;
        bool picked = false, edited = false, acceptedDetails = false, amountWarningShown = false;
        bool acceptDateUsesPreference = false;
        QTimer poll;
        poll.callOnTimeout([&] {
            auto* box = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!box)
                return;
            if (picked || edited) {
                unexpected = QStringLiteral("A dialog did not close");
                box->reject();
                return;
            }
            if (auto* candidates = box->findChild<QListWidget*>(QStringLiteral("matchCandidates"))) {
                picked = candidates->count() == 1 && candidates->currentItem()->text().contains(QStringLiteral("My entry"));
                QTest::keyClick(candidates, Qt::Key_Return);
            } else if (auto* field = box->findChild<QLineEdit*>(QStringLiteral("acceptDownloadPayee"))) {
                acceptedDetails = field->text() == QStringLiteral("My shop");
                auto* amount = box->findChild<QLineEdit*>(QStringLiteral("acceptDownloadAmount"));
                auto* warning = box->findChild<QLabel*>(QStringLiteral("acceptDownloadAmountWarning"));
                auto* destination = box->findChild<QComboBox*>(QStringLiteral("acceptDownloadDestinationType"));
                auto* category = box->findChild<QComboBox*>(QStringLiteral("acceptDownloadCategory"));
                auto* transfer = box->findChild<QComboBox*>(QStringLiteral("acceptDownloadTransferAccount"));
                auto* day = box->findChild<DateEdit*>(QStringLiteral("acceptDownloadDate"));
                acceptDateUsesPreference = day && day->text() == QDate(2026, 1, 1).toString(DateEdit::format());
                if (amount && warning && destination && category && transfer) {
                    amount->setText(QStringLiteral("-4.50"));
                    amountWarningShown = warning->isVisible();
                }
                QTest::keyClick(field, Qt::Key_Return);
            } else if (auto* ruleField = box->findChild<QLineEdit*>(QStringLiteral("rulePayee"))) {
                edited = ruleField->text() == QStringLiteral("My shop");
                ruleField->selectAll();
                QTest::keyClicks(ruleField, QStringLiteral("Another shop"));
                QTest::keyClick(ruleField, Qt::Key_Return);
            } else {
                unexpected = box->windowTitle();
                box->reject();
            }
        });
        poll.start(10);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openLedger(path));
        auto* list = window.findChild<QTableWidget*>(QStringLiteral("downloads"));
        auto* table = window.findChild<RegisterView*>();
        auto* filter = window.findChild<QCheckBox*>(QStringLiteral("ignoredDownloads"));
        QVERIFY(list && list->isVisible() && filter && table);
        QCOMPARE(list->rowCount(), 2);
        QCOMPARE(list->item(0, 1)->text(), QStringLiteral("Shop"));
        QVERIFY(list->item(0, 1)->toolTip().contains(QStringLiteral("SQ *SHOP")));
        auto* search = window.findChild<QLineEdit*>(QStringLiteral("downloadFilter"));
        QVERIFY(search);
        search->setText(QStringLiteral("Cafe"));
        QCOMPARE(list->isRowHidden(0), true);
        QCOMPARE(list->isRowHidden(1), false);
        search->clear();
        list->setCurrentCell(1, 0);
        const auto selectedId = list->item(1, 0)->data(Qt::UserRole);
        window.findChild<DownloadPanel*>()->filterChanged();
        QCOMPARE(list->item(list->currentRow(), 0)->data(Qt::UserRole), selectedId);
        list->sortItems(0, Qt::DescendingOrder);
        const auto descendingId = list->item(0, 0)->data(Qt::UserRole);
        window.findChild<DownloadPanel*>()->filterChanged();
        QCOMPARE(list->horizontalHeader()->sortIndicatorOrder(), Qt::DescendingOrder);
        QCOMPARE(list->item(list->currentRow(), 0)->data(Qt::UserRole), descendingId);
        list->sortItems(0, Qt::AscendingOrder);
        list->setCurrentCell(0, 0);
        window.findChild<QAction*>(QStringLiteral("focusDownloads"))->trigger();
        QTRY_VERIFY(list->hasFocus());
        QTest::keyClick(list, Qt::Key_Tab);
        QTRY_VERIFY(window.findChild<QPushButton*>(QStringLiteral("acceptDownload"))->hasFocus());
        const auto press = [&](const char* name) {
            auto* button = window.findChild<QPushButton*>(QString::fromLatin1(name));
            QVERIFY(button && button->isEnabled());
            button->setFocus();
            QTest::keyClick(button, Qt::Key_Space);
        };
        press("ignoreDownload");
        QCOMPARE(list->rowCount(), 1);
        QTest::keyClick(filter, Qt::Key_Space);
        QCOMPARE(list->item(0, 1)->text(), QStringLiteral("Shop"));
        press("ignoreDownload"); // Restore
        QCOMPARE(list->rowCount(), 2);
        press("acceptDownload");
        QVERIFY(acceptedDetails);
        QVERIFY(amountWarningShown);
        QVERIFY(acceptDateUsesPreference);
        QCOMPARE(db.queryInt("SELECT count(*) FROM txn WHERE payee='My shop' AND cleared=1"), 1);
        QCOMPARE(list->rowCount(), 1);
        auto* model = static_cast<RegisterModel*>(table->model());
        QVERIFY(model->line(0).matched);
        window.findChild<QAction*>(QStringLiteral("undo"))->trigger();
        QTRY_COMPARE(list->rowCount(), 2);
        QCOMPARE(db.queryInt("SELECT count(*) FROM txn"), 1);
        list->setCurrentCell(1, 0);
        press("matchDownload");
        QVERIFY(picked);
        picked = false;
        QCOMPARE(db.queryInt("SELECT txn_id FROM feed_match"), 1);
        QCOMPARE(list->rowCount(), 1);
        QTest::keyClick(list, Qt::Key_Escape);
        table->setCurrentIndex(model->index(0, 0));
        QVERIFY(model->line(0).matched);
        window.findChild<QAction*>(QStringLiteral("unmatchDownload"))->trigger();
        QCOMPARE(list->rowCount(), 2);
        QVERIFY(!model->line(0).matched);
        window.findChild<QAction*>(QStringLiteral("editRenameRules"))->trigger();
        QVERIFY(edited);
        QCOMPARE(db.queryInt("SELECT count(*) FROM rename_rule WHERE payee='Another shop'"), 1);
        window.findChild<QPushButton*>(QStringLiteral("finishDownloadReview"))->click();
        QVERIFY(!window.findChild<DownloadPanel*>()->isVisible());
        window.findChild<QAction*>(QStringLiteral("focusDownloads"))->trigger();
        QVERIFY(window.findChild<DownloadPanel*>()->isVisible());
        QVERIFY2(unexpected.isEmpty(), qPrintable(unexpected));
    }

    // The notice about new accounts: in the status bar, after a download, until they are dealt with.
    void newAccountNotice()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("Notice.hasten"));
        core::createLedger(QFileInfo(path).filesystemAbsoluteFilePath());
        {
            core::Database db(path.toStdString());
            core::Ledger ledger(db);
            db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank')");
            db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES ('simplefin','simplefin','Hasten/SimpleFIN','2026-01-01T00:00:00Z');"
                    "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES ('simplefin','a',1,'2026-01-01');"
                    "INSERT INTO feed_sync(provider,last_download) VALUES ('simplefin',strftime('%Y-%m-%dT%H:%M:%SZ','now'))");
        }
        QString unexpected;
        QTimer watch;
        watch.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                unexpected = box->text();
                box->reject();
            }
        });
        watch.start(5);
        std::atomic<int> downloads = 0;
        MainWindow window;
        window.setFeedServices({[&](const core::FeedConnection& connection, core::Date, core::Date) {
                                    ++downloads;
                                    feedclient::FeedDownload result;
                                    result.batch = {connection.id,
                                                    {{"a", "Linked x1", {{"1", "2026-02-01", core::Money::fromCents(-5), "Cafe", "{}"}}, "Bank", {}, ""},
                                                     {"b", "Brand new x2", {}, "Bank", {}, ""}},
                                                    {}};
                                    return result;
                                },
                                [](const core::FeedConnection&, const std::string&) {}});
        window.show();
        auto* notice = window.findChild<QWidget*>(QStringLiteral("feedNotice"));
        auto* download = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        QVERIFY(notice && download);
        QVERIFY(!download->isEnabled()); // The sample accounts can't take a download
        QVERIFY(window.openLedger(path));
        QVERIFY(download->isEnabled() && !notice->isVisible());
        download->trigger();
        QTRY_VERIFY(notice->isVisible());
        QCOMPARE(downloads.load(), 1);
        auto* panel = window.findChild<QTableWidget*>(QStringLiteral("downloads"));
        QVERIFY(panel && panel->isVisible());
        QCOMPARE(panel->rowCount(), 1);
        QCOMPARE(panel->item(0, 1)->text(), QStringLiteral("Cafe"));
        QVERIFY2(window.findChild<QLabel*>(QStringLiteral("feedNoticeText"))->text().contains(QStringLiteral("1 new account")),
                 qPrintable(window.findChild<QLabel*>(QStringLiteral("feedNoticeText"))->text()));
        QVERIFY(!QApplication::activeModalWidget()); // A notice, not a box

        // Review opens Connections filtered to the one new account; ignoring it clears the notice.
        window.findChild<QPushButton*>(QStringLiteral("feedReview"))->click();
        QPointer<ConnectionsDialog> dialog;
        QTRY_VERIFY((dialog = window.findChild<ConnectionsDialog*>()));
        QVERIFY(!dialog->findChild<QComboBox*>(QStringLiteral("choice-a"))); // Linked ones aren't offered
        auto* combo = dialog->findChild<QComboBox*>(QStringLiteral("choice-b"));
        QVERIFY(combo);
        QTest::keyClick(combo, Qt::Key_Down); // Ignore
        QCOMPARE(combo->currentText(), QStringLiteral("Ignore this account"));
        dialog->findChild<QPushButton*>(QStringLiteral("saveConnectionAccounts"))->click();
        QVERIFY(dialog);
        QVERIFY(!notice->isVisible());
        // Another download doesn't bring it back.
        download->trigger();
        QTRY_COMPARE(downloads.load(), 2);
        QTRY_VERIFY(download->isEnabled());
        QVERIFY(!notice->isVisible());
        // Undo is one step and brings the notice back; redo takes it away again.
        window.findChild<QAction*>(QStringLiteral("undo"))->trigger();
        QVERIFY(notice->isVisible());
        window.findChild<QAction*>(QStringLiteral("redo"))->trigger();
        QVERIFY(!notice->isVisible());
        // A failed download says so and stores nothing.
        QVERIFY2(unexpected.isEmpty(), qPrintable(unexpected));
        watch.stop();
        window.setFeedServices({[](const core::FeedConnection&, core::Date, core::Date) -> feedclient::FeedDownload { throw core::FeedError("SimpleFIN couldn't be reached."); },
                                [](const core::FeedConnection&, const std::string&) {}});
        QString failure;
        QTimer failed;
        failed.callOnTimeout([&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                failure = box->text();
                box->accept();
            }
        });
        failed.start(5);
        download->trigger();
        QTRY_VERIFY(failure.contains(QStringLiteral("couldn't be reached")));
        dialog->reject();
        QTRY_VERIFY(dialog.isNull());
        QVERIFY(window.openLedger({}));
        core::Database check(path.toStdString(), core::Database::Mode::Inspect);
        QCOMPARE(check.queryInt("SELECT count(*) FROM feed_item"), 1); // Only the linked account's item
        QCOMPARE(check.queryInt("SELECT count(*) FROM feed_account_ignore"), 1);
    }

    // Online → Connections → Add: the secret goes to the credential store (a fake here) and the connection to
    // the ledger; Download Now reads it from there. The app's settings hold none of it.
    void connectToSimpleFin()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("Claim.hasten"));
        core::createLedger(QFileInfo(path).filesystemAbsoluteFilePath());
        std::string claimed, claimedAs, downloadedVia;
        std::vector<std::string> names;
        MainWindow window;
        window.setFeedServices({[&](const core::FeedConnection& connection, core::Date, core::Date) {
                                    downloadedVia = connection.id + "|" + connection.credentialName;
                                    return feedclient::FeedDownload{{}, {connection.id, {{"z", "Z x9999", {}, "Bank", {}, ""}}, {}}};
                                },
                                [&](const core::FeedConnection& connection, const std::string& token) {
                                    if (token == "bad")
                                        throw core::FeedError("That isn't a SimpleFIN setup token.");
                                    claimed = token;
                                    claimedAs = connection.credentialName;
                                    names.push_back(connection.credentialName);
                                }});
        window.show();
        QVERIFY(window.openLedger(path));
        QString failure;
        QStringList inputAnswers;
        QTimer failed;
        failed.callOnTimeout([&] {
            if (auto* input = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                if (!inputAnswers.isEmpty()) {
                    input->setTextValue(inputAnswers.takeFirst());
                    input->accept();
                }
            } else if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                failure = box->text();
                box->accept();
            }
        });
        failed.start(5);
        window.findChild<QAction*>(QStringLiteral("connections"))->trigger();
        auto* manager = window.findChild<ConnectionsDialog*>();
        QVERIFY(manager);
        auto* connect = manager->findChild<QPushButton*>(QStringLiteral("addConnection"));
        auto* download = window.findChild<QAction*>(QStringLiteral("downloadNow"));
        QVERIFY(connect && download);
        const auto rows = [&] {
            core::Database check(path.toStdString(), core::Database::Mode::Inspect);
            return check.queryInt("SELECT count(*) FROM feed_connection");
        };
        // Nothing to download through yet.
        download->trigger();
        QTRY_VERIFY(failure.contains(QStringLiteral("Add a connection first")));
        failure.clear();
        inputAnswers = {QStringLiteral("Travel"), QStringLiteral("bad")};
        connect->click();
        QTRY_VERIFY(failure.contains(QStringLiteral("setup token")));
        QVERIFY(claimed.empty());
        QCOMPARE(rows(), qint64(0));
        inputAnswers = {QStringLiteral("Everyday"), QStringLiteral("  good-token \n")};
        connect->click();
        QTRY_COMPARE(claimed, std::string("good-token"));
        QTRY_COMPARE(rows(), qint64(1));
        QTRY_VERIFY(!downloadedVia.empty()); // The claim goes on to download through the new connection
        QVERIFY(claimedAs.rfind("Hasten/SimpleFIN/simplefin:", 0) == 0);
        {
            core::Database check(path.toStdString(), core::Database::Mode::Inspect);
            const auto connection = core::latestFeedConnection(check);
            QVERIFY(connection && connection->id.rfind("simplefin:", 0) == 0);
            QCOMPARE(downloadedVia, connection->id + "|" + claimedAs);
        }
        QTRY_VERIFY(download->isEnabled());
        // A second claim gets a credential name of its own.
        inputAnswers = {QStringLiteral("Second connection"), QStringLiteral("again")};
        connect->click();
        QTRY_COMPARE(rows(), qint64(2));
        QCOMPARE(names.size(), std::size_t(2));
        QVERIFY(names[1].rfind("Hasten/SimpleFIN/simplefin:", 0) == 0);
        QTRY_VERIFY(download->isEnabled());
        QVERIFY(!QSettings().allKeys().filter(QStringLiteral("simplefin"), Qt::CaseInsensitive).size());
        manager->reject();
        QTRY_VERIFY(!window.findChild<ConnectionsDialog*>());
        QVERIFY(window.openLedger({}));
    }


private:
    QTemporaryDir settings_;
    QTimer recordAnyway_;
    bool answerWarnings_ = true;

    // The File menu as text: "|" for a separator, "✓" after a ticked item.
    static QStringList menuItems(MainWindow& window)
    {
        QStringList items;
        for (auto* action : fileMenu(window)->actions())
            if (action->isVisible())
                items << (action->isSeparator() ? QStringLiteral("|")
                                                : action->text() + (action->isChecked() ? QStringLiteral(" ✓") : QString{}));
        return items;
    }
    static QMenu* fileMenu(MainWindow& window)
    {
        for (auto* menu : window.menuBar()->findChildren<QMenu*>(Qt::FindDirectChildrenOnly))
            if (menu->title() == QStringLiteral("&File"))
                return menu;
        return nullptr;
    }
    // The n-th recent ledger in the File menu, counting from 0.
    static QAction* recent(MainWindow& window, int n)
    {
        int seen = 0;
        for (auto* action : fileMenu(window)->actions())
            if (action->data().isValid() && seen++ == n)
                return action;
        return nullptr;
    }
    // File → New, empty. Returns whether it was created and opened; when it
    // isn't, `refusal` must appear in the dialog's message.
    static bool create(MainWindow& window, const QString& name, const QString& folder, const QString& refusal = {})
    {
        window.findChild<QAction*>(QStringLiteral("newLedger"))->trigger();
        QPointer<NewLedgerDialog> dialog = window.findChild<NewLedgerDialog*>();
        if (!dialog)
            return false;
        dialog->findChild<QLineEdit*>(QStringLiteral("ledgerName"))->setText(name);
        dialog->findChild<QLineEdit*>(QStringLiteral("ledgerFolder"))->setText(QDir::toNativeSeparators(folder));
        dialog->findChild<QPushButton*>(QStringLiteral("runImport"))->click();
        if (!dialog)
            return true;
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (!dialog)
            return true;
        const auto message = dialog->findChild<QLabel*>(QStringLiteral("importStatus"))->text();
        const bool open = dialog->isVisible();
        dialog->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (!refusal.isEmpty() && !message.contains(refusal))
            qWarning("Unexpected message: %s", qPrintable(message));
        return !open;
    }
    // Aims a New Ledger dialog's Quicken start at `path`.
    static void place(NewLedgerDialog& dialog, const QString& path)
    {
        const QFileInfo info(path);
        dialog.findChild<QRadioButton*>(QStringLiteral("startQuicken"))->setChecked(true);
        dialog.findChild<QLineEdit*>(QStringLiteral("ledgerName"))->setText(info.completeBaseName());
        dialog.findChild<QLineEdit*>(QStringLiteral("ledgerFolder"))->setText(info.absolutePath());
    }
};

QTEST_MAIN(ShellTest)
#include "shell_test.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
#include "mainwindow.h"
#include "core/ledger.h"
#include <QAction>
#include <QDockWidget>
#include <QLabel>
#include <QSettings>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

class ShellTest : public QObject {
    Q_OBJECT
private slots:
    void transfersAndDocking()
    {
        QTemporaryDir settings;
        QVERIFY(settings.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("ShellTest"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto* dock = window.findChild<QDockWidget*>();
        auto* accounts = window.findChild<QTreeWidget*>();
        auto* table = window.findChild<QTableView*>();
        QVERIFY(dock && accounts && table);
        QCOMPARE(window.dockWidgetArea(dock), Qt::LeftDockWidgetArea);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Checking"));
        QCOMPARE(table->model()->rowCount(), 7);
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
        auto* title = window.findChild<QLabel*>();
        table->setCurrentIndex(table->model()->index(6, 0));
        QTest::keyClick(table, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(title->text(), QStringLiteral("Old savings (closed)"));
        QCOMPARE(table->currentIndex().siblingAtColumn(2).data().toString(), QStringLiteral("[Checking]"));
        QVERIFY(accounts->selectedItems().isEmpty());
        QTest::keyClick(table, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(table->currentIndex().row(), 6);
        QTest::keyClick(table, Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(title->text(), QStringLiteral("Old savings (closed)"));
        QTest::keyClick(table, Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Checking"));
        for (int row : {4, 5}) {
            table->setCurrentIndex(table->model()->index(row, 0));
            QTest::keyClick(table, Qt::Key_X, Qt::ControlModifier);
            QCOMPARE(accounts->currentItem()->text(0), row == 4 ? QStringLiteral("Savings") : QStringLiteral("Brokerage"));
            QCOMPARE(table->currentIndex().siblingAtColumn(2).data().toString(), QStringLiteral("[Checking]"));
            QTest::keyClick(table, Qt::Key_Left, Qt::AltModifier);
            QCOMPARE(table->currentIndex().row(), row);
        }
        QTest::keyClick(table, Qt::Key_Right, Qt::AltModifier);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Brokerage"));
        QTest::keyClick(table, Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(table->currentIndex().row(), 5);
        QTest::keyClick(table, Qt::Key_A, Qt::ControlModifier);
        QVERIFY(accounts->hasFocus());
        QTest::keyClick(accounts, Qt::Key_Down);
        QTest::keyClick(accounts, Qt::Key_Return);
        QCOMPARE(table->model()->rowCount(), 2);
        QVERIFY(table->hasFocus());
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
        QCOMPARE(table->model()->rowCount(), 1);
        QCOMPARE(table->model()->index(0, 2).data().toString(), QStringLiteral("StkSplit"));
        QVERIFY(table->model()->index(0, 4).data().toString().isEmpty());
        window.addDockWidget(Qt::RightDockWidgetArea, dock);
        window.close();
        MainWindow reopened;
        QCOMPARE(reopened.dockWidgetArea(reopened.findChild<QDockWidget*>()), Qt::RightDockWidgetArea);
    }
};

QTEST_MAIN(ShellTest)
#include "shell_test.moc"

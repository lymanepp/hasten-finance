// SPDX-License-Identifier: GPL-3.0-or-later
#include "mainwindow.h"
#include "core/ledger.h"

#include <functional>
#include <QAction>
#include <QApplication>
#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QSettings>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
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
        auto* title = window.findChild<QLabel*>(QStringLiteral("registerTitle"));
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

        // Find: as you type, then next and previous with wrapping; amounts ignore commas.
        auto* findText = window.findChild<QLineEdit*>();
        auto* findStatus = window.findChild<QLabel*>(QStringLiteral("findStatus"));
        QVERIFY(findText && findStatus);
        table->setCurrentIndex(table->model()->index(0, 0));
        QTest::keyClick(table, Qt::Key_F, Qt::ControlModifier);
        QVERIFY(findText->isVisible() && findText->hasFocus());
        QTest::keyClicks(findText, QStringLiteral("ALLOCATION"));
        QCOMPARE(table->currentIndex().row(), 4);
        QCOMPARE(findStatus->text(), QStringLiteral("1 of 2"));
        QTest::keyClick(findText, Qt::Key_Return);
        QCOMPARE(table->currentIndex().row(), 5);
        QTest::keyClick(findText, Qt::Key_Return);
        QCOMPARE(table->currentIndex().row(), 4);
        QTest::keyClick(findText, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(table->currentIndex().row(), 5);
        QTest::keyClick(findText, Qt::Key_F3);
        QCOMPARE(table->currentIndex().row(), 4);
        findText->clear();
        QTest::keyClicks(findText, QStringLiteral("3,200"));
        QCOMPARE(table->currentIndex().row(), 0);
        findText->clear();
        QTest::keyClicks(findText, QStringLiteral("no such thing"));
        QCOMPARE(findStatus->text(), QStringLiteral("No matches"));
        QTest::keyClick(findText, Qt::Key_Escape);
        QVERIFY(!findText->isVisible() && table->hasFocus());

        // Go to Date: the date field starts at the selected line's date, and the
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
            QTest::keyClick(table, Qt::Key_G, Qt::ControlModifier);
        };
        QString shown;
        table->setCurrentIndex(table->model()->index(1, 0));
        goToDate([&](QLineEdit* edit) {
            shown = edit->text();
            edit->setText(QStringLiteral("2026-01-07"));
        });
        QCOMPARE(shown, QStringLiteral("2026-01-04"));
        QCOMPARE(table->currentIndex().row(), 3);
        goToDate([&](QLineEdit* edit) {
            QTest::keyClick(edit, Qt::Key_Plus);
            QTest::keyClick(edit, Qt::Key_Plus);
            shown = edit->text();
            QTest::keyClick(edit, Qt::Key_T);
        });
        QCOMPARE(shown, QStringLiteral("2026-01-12"));
        QCOMPARE(table->currentIndex().row(), 6);
        goToDate([&](QLineEdit* edit) {
            QTest::keyClick(edit, Qt::Key_M);
            shown = edit->text();
        });
        QCOMPARE(shown, QStringLiteral("2026-01-01")); // From the selected line's date, Jan 20.
        QCOMPARE(table->currentIndex().row(), 0);
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        for (int back = 0; back < 3; ++back)
            QTest::keyClick(table, Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(table->currentIndex().row(), 1);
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

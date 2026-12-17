// SPDX-License-Identifier: GPL-3.0-or-later
#include "dateedit.h"
#include "importdialog.h"
#include "mainwindow.h"
#include "core/ledger.h"
#include "core/schema.h"

#include <functional>
#include <QAction>
#include <QApplication>
#include <QDate>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QStatusBar>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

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

    // File: New, Open, Import and Exit, in that order. New makes an empty
    // ledger and opens it, and refuses a file that is already there.
    void fileMenu()
    {
        MainWindow window;
        window.show();
        QMenu* file = nullptr;
        for (auto* menu : window.menuBar()->findChildren<QMenu*>(Qt::FindDirectChildrenOnly))
            if (menu->title() == QStringLiteral("&File"))
                file = menu;
        QVERIFY(file);
        QStringList items;
        for (auto* action : file->actions())
            items << (action->isSeparator() ? QStringLiteral("|") : action->text());
        QCOMPARE(items, (QStringList{"&New…", "&Open…", "|", "&Import…", "|", "E&xit"}));
        QCOMPARE(window.findChild<QAction*>(QStringLiteral("newLedger"))->shortcut(), QKeySequence(QKeySequence::New));
        QCOMPARE(window.findChild<QAction*>(QStringLiteral("openLedger"))->shortcut(), QKeySequence(QKeySequence::Open));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("Fresh start.hasten"));
        QVERIFY(window.newLedger(path));
        QVERIFY(QFile::exists(path));
        QVERIFY(window.windowTitle().contains(QStringLiteral("Fresh start.hasten")));
        QCOMPARE(window.findChild<QTableView*>()->model()->rowCount(), 0);
        QCOMPARE(window.findChild<QTreeWidget*>()->topLevelItemCount(), 0);
        QCOMPARE(window.findChild<QLabel*>(QStringLiteral("registerTitle"))->text(), QStringLiteral("No accounts yet"));
        {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            QCOMPARE(db.queryInt("PRAGMA user_version"), static_cast<std::int64_t>(core::kSchemaVersion));
            QCOMPARE(db.queryInt("SELECT count(*) FROM account"), 0);
        }

        // A second New at the same name is refused with a warning, and the
        // file is left as it was.
        QFile mine(dir.filePath(QStringLiteral("mine.hasten")));
        QVERIFY(mine.open(QIODevice::WriteOnly));
        mine.write("not a ledger");
        mine.close();
        QString warning;
        QTimer::singleShot(0, [&warning] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                warning = box->text();
                box->accept();
            }
        });
        QVERIFY(!window.newLedger(mine.fileName()));
        QVERIFY2(warning.contains(QStringLiteral("already exists")), qPrintable(warning));
        QVERIFY(mine.open(QIODevice::ReadOnly));
        QCOMPARE(mine.readAll(), QByteArray("not a ledger"));
        QVERIFY(window.windowTitle().contains(QStringLiteral("Fresh start.hasten")));
        QVERIFY(QDir(dir.path()).entryList({QStringLiteral(".hasten-*")}, QDir::Dirs | QDir::Hidden).isEmpty());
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
        auto* action = window.findChild<QAction*>(QStringLiteral("importQuicken"));
        QVERIFY(action);
        action->trigger();
        QPointer<ImportDialog> dialog = window.findChild<ImportDialog*>();
        QVERIFY(dialog && dialog->isModal());
        dialog->findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
        dialog->findChild<QLineEdit*>(QStringLiteral("ledgerPath"))->setText(destination);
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
        auto* table = window.findChild<QTableView*>();
        QCOMPARE(table->model()->rowCount(), 1);
        QCOMPARE(table->model()->index(0, 4).data().toString(), QStringLiteral("12.34"));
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
            ImportDialog dialog(&window);
            dialog.show();
            auto* run = dialog.findChild<QPushButton*>(QStringLiteral("runImport"));
            auto* save = dialog.findChild<QPushButton*>(QStringLiteral("saveImport"));
            auto* status = dialog.findChild<QLabel*>(QStringLiteral("importStatus"));
            auto* report = dialog.findChild<QLineEdit*>(QStringLiteral("balanceReport"));
            dialog.findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
            dialog.findChild<QLineEdit*>(QStringLiteral("ledgerPath"))->setText(destination);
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
            ImportDialog dialog(&window);
            dialog.show();
            dialog.findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
            dialog.findChild<QLineEdit*>(QStringLiteral("ledgerPath"))->setText(destination);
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
            ImportDialog dialog(&window);
            dialog.show();
            auto* run = dialog.findChild<QPushButton*>(QStringLiteral("runImport"));
            auto* status = dialog.findChild<QLabel*>(QStringLiteral("importStatus"));
            dialog.findChild<QLineEdit*>(QStringLiteral("qifSource"))->setText(source);
            dialog.findChild<QLineEdit*>(QStringLiteral("ledgerPath"))->setText(destination);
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
        auto* table = window.findChild<QTableView*>();
        QVERIFY(dock && accounts && table);
        QCOMPARE(window.dockWidgetArea(dock), Qt::LeftDockWidgetArea);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Checking"));
        // One row per transaction; the two-line allocation is one "--Split--" row.
        QCOMPARE(table->model()->rowCount(), 6);
        QCOMPARE(table->model()->index(4, 2).data().toString(), QStringLiteral("--Split--"));
        QCOMPARE(table->model()->index(4, 4).data().toString(), QStringLiteral("-400.00"));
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
        QTest::keyClick(table, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(title->text(), QStringLiteral("Old savings (closed)"));
        QCOMPARE(table->currentIndex().siblingAtColumn(2).data().toString(), QStringLiteral("[Checking]"));
        QVERIFY(accounts->selectedItems().isEmpty());
        QTest::keyClick(table, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(title->text(), QStringLiteral("Checking"));
        QCOMPARE(table->currentIndex().row(), 5);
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
        QVERIFY(!findText->isVisible() && table->hasFocus());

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
            QTest::keyClick(table, Qt::Key_G, Qt::ControlModifier);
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
            QTest::keyClick(table, Qt::Key_Left, Qt::AltModifier);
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

        // The Split window lists the lines and the total; Escape closes it.
        table->setCurrentIndex(table->model()->index(4, 0));
        int lines = 0;
        QString total;
        inDialog([&](QWidget* dialog) {
            auto* split = dialog->findChild<QTableWidget*>();
            lines = split->rowCount();
            total = dialog->findChild<QLabel*>()->text();
            QTest::keyClick(split, Qt::Key_Escape);
        }, [&] { QTest::keyClick(table, Qt::Key_S, Qt::ControlModifier); });
        QCOMPARE(lines, 2);
        QCOMPARE(total, QStringLiteral("Total: -400.00"));
        QCOMPARE(table->currentIndex().row(), 4);

        // Ctrl+X on a split with two transfers opens the Split window to choose one.
        for (int line : {0, 1}) {
            inDialog([line](QWidget* dialog) {
                auto* split = dialog->findChild<QTableWidget*>();
                QCOMPARE(split->currentRow(), 0);
                if (line == 1)
                    QTest::keyClick(split, Qt::Key_Down);
                QTest::keyClick(split, Qt::Key_Return);
            }, [&] { QTest::keyClick(table, Qt::Key_X, Qt::ControlModifier); });
            QCOMPARE(accounts->currentItem()->text(0), line == 0 ? QStringLiteral("Savings") : QStringLiteral("Brokerage"));
            QCOMPARE(table->currentIndex().siblingAtColumn(2).data().toString(), QStringLiteral("[Checking]"));
            QTest::keyClick(table, Qt::Key_Left, Qt::AltModifier);
            QCOMPARE(table->currentIndex().row(), 4);
        }
        QTest::keyClick(table, Qt::Key_Right, Qt::AltModifier);
        QCOMPARE(accounts->currentItem()->text(0), QStringLiteral("Brokerage"));
        // From the other side, the jump lands on the split and says which line.
        QTest::keyClick(table, Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(table->currentIndex().row(), 4);
        QVERIFY(window.statusBar()->currentMessage().startsWith(QStringLiteral("Line 2 of 2 in this split: [Brokerage]")));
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

private:
    QTemporaryDir settings_;
};

QTEST_MAIN(ShellTest)
#include "shell_test.moc"

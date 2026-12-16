// SPDX-License-Identifier: GPL-3.0-or-later
// Register prototype for check 4. Opens a made-up 7,600-transaction account.
// With --smoke-test it checks the balances and an edit, prints timings, and exits.
// --light and --dark override the system color scheme.
#include "dateedit.h"
#include "registermodel.h"
#include "registerwindow.h"
#include "sampledata.h"
#include "theme.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTimer>

#include <cstdio>

using namespace Qt::StringLiterals;

namespace {

std::int64_t databaseTotal(const QSqlDatabase& db)
{
    QSqlQuery query(u"SELECT coalesce(sum(amount), 0) FROM split"_s, db);
    return query.next() ? query.value(0).toLongLong() : -1;
}

std::int64_t lastBalance(const RegisterModel& model)
{
    return model.index(model.rowCount() - 1, RegisterModel::Balance)
        .data(RegisterModel::CentsRole)
        .toLongLong();
}

int failures = 0;

void expect(bool ok, const char* what)
{
    std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        ++failures;
}

void runChecks(RegisterModel& model, const QSqlDatabase& db)
{
    expect(model.rowCount() == sample::kTransactionCount, "all transactions loaded");
    expect(lastBalance(model) == databaseTotal(db), "running balance matches the database");

    const int row = model.rowCount() - 1;
    QElapsedTimer timer;
    timer.start();
    const bool edited = model.setData(model.index(row, RegisterModel::Payment), u"1,234.56"_s);
    std::printf("Save an edit and update balances: %.2f ms (budget 50)\n", static_cast<double>(timer.nsecsElapsed()) / 1e6);
    expect(edited && model.index(row, RegisterModel::Payment).data().toString() == u"1,234.56",
           "payment edit saved");
    expect(lastBalance(model) == databaseTotal(db), "balance follows the edit");

    expect(model.setSplits(row, {{u"Groceries"_s, {}, -100000}, {u"Household"_s, {}, -23456}}),
           "splits saved");
    expect(model.index(row, RegisterModel::Category).data(RegisterModel::SplitCountRole).toInt() == 2
               && lastBalance(model) == databaseTotal(db),
           "split total kept the balance");
    expect(!model.setData(model.index(row, RegisterModel::Payment), u"5.00"_s),
           "split amount can't be edited inline");
    expect(!model.setData(model.index(0, RegisterModel::Payment), u"12.345"_s),
           "three decimal places refused");
}

void press(QWidget& widget, Qt::Key key, const QString& text)
{
    QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier, text);
    QCoreApplication::sendEvent(&widget, &event);
}

void runDateChecks()
{
    DateEdit edit;
    edit.setDate(QDate(2024, 3, 15));
    press(edit, Qt::Key_M, u"m"_s);
    expect(edit.date() == QDate(2024, 3, 1), "date key m: first of the month");
    press(edit, Qt::Key_M, u"m"_s);
    expect(edit.date() == QDate(2024, 2, 1), "date key m again: month before");
    press(edit, Qt::Key_Minus, u"-"_s);
    expect(edit.date() == QDate(2024, 1, 31), "date key -: previous day");
    press(edit, Qt::Key_BracketRight, u"]"_s);
    expect(edit.date() == QDate(2024, 2, 29), "date key ]: next month, clamped");
    press(edit, Qt::Key_X, u"x"_s);
    expect(edit.date() == QDate(2024, 2, 29), "other letters ignored");
    edit.setText(u"5"_s);
    expect(edit.date() == QDate(2024, 2, 5), "typed day uses the month being edited");
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication application(argc, argv);
    QApplication::setApplicationName(u"Register prototype"_s);
    const QStringList args = QApplication::arguments();
    const bool smokeTest = args.contains(u"--smoke-test"_s);
    theme::apply(args.contains(u"--dark"_s)    ? theme::Mode::Dark
                 : args.contains(u"--light"_s) ? theme::Mode::Light
                                               : theme::Mode::System);

    QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s);
    db.setDatabaseName(u":memory:"_s);
    if (!db.open()) {
        std::fprintf(stderr, "Could not open SQLite\n");
        return 1;
    }

    QElapsedTimer timer;
    timer.start();
    if (!sample::generate(db))
        return 1;
    const double generateMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;

    RegisterModel model(db);
    timer.restart();
    if (!model.load())
        return 1;
    const double loadMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;

    RegisterWindow window(&model);
    window.resize(1280, 780);
    window.setStatus(QObject::tr("%L1 transactions, loaded with balances in %2 ms")
                         .arg(model.rowCount())
                         .arg(loadMs, 0, 'f', 1));
    window.show();
    window.showNewest();

    // --screenshot=file.png saves a picture of the window and exits.
    for (const QString& arg : args) {
        if (arg.startsWith(u"--screenshot="_s)) {
            QTimer::singleShot(200, &window, [&window, arg] {
                window.grab().save(arg.section(u'=', 1));
                QCoreApplication::quit();
            });
        }
    }

    if (smokeTest) {
        std::printf("Generate data: %.1f ms\nLoad register with balances: %.1f ms (budget 100)\n",
                    generateMs, loadMs);
        runChecks(model, db);
        runDateChecks();
        std::printf("Final balance: %s\n", qPrintable(RegisterModel::formatCents(lastBalance(model))));
        QTimer::singleShot(0, &application, &QCoreApplication::quit);
        QApplication::exec();
        return failures == 0 ? 0 : 1;
    }
    return QApplication::exec();
}

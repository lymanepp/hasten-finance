// SPDX-License-Identifier: GPL-3.0-or-later
#include "reconciledialog.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QTreeWidget>
#include <iostream>

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    core::Database db(":memory:");
    core::Ledger ledger(db);
    ledger.write([](auto& d) {
        d.exec(R"(
            INSERT INTO account(id,name,kind) VALUES(1,'Home','bank');
            WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<7600)
            INSERT INTO txn(id,account_id,date,payee)
                SELECT x,1,date('2026-01-01','-'||(x%30)||' days'),'Store '||(x%97) FROM n;
            INSERT INTO split(txn_id,seq,amount) SELECT id,0,-(id%1200+1) FROM txn;
        )");
    },core::Ledger::Mode::Bulk);
    QWidget page;
    page.show();
    app.processEvents();
    QElapsedTimer timer;
    timer.start();
    ReconcileDialog dialog(ledger,1,&page,[]{return true;},[](qint64){},[]{});
    dialog.show();
    app.processEvents();
    const auto elapsed=timer.elapsed();
    std::cout << "Reconcile window (7600 candidates): " << elapsed << " ms\n";
    return elapsed>=100 || dialog.findChild<QTreeWidget*>()->topLevelItemCount()!=7600;
}

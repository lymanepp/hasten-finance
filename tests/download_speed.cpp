// SPDX-License-Identifier: GPL-3.0-or-later
#include "downloadpanel.h"
#include "core/ledger.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QTableWidget>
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
            INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw)
                SELECT 1,'p',id,date,-(id%1200+1),payee,'raw' FROM txn WHERE id<=200;
        )");
    }, core::Ledger::Mode::Bulk);
    QWidget page;
    page.resize(960, 240);
    page.show();
    app.processEvents();
    QElapsedTimer timer;
    timer.start();
    DownloadPanel panel(&page);
    panel.resize(page.size());
    panel.reload(db, 1);
    app.processEvents();
    const auto ms = timer.elapsed();
    std::cout << "Downloaded panel (7600 transactions, 200 items): " << ms << " ms\n";
    return ms >= 100 || panel.findChild<QTableWidget*>()->rowCount() != 200;
}

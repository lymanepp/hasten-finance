// SPDX-License-Identifier: GPL-3.0-or-later
#include "downloadpanel.h"
#include "core/ledger.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QTableWidget>
#include <iostream>
#include <string_view>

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
    const bool tied = argc > 1 && std::string_view(argv[1]) == "--tied";
    if (tied) {
        ledger.write([](auto& d) {
            d.exec("UPDATE txn SET date='2026-01-01', payee='Store';"
                   "UPDATE split SET amount=CASE WHEN txn_id<=150 THEN -100 ELSE -txn_id-1000 END;"
                   "UPDATE feed_item SET posted='2026-01-01', description='Store', "
                   "amount=CASE WHEN id<=150 THEN -100 ELSE -id-1000 END");
        }, core::Ledger::Mode::Bulk);
    }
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

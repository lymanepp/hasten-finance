// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/reconcile.h"
#include "core/history.h"
#include "core/validate.h"
#include "core/qif_import.h"
#include "core/sha256.h"
#include <iostream>
#include <stdexcept>

namespace {
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error("Failed: " #expr); } while (false)
template<class F> void refused(F action)
{
    try { action(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error("Unexpectedly allowed an invalid change");
}

struct Fixture {
    core::Database db{":memory:"};
    core::Ledger ledger{db};
    Fixture()
    {
        ledger.write([](auto& d){
            d.exec(R"(
                INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank'),(2,'Savings','bank');
                INSERT INTO txn(id,account_id,date,payee,cleared,void) VALUES
                (1,1,'2026-01-01','Imported',2,0),(2,1,'2026-01-02','Market',1,0),
                (3,1,'2026-02-01','Transfer',0,0),(4,2,'2026-02-01','Transfer',0,0),
                (5,1,'2026-01-03','Void',2,1);
                INSERT INTO split(id,txn_id,seq,amount,transfer_account_id,partner_id) VALUES
                (1,1,0,1000,NULL,NULL),(2,2,0,-100,NULL,NULL),(3,2,1,-50,NULL,NULL),
                (4,3,0,-200,2,5),(5,4,0,200,1,4),(6,5,0,999,NULL,NULL);
            )");
        },core::Ledger::Mode::Bulk);
    }
    auto count(const char* sql){return db.queryInt(sql);}
};

void imported()
{
    const std::string qif="!Account\nNChecking\nTBank\n^\n!Type:Bank\nD1/1'26\nT10.00\nCX\nPOpening Balance\nL[Checking]\n^\n";
    core::Database db(":memory:");
    core::Ledger ledger(db);
    core::importQif(ledger,core::qif::parse(qif),"fixture.qif",core::sha256Hex(qif));
    const auto account=db.queryInt("SELECT id FROM account WHERE name='Checking'");
    CHECK(core::openReconcile(db,account).opening==1000);
    CHECK(!core::unbalancedStatement(db,account));
}
void statement()
{
    Fixture f;
    const auto open=core::openReconcile(f.db,1);
    CHECK(open.opening==1000);
    CHECK(open.candidates.size()==2 && open.candidates[0].cleared && !open.candidates[1].cleared);
    CHECK(open.candidates[0].amount==-150 && open.candidates[1].date=="2026-02-01");
    CHECK(!core::unbalancedStatement(f.db,1));
    CHECK(f.count("SELECT count(*) FROM change_log")==0); // Opening and Cancel.
    refused([&]{core::finish(f.ledger,1,"2026-01-31",700,{2,3});});
    CHECK(f.count("SELECT cleared FROM txn WHERE id=3")==0);
    refused([&]{core::finish(f.ledger,1,"2026-01-31",650,{2,3,5});});
    core::finish(f.ledger,1,"2026-01-31",650,{2,3});
    CHECK(core::reconciledBalance(f.db,1)==650);
    CHECK(f.count("SELECT cleared FROM txn WHERE id=4")==0);
    CHECK(f.count("SELECT count(*) FROM reconciliation")==1);
    CHECK(!core::unbalancedStatement(f.db,1));
    CHECK(core::openReconcile(f.db,1).date=="2026-02-28");
    core::undo(f.ledger);
    CHECK(core::reconciledBalance(f.db,1)==1000 && f.count("SELECT count(*) FROM reconciliation")==0);
    core::redo(f.ledger);
    CHECK(core::reconciledBalance(f.db,1)==650);
    refused([&]{core::finish(f.ledger,1,"2026-01-31",700,{},true,49);});
    core::finish(f.ledger,1,"2026-01-31",700,{},true,50);
    CHECK(f.count("SELECT count(*) FROM reconciliation")==2);
    CHECK(f.count("SELECT count(*) FROM txn t JOIN split s ON s.txn_id=t.id WHERE payee='Balance Adjustment' AND cleared=2 AND amount=50 AND category_id IS NULL")==1);
    CHECK(!core::unbalancedStatement(f.db,1));
    core::undo(f.ledger);
    CHECK(core::reconciledBalance(f.db,1)==650 && f.count("SELECT count(*) FROM reconciliation")==1);
    core::redo(f.ledger);
    CHECK(core::reconciledBalance(f.db,1)==700);
    f.ledger.write([](auto& d){d.exec("UPDATE split SET amount=-120 WHERE id=2");});
    auto warning=core::unbalancedStatement(f.db,1);
    CHECK(warning && warning->difference==-20 && !warning->changes.empty());
    CHECK(warning->changes.front().find("Market")!=std::string::npos);
    CHECK(!core::validate::rulesHold(f.ledger).passed);
    f.ledger.write([](auto& d){d.exec("UPDATE split SET amount=-130 WHERE id=2");});
    CHECK(core::unbalancedStatement(f.db,1)->changes.size()==2);
    core::undo(f.ledger);
    core::undo(f.ledger);
    CHECK(!core::unbalancedStatement(f.db,1));
    core::undo(f.ledger);
    CHECK(core::reconciledBalance(f.db,1)==650);
    core::redo(f.ledger);
    core::redo(f.ledger);
    CHECK(core::unbalancedStatement(f.db,1).has_value());
}

void outsideEdit()
{
    Fixture f;
    core::finish(f.ledger,1,"2026-01-31",850,{2});
    f.ledger.write([](auto& d){d.exec("UPDATE split SET amount=-200 WHERE id=2");},core::Ledger::Mode::Bulk);
    CHECK(core::unbalancedStatement(f.db,1)->difference==-100);
    core::undo(f.ledger);
    CHECK(f.count("SELECT amount FROM split WHERE id=2")==-200);
    CHECK(!core::unbalancedStatement(f.db,1));
    core::redo(f.ledger);
    CHECK(core::unbalancedStatement(f.db,1)->difference==-100);
    f.ledger.write([](auto& d){d.exec("UPDATE txn SET memo='Outside edit' WHERE id=2");},core::Ledger::Mode::Bulk);
    refused([&]{core::undo(f.ledger);});
    CHECK(f.count("SELECT cleared FROM txn WHERE id=2")==2);
}

void laterAndDownload()
{
    Fixture f;
    CHECK(core::openReconcile(f.db,1).candidates.size()==2);
    f.ledger.write([](auto& d){
        d.exec("INSERT INTO feed_link VALUES('p','a',1,'2026-01-02');"
               "INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw) "
               "VALUES(1,'p','x','2026-01-04',-10,'Download','raw');"
               "INSERT INTO feed_balance VALUES('p','a','2026-01-31',850)");
    },core::Ledger::Mode::Bulk);
    CHECK(core::offeredBalance(f.db,1,"2026-01-31")==850);
    auto checks=core::bankBalanceChecks(f.db,1);
    CHECK(checks.size()==1 && checks[0].bank==checks[0].cleared);
    f.db.exec("UPDATE feed_balance SET balance=840");
    checks=core::bankBalanceChecks(f.db,1);
    CHECK(checks[0].pending.size()==1 && checks[0].unmatched.size()==1);
    f.db.exec("INSERT INTO feed_ignore VALUES(1)");
    checks=core::bankBalanceChecks(f.db,1);
    CHECK(checks[0].pending.empty() && checks[0].unmatched.size()==1);
    f.db.exec("DELETE FROM feed_ignore; INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) "
              "VALUES(2,1,'p','matched','2026-01-02',-150,'Market','raw'); INSERT INTO feed_match VALUES(2,2)");
    checks=core::bankBalanceChecks(f.db,1);
    CHECK(checks[0].pending.size()==1 && checks[0].unmatched.empty());
    core::finishLater(f.ledger,1,{2,3});
    CHECK(core::openReconcile(f.db,1).candidates[1].cleared);
    CHECK(f.count("SELECT count(*) FROM reconciliation")==0);
    core::undo(f.ledger);
    CHECK(!core::openReconcile(f.db,1).candidates[1].cleared);
    core::redo(f.ledger);
    CHECK(core::openReconcile(f.db,1).candidates[1].cleared);
    core::finish(f.ledger,1,"2026-01-31",650,{2,3});
    CHECK(f.count("SELECT count(*) FROM feed_item")==2);
    f.ledger.write([](auto& d){d.exec("DELETE FROM txn WHERE id=2");},core::Ledger::Mode::Bulk);
    CHECK(core::unbalancedStatement(f.db,1)->difference==150);
    CHECK(!core::unbalancedStatement(f.db,1)->changes.empty());
    refused([&]{core::undo(f.ledger);});
    CHECK(f.count("SELECT count(*) FROM reconciliation")==1);
}
}
int main()
{
    try {imported(); statement(); outsideEdit(); laterAndDownload();}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/download.h"
#include "core/entry.h"
#include "core/history.h"
#include "core/matcher.h"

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
        db.exec(R"(
            INSERT INTO account(id,name,kind) VALUES(1,'Home','bank'),(2,'Other','bank');
            INSERT INTO category(id,name,kind) VALUES(1,'Food','expense'),(2,'Books','expense');
            INSERT INTO memorized_payee(id,payee) VALUES(1,'Shopmart.com');
            INSERT INTO memorized_line(memorized_id,seq,category_id) VALUES(1,0,1);
            INSERT INTO feed_link VALUES('p','A',1,'2025-01-01');
            INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES
              (1,1,'p','a','2026-01-02',-300,'SQ *SHOPMART.COM','raw'),
              (2,1,'p','b','2026-01-02',-400,'SHOPMART MKTPL','raw'),
              (3,1,'p','c','2026-01-02',-500,'BAKERY','raw'),
              (4,1,'p','d','2026-01-02',-600,'GARDEN','raw');
        )");
    }
    auto count(const char* sql) { return db.queryInt(sql); }
    void undo() { core::undo(ledger); }
    void redo() { core::redo(ledger); }
};

void accepting()
{
    Fixture f;
    f.db.exec("DELETE FROM feed_link");
    const auto txn = core::accept(f.ledger, 1);
    CHECK(f.count("SELECT count(*) FROM txn JOIN split ON txn.id=txn_id WHERE account_id=1 AND cleared=1 "
                  "AND date='2026-01-02' AND payee='Shopmart.com' AND category_id=1 AND amount=-300")==1);
    refused([&]{core::accept(f.ledger, 1);});
    refused([&]{core::ignore(f.ledger, 1);});
    f.undo();
    CHECK(!f.count("SELECT count(*) FROM txn") && !f.count("SELECT count(*) FROM feed_match"));
    f.redo();
    CHECK(f.count("SELECT accepted FROM feed_match_state")==1);
    core::Entry e;
    e.id = txn;
    e.account = 1;
    e.payee = "Shopmart";
    e.date = "2026-01-02";
    core::saveEntry(f.ledger, e);
    CHECK(core::renameDownload(f.db,"SHOPMART MKTPL").payee=="Shopmart");
    f.undo();
    CHECK(core::loadRenameRules(f.db).empty());
    f.redo();
    e.payee = "My Shop";
    core::saveEntry(f.ledger, e);
    CHECK(core::loadRenameRules(f.db).size()==1 && core::renameDownload(f.db,"SHOPMART MKTPL").payee=="My Shop");
    const auto id = f.count("SELECT id FROM rename_rule");
    core::editRule(f.ledger,id,{"Shopmart Mktpl",true,"Shopmart.com",2});
    f.undo();
    CHECK(!core::loadRenameRules(f.db).front().exact);
    f.redo();
    core::accept(f.ledger,2);
    CHECK(f.count("SELECT category_id FROM split WHERE amount=-400")==2);
    core::removeRule(f.ledger,id);
    f.undo();
    CHECK(core::loadRenameRules(f.db).size()==1);
    f.redo();
    CHECK(core::loadRenameRules(f.db).empty());
    core::unmatch(f.ledger,txn);
    CHECK(f.count("SELECT cleared FROM txn WHERE id=1")==0);
    f.undo();
    CHECK(f.count("SELECT cleared FROM txn WHERE id=1")==1);
    f.redo();
    CHECK(f.count("SELECT count(*) FROM txn")==2);
}

void matching()
{
    Fixture f;
    f.db.exec(R"(
      INSERT INTO txn(id,account_id,date,payee,cleared,memo) VALUES
      (1,1,'2026-01-01','Mine',1,'Keep'),(2,1,'2026-01-02','R',2,''),(3,2,'2026-01-02','Other',0,''),
      (4,1,'2026-01-02','Wrong',0,'');
      INSERT INTO split(txn_id,seq,amount) VALUES(1,0,0),(2,0,-300),(3,0,-300),(4,0,-999);
    )");
    f.db.exec("INSERT INTO txn(id,account_id,date) VALUES(5,1,'2026-01-01');"
              "INSERT INTO split(txn_id,seq,amount) VALUES(5,0,-50),(5,1,50)");
    CHECK(core::suggestMatches(f.db,1).front().candidates.size()==1);
    for (int id : {2,3,4,5})
        refused([&]{core::match(f.ledger,1,id);});
    core::match(f.ledger,1,1);
    CHECK(f.count("SELECT amount FROM split WHERE txn_id=1")==-300);
    CHECK(f.count("SELECT count(*) FROM txn WHERE id=1 AND payee='Mine' AND memo='Keep' AND date='2026-01-01'")==1);
    f.undo();
    CHECK(!f.count("SELECT amount FROM split WHERE txn_id=1"));
    f.redo();
    core::Entry edited;
    edited.id = 1;
    edited.account = 1;
    edited.date = "2026-01-01";
    edited.payee = "Updated";
    core::saveEntry(f.ledger, edited);
    CHECK(core::loadRenameRules(f.db).empty());
    CHECK(f.count("SELECT txn_id FROM feed_match")==1);
    core::unmatch(f.ledger,1);
    CHECK(f.count("SELECT cleared FROM txn WHERE id=1")==1);
    f.undo();
    f.ledger.write([](auto& d){d.exec("UPDATE txn SET void=1 WHERE id=1");});
    CHECK(!f.count("SELECT count(*) FROM feed_match"));
    refused([&]{core::match(f.ledger,1,1);});
    f.undo();
    CHECK(f.count("SELECT count(*) FROM feed_match_state")==1);
    f.redo();
    f.undo();
    core::deleteEntry(f.ledger,1);
    CHECK(!f.count("SELECT count(*) FROM feed_match"));
    f.undo();
    CHECK(f.count("SELECT count(*) FROM feed_match_state")==1);
    f.ledger.write([](auto& d){d.exec("UPDATE txn SET cleared=2 WHERE id=1");});
    refused([&]{core::unmatch(f.ledger,1);});
}

void batch()
{
    Fixture f;
    f.db.exec(R"(
        UPDATE feed_item SET description='SHOP' WHERE id<=2;
        INSERT INTO txn(id,account_id,date,payee) VALUES(1,1,'2026-01-02','Shop'),(2,1,'2026-01-02','Shop'),
        (3,1,'2026-01-02','Bakery'),(4,1,'2026-01-02','Shop');
        INSERT INTO split(txn_id,seq,amount) VALUES(1,0,-300),(2,0,-400),(3,0,-500),(4,0,-200);
        INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES(5,1,'p','e','2026-01-02',-200,'Shop','raw');
        INSERT INTO feed_match VALUES(5,4);
    )");
    CHECK(core::acceptAll(f.ledger,1)==2);
    CHECK(f.count("SELECT count(*) FROM feed_match")==3);
    auto rest=core::suggestMatches(f.db,1);
    CHECK(rest.size()==2 && rest[0].outcome==core::MatchOutcome::Review && rest[1].outcome==core::MatchOutcome::NoCandidate);
    f.undo();
    CHECK(f.count("SELECT count(*) FROM feed_match")==1 && !f.count("SELECT sum(cleared) FROM txn"));
    f.redo();
    CHECK(f.count("SELECT sum(cleared) FROM txn")==2);
    f.ledger.write([](auto& d){d.exec("UPDATE txn SET memo='another writer' WHERE id=1");},core::Ledger::Mode::Bulk);
    refused([&]{f.undo();});
    CHECK(f.count("SELECT count(*) FROM feed_match")==3);
    f.db.exec("UPDATE feed_item SET amount=-500 WHERE id=4");
    CHECK(core::acceptAll(f.ledger,1)==0);
    core::match(f.ledger,3,3);
    refused([&]{core::match(f.ledger,4,3);});
    core::ignore(f.ledger,4);
    f.undo();
    CHECK(!f.count("SELECT count(*) FROM feed_ignore"));
    f.redo();
    refused([&]{core::accept(f.ledger,4);});
    core::restore(f.ledger,4);
    f.undo();
    CHECK(f.count("SELECT count(*) FROM feed_ignore")==1);
    f.redo();
    CHECK(!f.count("SELECT count(*) FROM feed_ignore"));
    core::ignore(f.ledger,4);
    f.ledger.write([](auto& d){d.exec("DELETE FROM feed_ignore; INSERT INTO feed_ignore VALUES(4)");},core::Ledger::Mode::Bulk);
    refused([&]{f.undo();});
}
} // namespace

int main()
{
    try {
        accepting();
        matching();
        batch();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

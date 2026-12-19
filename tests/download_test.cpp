// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/download.h"
#include "core/entry.h"
#include "core/feed.h"
#include "core/history.h"
#include "core/matcher.h"

#include <iostream>
#include <algorithm>
#include <stdexcept>

namespace {
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error("Failed at line " + std::to_string(__LINE__) + ": " #expr); } while (false)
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
            INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','A',1,'2025-01-01');
            INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES
              (1,1,'p','a','2026-01-02',-300,'SQ *SHOPMART.COM','raw'),
              (2,1,'p','b','2026-01-02',-400,'SHOPMART MKTPL','raw'),
              (3,1,'p','c','2026-01-02',-500,'BAKERY','raw'),
              (4,1,'p','d','2026-01-02',-600,'GARDEN','raw');
        )");
    }
    auto count(const std::string& sql) { return db.queryInt(sql); }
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
struct Transfers : Fixture {
    Transfers()
    {
        db.exec(R"(
            UPDATE account SET kind='credit_card' WHERE id=2;
            INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','B',2,'2025-01-01');
            INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,description,raw)
                VALUES(5,2,'p','e','2026-01-04',300,'PAYMENT','raw');
        )");
    }
    core::ItemSuggestion first(int account = 1) { return core::suggestMatches(db, account).at(0); }
};

void transferAcceptance()
{
    Transfers f;
    f.db.exec("INSERT INTO rename_rule(pattern,match_kind,payee,category_id) VALUES('Payment','exact','Autopay',1)");
    CHECK(f.first().transfer && f.first(2).transfer);
    CHECK(f.first().transfer->item == 5 && f.first(2).transfer->item == 1);
    CHECK(f.first().transfer->outgoing && !f.first(2).transfer->outgoing);
    const auto txn = core::accept(f.ledger, 1);
    CHECK(f.count("SELECT count(*) FROM txn WHERE cleared=1")==2);
    CHECK(f.count("SELECT count(*) FROM txn WHERE account_id=1 AND date='2026-01-02' AND payee='Other'")==1);
    CHECK(f.count("SELECT count(*) FROM txn WHERE account_id=2 AND date='2026-01-04' AND payee='Autopay'")==1);
    CHECK(f.count("SELECT count(*) FROM split s JOIN split p ON p.id=s.partner_id AND p.partner_id=s.id "
                  "JOIN txn t ON t.id=p.txn_id AND t.account_id=s.transfer_account_id "
                  "WHERE s.amount=-p.amount AND s.category_id IS NULL")==2);
    CHECK(f.count("SELECT count(*) FROM feed_match")==2);
    f.undo();
    CHECK(!f.count("SELECT count(*) FROM txn") && !f.count("SELECT count(*) FROM feed_match"));
    f.redo();
    CHECK(f.count("SELECT count(*) FROM feed_match")==2);
    core::Entry e;
    e.id = txn;
    e.account = 1;
    e.date = "2026-01-03";
    e.payee = "New name";
    core::saveEntry(f.ledger, e);
    CHECK(f.count("SELECT count(*) FROM txn WHERE date='2026-01-04' AND payee='Autopay'")==1);
    CHECK(f.count("SELECT count(*) FROM feed_match")==2);
    e.line = core::EntryLine{{}, 2, {}, -301};
    core::saveEntry(f.ledger, e);
    CHECK(!f.count("SELECT count(*) FROM feed_match"));
    f.undo();
    CHECK(f.count("SELECT count(*) FROM feed_match")==2);
    f.db.exec("UPDATE txn SET cleared=2 WHERE account_id=2");
    refused([&]{ core::saveEntry(f.ledger, e); });
    CHECK(f.count("SELECT count(*) FROM feed_match")==2);
}

void transferReview()
{
    Transfers f;
    f.db.exec("DELETE FROM feed_link WHERE account_id=2");
    CHECK(!f.first().transfer);
    f.db.exec("INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','B',2,'2025-01-01')");
    core::ignore(f.ledger, 5);
    CHECK(!f.first().transfer);
    refused([&]{ core::acceptReviewed(f.ledger, 1, 5); });
    f.undo();
    core::rejectTransfer(f.ledger, 5, 1);
    CHECK(!f.first().transfer && !f.first(2).transfer);
    f.undo();
    CHECK(f.first().transfer);
    f.redo();
    CHECK(!core::acceptAll(f.ledger, 1));
    core::accept(f.ledger, 1);
    CHECK(f.count("SELECT count(*) FROM txn")==1 && !f.first(2).transfer);

    for (int account : {2, 3}) {
        Transfers g;
        g.db.exec("INSERT INTO account(id,name,kind) VALUES"
                  "(3,'Savings','bank')");
        g.db.exec("INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','C',3,'2025-01-01')");
        g.db.prepare("INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,raw) "
                     "VALUES(6,?1,'p','f','2026-01-04',300,'raw')").bind(1, account).run();
        CHECK(g.first().outcome == core::MatchOutcome::Review);
        CHECK(g.first(account).outcome == core::MatchOutcome::Review);
        CHECK(!core::acceptAll(g.ledger, 1) && !core::acceptAll(g.ledger, account));
    }
}

void transferBatch()
{
    Transfers f;
    f.db.exec(R"(
        UPDATE account SET kind='bank',name='Savings' WHERE id=2;
        INSERT INTO feed_item(id,account_id,provider,provider_txn_id,posted,amount,raw) VALUES
          (6,2,'p','f','2026-01-02',400,'raw'),
          (7,2,'p','g','2026-01-08',500,'raw'),
          (8,1,'p','h','2026-02-02',-300,'raw'),
          (9,2,'p','i','2026-02-07',300,'raw');
    )");
    CHECK(core::acceptAll(f.ledger, 2)==3);
    CHECK(f.count("SELECT count(*) FROM feed_match")==6);
    CHECK(!f.first(2).transfer && f.first(2).feedItemId==7);
    f.undo();
    CHECK(!f.count("SELECT count(*) FROM txn"));
    f.redo();
    CHECK(f.count("SELECT count(*) FROM txn")==6);
}

void manualTransfers()
{
    Transfers f;
    core::Entry e;
    e.account = 1;
    e.date = "2026-01-02";
    e.payee = "Manual";
    e.line = core::EntryLine{{}, 2, {}, -300};
    auto id = core::saveEntry(f.ledger, e);
    CHECK(!f.first().transfer && !f.first(2).transfer);
    core::match(f.ledger, 1, id);
    CHECK(f.first(2).candidates.size()==1);
    core::match(f.ledger, 5, f.first(2).candidates.front().txnId);
    CHECK(f.count("SELECT count(*) FROM txn")==2 && f.count("SELECT count(*) FROM feed_match")==2);
    f.undo();
    f.undo();
    f.db.exec("UPDATE txn SET cleared=2");
    CHECK(!f.first().transfer && !f.first(2).transfer);
    CHECK(!core::acceptAll(f.ledger, 1));
    CHECK(f.count("SELECT count(*) FROM txn")==2);
}

void downloadedItemsMatchExistingEntries()
{
    core::Database db(":memory:");
    core::Ledger ledger(db);
    db.exec(R"(
        INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank');
        INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','credential','2026-01-01T00:00:00Z');
        INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','A',1,'2026-01-01');
        INSERT INTO txn(id,account_id,date,payee,cleared) VALUES
          (1,1,'2026-02-10','Shopmart.com',0),(2,1,'2026-03-30','Electric',0);
        INSERT INTO split(txn_id,seq,amount) VALUES(1,0,-500),(2,0,-700);
    )");
    const core::FeedBatch batch{"p", {{"A", "Checking", {
        {"early", "2026-02-09", core::Money::fromCents(-500), "SHOPMART.COM", ""},
        {"recent", "2026-03-30", core::Money::fromCents(-700), "ELECTRIC", ""}}}}};
    CHECK(core::storeDownload(db, batch).added == 2);
    CHECK(db.queryInt("SELECT count(*) FROM txn WHERE cleared=0") == 2);
    const auto suggestions = core::suggestMatches(db, 1);
    CHECK(suggestions.size() == 2);
    std::int64_t earlyItem = 0, recentItem = 0;
    for (const auto& suggestion : suggestions) {
        auto item = db.prepare("SELECT provider_txn_id FROM feed_item WHERE id=?1");
        item.bind(1, suggestion.feedItemId);
        CHECK(item.step());
        const auto id = item.text(0);
        if (id == "early") earlyItem = suggestion.feedItemId;
        if (id == "recent") recentItem = suggestion.feedItemId;
        CHECK(suggestion.suggestedTxnId.has_value());
    }
    CHECK(earlyItem && recentItem);
    core::match(ledger, earlyItem, 1);
    core::match(ledger, recentItem, 2);
    CHECK(db.queryInt("SELECT count(*) FROM feed_match") == 2);
    CHECK(core::storeDownload(db, batch).added == 0);
    CHECK(db.queryInt("SELECT count(*) FROM feed_item") == 2);
    CHECK(db.queryInt("SELECT count(*) FROM txn") == 2);
}

void acceptanceDetails()
{
    Fixture f;
    auto details = core::downloadAcceptanceDetails(f.db, 3);
    details.date = "2026-01-04";
    details.payee = "Edited name";
    details.memo = "Reviewed before recording";
    details.amount = -725;
    const auto txn = core::acceptReviewed(f.ledger, 3, std::nullopt, details);
    auto q = f.db.prepare("SELECT t.date,t.payee,t.memo,s.amount FROM txn t JOIN split s ON s.txn_id=t.id WHERE t.id=?1");
    q.bind(1, txn);
    CHECK(q.step() && q.text(0) == details.date && q.text(1) == details.payee && q.text(2) == details.memo && q.integer(3) == details.amount);
    f.undo();
    CHECK(f.db.queryInt("SELECT count(*) FROM txn WHERE id=" + std::to_string(txn)) == 0);
    CHECK(f.count("SELECT count(*) FROM feed_match WHERE feed_item_id=3") == 0);

    details = core::downloadAcceptanceDetails(f.db, 4);
    details.category.reset();
    details.transfer = 2;
    const auto transferTxn = core::acceptReviewed(f.ledger, 4, std::nullopt, details);
    CHECK(f.count("SELECT count(*) FROM txn t JOIN split s ON s.txn_id=t.id WHERE t.id=" + std::to_string(transferTxn) +
                  " AND t.account_id=1 AND s.transfer_account_id=2 AND s.partner_id IS NOT NULL") == 1);
    CHECK(f.count("SELECT count(*) FROM split s JOIN split p ON p.id=s.partner_id AND p.partner_id=s.id "
                  "JOIN txn t ON t.id=p.txn_id WHERE s.txn_id=" + std::to_string(transferTxn) +
                  " AND t.account_id=2 AND p.amount=-s.amount") == 1);
    f.undo();
    CHECK(f.count("SELECT count(*) FROM txn WHERE id=" + std::to_string(transferTxn)) == 0);
    CHECK(f.count("SELECT count(*) FROM feed_match WHERE feed_item_id=4") == 0);

    details = core::downloadAcceptanceDetails(f.db, 4);
    details.category = 1;
    details.transfer = 2;
    refused([&] { core::acceptReviewed(f.ledger, 4, std::nullopt, details); });
    details.transfer.reset();
    details.date = "2026-02-31";
    refused([&] { core::acceptReviewed(f.ledger, 4, std::nullopt, details); });
    details.date = "5";
    refused([&] { core::acceptReviewed(f.ledger, 4, std::nullopt, details); });
    details.date = "2026-2-3";
    refused([&] { core::acceptReviewed(f.ledger, 4, std::nullopt, details); });
    details = core::downloadAcceptanceDetails(f.db, 4);
    details.category.reset();
    details.transfer = 2;
    f.db.exec("UPDATE account SET closed=1 WHERE id=2");
    refused([&] { core::acceptReviewed(f.ledger, 4, std::nullopt, details); });
}

void acceptLatestCanBeAcceptedAgain()
{
    Fixture f;
    const auto originalTxn = core::accept(f.ledger, 3);
    f.db.prepare("INSERT INTO feed_conflict(feed_item_id,external_account_id,posted,amount,description,raw,received) "
                 "VALUES(3,'A','2026-01-03',-750,'BAKERY UPDATED','raw','2026-01-03T00:00:00Z')").run();
    const auto conflicts = core::downloadConflicts(f.db, 1);
    const auto row = std::find_if(conflicts.begin(), conflicts.end(), [](const auto& c) { return c.feedItemId == 3; });
    CHECK(row != conflicts.end() && row->matchedTxn == originalTxn);
    std::vector<std::int64_t> ids;
    for (const auto& version : row->versions) ids.push_back(version.id);
    core::useLatestDownload(f.ledger, 3, ids);
    CHECK(f.count("SELECT count(*) FROM txn WHERE id=" + std::to_string(originalTxn)) == 1);
    CHECK(f.count("SELECT count(*) FROM feed_match WHERE feed_item_id=3") == 0);
    const auto duplicateTxn = core::accept(f.ledger, 3);
    CHECK(duplicateTxn != originalTxn);
    CHECK(f.count("SELECT count(*) FROM txn WHERE account_id=1") == 2);
}

void conflictReview()
{
    core::Database db(":memory:");
    core::Ledger ledger(db);
    db.exec(R"(
        INSERT INTO account(id,name,kind) VALUES(1,'Checking','bank');
        INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','credential','2026-01-01T00:00:00Z');
        INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','A',1,'2026-01-01');
    )");
    const core::FeedBatch first{"p", {{"A", "Checking", {{"t", "2026-02-01", core::Money::fromCents(-100), "SHOP", ""}}}}};
    const core::FeedBatch corrected{"p", {{"A", "Checking", {{"t", "2026-02-02", core::Money::fromCents(-200), "SHOP NEW", ""}}}}};
    CHECK(core::storeDownload(db, first).added == 1);
    core::storeDownload(db, corrected);
    const auto conflicts = core::downloadConflicts(db, 1);
    CHECK(conflicts.size() == 1 && conflicts[0].versions.size() == 1);
    const auto item = conflicts[0].feedItemId;
    const auto version = conflicts[0].versions.front().id;
    core::useLatestDownload(ledger, item, {version});
    CHECK(db.queryInt("SELECT amount FROM effective_feed_item WHERE id=" + std::to_string(item)) == -200);
    CHECK(db.queryInt("SELECT count(*) FROM feed_conflict WHERE resolved=1") == 1);
    CHECK(core::downloadedItems(db, 1).size() == 1 && core::downloadedItems(db, 1).front().amount == -200);
    core::storeDownload(db, corrected);
    CHECK(core::downloadConflicts(db, 1).empty());
    const core::FeedBatch newest{"p", {{"A", "Checking", {{"t", "2026-02-03", core::Money::fromCents(-300), "SHOP LATEST", ""}}}}};
    core::storeDownload(db, newest);
    auto later = core::downloadConflicts(db, 1);
    CHECK(later.size() == 1 && later.front().versions.size() == 1);
    const auto latestVersion = later.front().versions.front().id;
    core::useLatestDownload(ledger, item, {latestVersion});
    CHECK(db.queryInt("SELECT count(*) FROM change_log WHERE table_name='feed_item_review' AND action='update'") == 1);
    core::undo(ledger);
    CHECK(db.queryInt("SELECT amount FROM effective_feed_item WHERE id=" + std::to_string(item)) == -200);
    core::undo(ledger);
    CHECK(db.queryInt("SELECT amount FROM effective_feed_item WHERE id=" + std::to_string(item)) == -100);
    auto remaining = core::downloadConflicts(db, 1);
    CHECK(remaining.size() == 1 && remaining.front().versions.size() == 1);
    std::vector<std::int64_t> displayed;
    for (const auto& v : remaining.front().versions) displayed.push_back(v.id);
    const auto kept = remaining.front().versions.front();
    const core::FeedBatch repeatedKept{"p", {{"A", "Checking", {{"t", kept.posted,
        core::Money::fromCents(kept.amount), kept.description, ""}}}}};
    core::keepCurrentDownload(ledger, item, displayed);
    CHECK(core::downloadedItems(db, 1).size() == 1 && core::downloadedItems(db, 1).front().amount == -100);
    core::storeDownload(db, repeatedKept);
    CHECK(core::downloadConflicts(db, 1).empty());
    core::undo(ledger);
    CHECK(db.queryInt("SELECT count(*) FROM feed_conflict WHERE resolved=0") == 1);
    core::redo(ledger);
    CHECK(db.queryInt("SELECT count(*) FROM feed_conflict WHERE resolved=0") == 0);
    core::undo(ledger);
    CHECK(db.queryInt("SELECT count(*) FROM feed_conflict WHERE resolved=0") == 1);
    core::redo(ledger);
    CHECK(db.queryInt("SELECT count(*) FROM feed_conflict WHERE resolved=0") == 0);
    core::undo(ledger);
    CHECK(db.queryInt("SELECT count(*) FROM feed_conflict WHERE resolved=0") == 1);
    refused([&] { core::keepCurrentDownload(ledger, item, {}); });

    const core::FeedBatch base2{"p", {{"A", "Checking", {{"t2", "2026-04-01", core::Money::fromCents(-400), "SHOP", ""}}}}};
    const core::FeedBatch correction2{"p", {{"A", "Checking", {{"t2", "2026-04-02", core::Money::fromCents(-500), "SHOP NEW", ""}}}}};
    core::storeDownload(db, base2);
    core::storeDownload(db, correction2);
    auto c2 = core::downloadConflicts(db, 1);
    auto row2 = std::find_if(c2.begin(), c2.end(), [item](const auto& c) { return c.feedItemId != item; });
    CHECK(row2 != c2.end());
    const auto item2 = row2->feedItemId, v2 = row2->versions.front().id;
    auto received = db.prepare("SELECT received FROM feed_conflict WHERE id=?1");
    received.bind(1, v2);
    CHECK(received.step());
    db.prepare("INSERT INTO feed_conflict(feed_item_id,external_account_id,posted,amount,description,raw,received) "
               "VALUES(?1,'A','2026-04-03',-600,'SHOP LATEST','raw',?2)").bind(1, item2).bind(2, received.text(0)).run();
    c2 = core::downloadConflicts(db, 1);
    row2 = std::find_if(c2.begin(), c2.end(), [item2](const auto& c) { return c.feedItemId == item2; });
    CHECK(row2 != c2.end() && row2->versions.size() == 2);
    std::vector<std::int64_t> versions2;
    for (const auto& v : row2->versions) versions2.push_back(v.id);
    refused([&] { core::useLatestDownload(ledger, item2, {v2}); });
    core::useLatestDownload(ledger, item2, versions2);
    CHECK(db.queryInt("SELECT amount FROM effective_feed_item WHERE id=" + std::to_string(item2)) == -600);
    db.exec("INSERT INTO txn(id,account_id,date,payee) VALUES(1,1,'2026-04-03','Shop');"
            "INSERT INTO split(txn_id,seq,amount) VALUES(1,0,-600);");
    auto suggestions = core::suggestMatches(db, 1);
    auto suggested = std::find_if(suggestions.begin(), suggestions.end(), [item2](const auto& s) { return s.feedItemId == item2; });
    CHECK(suggested != suggestions.end() && suggested->candidates.size() == 1);
    CHECK(suggested->candidates.front().txnId == 1);
    db.prepare("INSERT INTO feed_match VALUES(?1,1)").bind(1, item2).run();
    db.prepare("INSERT INTO feed_match_state VALUES(?1,0,0)").bind(1, item2).run();
    db.exec("UPDATE txn SET cleared=1 WHERE id=1");
    const core::FeedBatch correction3{"p", {{"A", "Checking", {{"t2", "2026-04-03", core::Money::fromCents(-600), "SHOP NEWER", ""}}}}};
    core::storeDownload(db, correction3);
    auto c3 = core::downloadConflicts(db, 1);
    row2 = std::find_if(c3.begin(), c3.end(), [item2](const auto& c) { return c.feedItemId == item2; });
    CHECK(row2 != c3.end() && row2->versions.size() == 1);
    const auto v3 = row2->versions.front().id;
    core::useLatestDownload(ledger, item2, {v3});
    CHECK(db.queryInt("SELECT count(*) FROM feed_match WHERE feed_item_id=" + std::to_string(item2)) == 0);
    CHECK(db.queryInt("SELECT amount FROM split WHERE txn_id=1") == -600);
    CHECK(db.queryInt("SELECT cleared FROM txn WHERE id=1") == 0);
    db.prepare("INSERT INTO feed_match VALUES(?1,1)").bind(1, item2).run();
    db.prepare("INSERT INTO feed_match_state VALUES(?1,0,0)").bind(1, item2).run();
    db.exec("UPDATE txn SET cleared=2 WHERE id=1");
    const core::FeedBatch correction4{"p", {{"A", "Checking", {{"t2", "2026-04-04", core::Money::fromCents(-700), "SHOP FINAL", ""}}}}};
    core::storeDownload(db, correction4);
    auto c4 = core::downloadConflicts(db, 1);
    row2 = std::find_if(c4.begin(), c4.end(), [item2](const auto& c) { return c.feedItemId == item2; });
    CHECK(row2 != c4.end() && row2->matchedReconciled);
    refused([&] { core::useLatestDownload(ledger, item2, {row2->versions.front().id}); });
    CHECK(db.queryInt("SELECT count(*) FROM feed_match WHERE feed_item_id=" + std::to_string(item2)) == 1);
}
} // namespace

int main()
{
    try {
        accepting();
        matching();
        batch();
        transferAcceptance();
        transferReview();
        transferBatch();
        manualTransfers();
        downloadedItemsMatchExistingEntries();
        acceptanceDetails();
        acceptLatestCanBeAcceptedAgain();
        conflictReview();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

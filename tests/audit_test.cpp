// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 4 regressions, using generated data only.
#include "core/balances.h"
#include "core/download.h"
#include "core/entry.h"
#include "core/feed.h"
#include "core/history.h"
#include "core/matcher.h"
#include "core/qif_import.h"
#include "core/sha256.h"
#include "core/simplefin.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
using namespace std::chrono;
constexpr auto today = 2026y / March / 1;
#define CHECK(e) do { if (!(e)) throw std::runtime_error(#e); } while (false)

struct Book {
    core::Database db{":memory:"};
    core::Ledger ledger{db};
    core::FeedBatch batch{"p", {{"A", "Home", {{"1", "2026-02-01", core::Money::fromCents(-1000), "CAFE", "raw"}}}}};
    Book()
    {
        db.exec("INSERT INTO account(id,name,kind) VALUES(1,'Home','bank'),(2,'Savings','bank');"
                "INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','test','2026-01-01T00:00:00Z');"
                "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('p','A',1,'2026-01-01')");
        core::storeDownload(db, batch);
    }
    void learn()
    {
        db.exec("INSERT INTO txn(id,account_id,date,payee,cleared) VALUES(1,1,'2026-02-01','Cafe',1);"
                "INSERT INTO split(txn_id,seq,amount) VALUES(1,0,-1000); INSERT INTO feed_match VALUES(1,1)");
    }
};

template<class F> void refused(F action)
{
    try { action(); }
    catch (const std::exception& e) { CHECK(*e.what()); return; }
    throw std::runtime_error("Expected a refusal");
}

void payeeEvidence()
{
    for (const char* name : {"DENTIST", "", "CAFE", "CONFLICT"}) {
        Book b;
        b.learn();
        if (std::string(name) == "CONFLICT") {
            b.db.exec("INSERT INTO txn(id,account_id,date,payee) VALUES(3,1,'2026-01-02','Other'),(4,1,'2026-01-03','Cafe');"
                      "INSERT INTO split(txn_id,seq,amount) VALUES(3,0,-5),(4,0,-5);"
                      "INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw) VALUES"
                      "(1,'p','3','2026-01-02',-5,'CONFLICT','r'),(1,'p','4','2026-01-03',-5,'CONFLICT','r');"
                      "INSERT INTO feed_match VALUES(2,3),(3,4)");
        }
        b.db.exec("INSERT INTO txn(id,account_id,date,payee) VALUES(2,1,'2026-02-04','Cafe');"
                  "INSERT INTO split(txn_id,seq,amount) VALUES(2,0,-2500)");
        b.db.prepare("INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw) "
                     "VALUES(1,'p','2','2026-02-04',-2500,?1,'raw')").bind(1, name).run();
        const auto s = core::suggestMatches(b.db, 1).at(0);
        const bool known = std::string(name) == "CAFE";
        CHECK((s.outcome == core::MatchOutcome::Suggested) == known);
        CHECK(core::acceptAll(b.ledger, 1) == (known ? 1u : 0u));
    }
}

void voidAmounts()
{
    Book b;
    core::accept(b.ledger, 1);
    b.ledger.write([](auto& d) { d.exec("UPDATE txn SET void=1"); });
    CHECK(core::cashBalance(b.db, 1, today) == 0);
    CHECK(core::accountBalances(b.db, today).at(1) == 0);
    CHECK(b.db.queryInt("SELECT amount FROM split") == -1000);
    core::undo(b.ledger);
    CHECK(core::cashBalance(b.db, 1, today) == -1000);
    core::redo(b.ledger);
    core::accept(b.ledger, 1);
    CHECK(core::accountBalance(b.db, 1, today) == -1000);

    core::Database db(":memory:");
    core::Ledger ledger(db);
    const std::string qif = "!Account\r\nNHome\r\nTBank\r\n^\r\n!Type:Bank\r\nD1/ 1'24\r\nT-10.00\r\nP**VOID**Market\r\n^\r\n";
    core::importQif(ledger, core::qif::parse(qif), "test.qif", core::sha256Hex(qif));
    CHECK(db.queryInt("SELECT amount FROM split") == -1000);
    CHECK(core::cashBalance(db, db.queryInt("SELECT id FROM account"), today) == 0);
    b.db.exec("INSERT INTO account(id,name,kind) VALUES(3,'Invest','investment');"
              "INSERT INTO security(id,name) VALUES(1,'Fund');"
              "INSERT INTO txn(id,account_id,date,void) VALUES(3,3,'2026-01-01',1);"
              "INSERT INTO invest(txn_id,action,security_id,quantity,price) VALUES(3,'Buy',1,1000000,1000000)");
    CHECK(core::holdings(b.db, 3, today).empty());
    CHECK(!core::priceOn(b.db, 1, today));
}

void changedTotals()
{
    for (bool split : {false, true}) {
        Book b;
        core::Entry e;
        e.id = core::accept(b.ledger, 1);
        e.account = 1;
        e.date = "2026-02-01";
        e.payee = "Cafe";
        core::EntryLine line;
        line.amount = -1000;
        if (split) {
            line.amount = -500;
            e.lines = std::vector{line, line};
        } else {
            e.line = line;
        }
        core::saveEntry(b.ledger, e);
        CHECK(b.db.queryInt("SELECT count(*) FROM feed_match") == 1);
        if (split)
            e.lines->front().amount -= 100;
        else
            e.line->amount -= 100;
        core::saveEntry(b.ledger, e);
        CHECK(core::suggestMatches(b.db, 1).size() == 1);
        CHECK(b.db.queryInt("SELECT cleared FROM txn") == 0);
        core::undo(b.ledger);
        CHECK(b.db.queryInt("SELECT count(*) FROM feed_match") == 1);
        CHECK(b.db.queryInt("SELECT cleared FROM txn") == 1);
        core::redo(b.ledger);
        CHECK(!b.db.queryInt("SELECT count(*) FROM feed_match"));
    }
    Book b;
    core::Entry e;
    e.account = 2;
    e.date = "2026-02-01";
    e.line.emplace();
    e.line->transfer = 1;
    e.line->amount = 1000;
    e.id = core::saveEntry(b.ledger, e);
    b.db.exec("UPDATE txn SET cleared=1 WHERE account_id=1");
    core::match(b.ledger, 1, b.db.queryInt("SELECT id FROM txn WHERE account_id=1"));
    e.line->amount += 25;
    core::saveEntry(b.ledger, e);
    CHECK(core::suggestMatches(b.db, 1).size() == 1);
    CHECK(b.db.queryInt("SELECT cleared FROM txn WHERE account_id=1") == 1);
    core::undo(b.ledger);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_match") == 1);
}

void overlap()
{
    for (int scenario : {0, 1, 2, 3}) {
        Book b;
        b.learn();
        if (!scenario) {
            b.db.exec("INSERT INTO feed_connection(id,kind,credential_name,created,name) VALUES('q','simplefin','second','2026-01-02T00:00:00Z','Second');"
                      "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('q','A',1,'2026-01-01')");
            b.batch.provider = "q";
        } else {
            if (scenario == 2) {
                b.db.exec("UPDATE feed_link SET external_account_id='B'");
                b.batch.accounts[0].externalId = "B";
            }
            auto& item = b.batch.accounts[0].items[0];
            item.transactionId = "different";
            item.posted = scenario == 3 ? "2026-02-05" : "2026-02-04";
        }
        core::storeDownload(b.db, b.batch);
        const auto suggestion = core::suggestMatches(b.db, 1).at(0);
        CHECK((suggestion.outcome == core::MatchOutcome::PossibleDuplicate) == (scenario != 3));
        if (scenario != 3)
            CHECK(suggestion.duplicate && suggestion.duplicate->txnId == 1);
        CHECK(core::acceptAll(b.ledger, 1) == 0);
        core::accept(b.ledger, suggestion.feedItemId);
        CHECK(core::cashBalance(b.db, 1, today) == -2000);
    }
}

void conflicts()
{
    Book b;
    auto& account = b.batch.accounts[0];
    CHECK(core::storeDownload(b.db, b.batch).added == 0);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_conflict") == 0);
    auto& item = account.items.front();
    item.amount = core::Money::fromCents(-9999);
    item.raw = "replacement";
    core::storeDownload(b.db, b.batch);
    core::storeDownload(b.db, b.batch);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_conflict WHERE raw='replacement' AND received<>''") == 1);
    CHECK(b.db.queryInt("SELECT amount FROM feed_item") == -1000);
    item.description = "Other";
    core::storeDownload(b.db, b.batch);
    item.posted = "2026-02-02";
    core::storeDownload(b.db, b.batch);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_conflict") == 3);
    b.db.exec("UPDATE feed_link SET external_account_id='B'");
    account.externalId = "B";
    item.posted = "2026-02-01";
    item.description = "CAFE";
    item.amount = core::Money::fromCents(-1000);
    core::storeDownload(b.db, b.batch);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_conflict WHERE external_account_id='B'") == 1);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_item WHERE external_account_id='A'") == 1);
    CHECK(core::suggestMatches(b.db, 1).empty());
    refused([&] { core::accept(b.ledger, 1); });
    auto raw = core::parseSimpleFin(R"({"accounts":[{"id":"B","transactions":[
        {"id":"two","posted":1769904000,"amount":"1.00"},
        {"id":"two","posted":1769904000,"amount":"2.00"}]}]})");
    auto merged = core::mergeBatches({raw, raw});
    merged.provider = "p";
    core::storeDownload(b.db, merged);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_conflict WHERE amount=200") == 1);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_item WHERE amount=100") == 1);
}

void keptAccount()
{
    namespace fs = std::filesystem;
    const auto path = fs::temp_directory_path() / ("hasten-kept-" + std::to_string(steady_clock::now().time_since_epoch().count()));
    Book b;
    {
        core::Database db(path.string());
        core::Ledger l(db);
        db.exec("INSERT INTO feed_connection(id,kind,credential_name,created) VALUES('p','simplefin','test','2026-01-01T00:00:00Z')");
        core::linkFeedAccounts(l, "p", {{"A","Home",core::LinkChoice::Kind::New,0,{}}}, today, 2026y/January/1, &b.batch);
        b.batch.accounts.front().items.front().transactionId = "later";
        core::storeDownload(db, b.batch);
        const auto step = core::undo(l);
        CHECK(step.description.find("the account was kept because it has downloaded items") != std::string::npos);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link") == 0);
        CHECK(db.queryInt("SELECT count(*) FROM account") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item") == 2);
    }
    {
        core::Database db(path.string());
        core::Ledger l(db);
        core::redo(l);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item") == 2);
        l.write([](auto& d) { d.exec("UPDATE feed_link SET start_date='2026-01-10'"); }, core::Ledger::Mode::Bulk);
        const auto group = core::nextUndo(db)->group;
        refused([&] { core::undo(l); });
        CHECK(core::nextUndo(db)->group == group);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link") == 1);
    }
    fs::remove(path);
}

void reconciledReplay()
{
    for (int initial : {1, 0}) {
        for (bool reverse : {false, true}) {
            Book b;
            b.db.exec("INSERT INTO txn(id,account_id,date) VALUES(1,1,'2026-02-01');"
                      "INSERT INTO split(txn_id,seq,amount) VALUES(1,0,-1000)");
            b.db.prepare("UPDATE txn SET cleared=?1").bind(1, initial).run();
            core::match(b.ledger, 1, 1);
            if (reverse) {
                core::unmatch(b.ledger, 1);
                core::undo(b.ledger);
            }
            b.ledger.write([](auto& d) { d.exec("UPDATE txn SET cleared=2"); }, core::Ledger::Mode::Bulk);
            refused([&] { reverse ? core::redo(b.ledger) : core::undo(b.ledger); });
            CHECK(b.db.queryInt("SELECT count(*) FROM feed_match") == 1);
            CHECK(b.db.queryInt("SELECT count(*) FROM feed_match_state") == 1);
            CHECK(b.db.queryInt("SELECT cleared FROM txn") == 2);
        }
    }
}

void strictParser()
{
    for (const char* value : {"1", "null", R"("true")", "[]", "{}"}) {
        const std::string json = std::string(R"({"accounts":[{"id":"a","transactions":[{"id":"t","amount":1,"posted":5,"pending":)")
                                 + value + "}]}]}";
        refused([&] { core::parseSimpleFin(json); });
    }
    Book b;
    refused([] { core::parseSimpleFin("{}"); });
    b.db.exec("DELETE FROM feed_sync");
    refused([&] {
        auto parsed = core::parseSimpleFin("{}");
        parsed.provider = "p";
        core::storeDownload(b.db, parsed);
    });
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_sync") == 0);
    refused([] { core::parseSimpleFin(R"({"accounts":null})"); });
    CHECK(core::parseSimpleFin(R"({"accounts":[]})").accounts.empty());
    const auto batch = core::parseSimpleFin(R"({"accounts":[{"id":"a","name":"Euro","currency":"EUR"},
        {"id":"b","name":"Units","currency":"https://example.invalid/unit"},{"id":"c","name":"Home","currency":"USD"}]})");
    CHECK(batch.accounts.size() == 1 && batch.accounts.front().externalId == "c");
    CHECK(batch.messages.size() == 2);
    auto valid = batch;
    valid.provider = "p";
    core::storeDownload(b.db, valid);
    CHECK(b.db.queryInt("SELECT count(*) FROM feed_sync") == 1);
    CHECK(batch.messages.front().find("Euro") != std::string::npos);
    CHECK(batch.messages.back().find("Units") != std::string::npos);
}

void accountWindow()
{
    Book b;
    b.learn();
    b.db.exec("INSERT INTO txn(id,account_id,date,payee) VALUES(2,1,'2026-02-04','Water');"
              "INSERT INTO split(txn_id,seq,amount) VALUES(2,0,-2500);"
              "INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw) "
              "VALUES(1,'p','water','2026-02-15',-2500,'WATER','r')");
    for (int i = 1; i <= 5; ++i) {
        CHECK(core::suggestMatches(b.db, 1).at(0).candidates.empty() == (i == 5));
        b.db.exec("INSERT INTO txn(account_id,date,payee) VALUES(1,'2026-02-01','Cafe');"
                  "INSERT INTO split(txn_id,seq,amount) VALUES(last_insert_rowid(),0,-1000)");
        b.db.prepare("INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw) "
                     "VALUES(1,'p',?1,'2026-02-01',-1000,'Cafe','raw')").bind(1, "more" + std::to_string(i)).run();
        b.db.exec("INSERT INTO feed_match VALUES(last_insert_rowid(),(SELECT max(id) FROM txn))");
    }
}

} // namespace

int main()
{
    int failures = 0;
    const auto run = [&](const char* name, auto test) {
        try {
            test();
        } catch (const std::exception& e) {
            std::cerr << name << ": " << e.what() << '\n';
            ++failures;
        }
    };
    run("payeeEvidence", payeeEvidence);
    run("voidAmounts", voidAmounts);
    run("changedTotals", changedTotals);
    run("overlap", overlap);
    run("conflicts", conflicts);
    run("keptAccount", keptAccount);
    run("reconciledReplay", reconciledReplay);
    run("strictParser", strictParser);
    run("accountWindow", accountWindow);
    return failures;
}

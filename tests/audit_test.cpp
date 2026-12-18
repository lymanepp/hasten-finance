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
                "INSERT INTO feed_connection VALUES('p','simplefin','test','2026-01-01T00:00:00Z');"
                "INSERT INTO feed_link VALUES('p','A',1,'2026-01-01')");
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
    return failures;
}

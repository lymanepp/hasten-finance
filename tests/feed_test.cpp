// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/database.h"
#include "core/feed.h"
#include "core/schema.h"

#include <chrono>
#include <stdexcept>
#include <string>

namespace {
class FakeProvider final : public core::FeedProvider {
public:
    explicit FakeProvider(std::string id) : id_(id) {}
    core::FeedBatch fetchPosted(core::Date, core::Date) override
    {
        const core::PostedItem item{"7", "2026-01-01", core::Money::fromCents(-123), "Cafe", "original"};
        return {id_, {{"a", "Checking", {item}}, {"b", "Savings", {item}}, {"c", "Other", {item}}}};
    }
private:
    std::string id_;
};
}

int main()
{
    core::Database db(":memory:");
    core::openSchema(db);
    db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Savings','bank')");
    db.exec("INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES ('one','a',1,'2026-01-01'),('one','b',2,'2026-01-01'),"
            "('two','a',1,'2026-01-01'),('two','b',2,'2026-01-01')");
    const auto download = [&](core::FeedProvider& provider) {
        const auto day = std::chrono::year{2026}/1/1;
        return core::storeFeed(db, provider.fetchPosted(day, day));
    };
    FakeProvider first("one"), second("two");
    if (download(first) != 2 || download(first) != 0 || download(second) != 2)
        return 1;
    auto batch = first.fetchPosted({}, {});
    batch.accounts[0].items[0].transactionId = "8";
    batch.accounts[1].items[0].transactionId.clear();
    try {
        core::storeFeed(db, batch);
        return 2;
    } catch (const std::invalid_argument&) {
        // The first account's insert must roll back too.
    }
    if (db.queryInt("SELECT count(*) FROM feed_item") != 4 ||
        db.queryInt("SELECT count(*) FROM feed_item WHERE provider='one' AND amount=-123 AND raw='original'") != 2 ||
        db.queryInt("SELECT count(*) FROM txn") != 0)
        return 3;

    // Start dates: items posted before a link's start date are skipped, and
    // the first day itself is kept. Unlinked accounts stay out.
    db.exec("DELETE FROM feed_item; DELETE FROM feed_link");
    db.exec("INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES ('one','a',1,'2026-01-02'),('one','b',2,'2026-01-01')");
    core::FeedBatch batch2{"one", {{"a", "Checking", {{"1", "2026-01-01", core::Money::fromCents(-1), "early", "r"},
                                                      {"2", "2026-01-02", core::Money::fromCents(-2), "first day", "r"},
                                                      {"3", "2026-02-01", core::Money::fromCents(-3), "later", "r"}}},
                           {"b", "Savings", {{"1", "2026-01-01", core::Money::fromCents(-4), "kept", "r"}}},
                           {"c", "Other", {{"1", "2026-03-01", core::Money::fromCents(-5), "unlinked", "r"}}}}};
    if (core::storeFeed(db, batch2) != 3 || core::storeFeed(db, batch2) != 0 ||
        db.queryInt("SELECT count(*) FROM feed_item WHERE account_id=1 AND posted>='2026-01-02'") != 2 ||
        db.queryInt("SELECT count(*) FROM feed_item WHERE account_id=2") != 1 ||
        db.queryInt("SELECT count(*) FROM feed_item WHERE description='early' OR description='unlinked'") != 0)
        return 4;
    // Another provider's link for the same external ID doesn't apply.
    batch2.provider = "other";
    if (core::storeFeed(db, batch2) != 0)
        return 5;
    // A malformed date is refused, not skipped by the start date.
    batch2.provider = "one";
    batch2.accounts[0].items.push_back({"9", "2026-1-1", core::Money::fromCents(-1), "bad", "r"});
    try {
        core::storeFeed(db, batch2);
        return 6;
    } catch (const std::invalid_argument&) {
    }
    // Impossible ten-character dates are refused on both sides of the cutoff (2026-01-02), whole.
    for (const char* impossible : {"2025-13-01", "2026-02-30", "2026-02-29", "2026-00-10", "2026-04-31", "abcd-ef-gh"}) {
        core::FeedBatch bad{"one", {{"a", "Checking", {{"20", "2026-05-01", core::Money::fromCents(-1), "fine", "r"},
                                                       {"21", impossible, core::Money::fromCents(-1), "bad", "r"}}}}};
        try {
            core::storeFeed(db, bad);
            return 7;
        } catch (const std::invalid_argument&) {
        }
    }
    if (db.queryInt("SELECT count(*) FROM feed_item WHERE provider_txn_id IN ('20', '21')") != 0)
        return 8; // Nothing of a refused batch is kept
    // A real leap day is accepted, and one before the cutoff is skipped without an error.
    core::FeedBatch leap{"one", {{"a", "Checking", {{"22", "2028-02-29", core::Money::fromCents(-1), "leap", "r"},
                                                    {"23", "2024-02-29", core::Money::fromCents(-1), "old leap", "r"}}}}};
    if (core::storeFeed(db, leap) != 1 || db.queryInt("SELECT count(*) FROM feed_item WHERE posted='2028-02-29'") != 1)
        return 9;
}

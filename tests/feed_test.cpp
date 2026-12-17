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
    const core::FeedBindings links{{"a", 1}, {"b", 2}};
    const auto download = [&](core::FeedProvider& provider) {
        const auto day = std::chrono::year{2026}/1/1;
        return core::storeFeed(db, provider.fetchPosted(day, day), links);
    };
    FakeProvider first("one"), second("two");
    if (download(first) != 2 || download(first) != 0 || download(second) != 2)
        return 1;
    auto batch = first.fetchPosted({}, {});
    batch.accounts[0].items[0].transactionId = "8";
    batch.accounts[1].items[0].transactionId.clear();
    try {
        core::storeFeed(db, batch, links);
        return 2;
    } catch (const std::invalid_argument&) {
        // The first account's insert must roll back too.
    }
    if (db.queryInt("SELECT count(*) FROM feed_item") != 4 ||
        db.queryInt("SELECT count(*) FROM feed_item WHERE provider='one' AND amount=-123 AND raw='original'") != 2 ||
        db.queryInt("SELECT count(*) FROM txn") != 0)
        return 3;
}

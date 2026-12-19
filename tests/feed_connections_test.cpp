// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/database.h"
#include "core/feed.h"
#include "core/history.h"
#include "core/ledger.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>

namespace {
using namespace std::chrono;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)

core::FeedConnectionInfo info(core::Database& db, const std::string& id)
{
    for (const auto& connection : core::feedConnections(db))
        if (connection.connection.id == id)
            return connection;
    throw std::runtime_error("missing feed connection");
}
}

int main()
{
    try {
        core::Database db(":memory:");
        core::Ledger ledger(db);
        core::FeedConnection first{"simplefin:main", "simplefin", "credential:main", "Everyday"};
        core::FeedConnection second{"simplefin:closed", "simplefin", "credential:closed", "Travel"};
        const auto when = sys_days{2026y/December/1};
        core::addFeedConnection(ledger, first, when);
        core::addFeedConnection(ledger, second, when + hours{1});

        CHECK(info(db, first.id).connection.name == "Everyday");
        core::renameFeedConnection(ledger, first.id, "Main checking");
        CHECK(info(db, first.id).connection.name == "Main checking");
        core::undo(ledger);
        CHECK(info(db, first.id).connection.name == "Everyday");
        core::redo(ledger);
        CHECK(info(db, first.id).connection.name == "Main checking");
        bool rejected = false;
        try { core::renameFeedConnection(ledger, first.id, "  "); }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected && info(db, first.id).connection.name == "Main checking");

        core::recordFeedFailure(db, first.id, core::FeedFailure::NeedsSignIn);
        CHECK(info(db, first.id).lastFailure == core::FeedFailure::NeedsSignIn);

        db.exec("INSERT INTO account(id,name,kind) VALUES(1,'Fictional checking','bank')");
        core::FeedBatch batch{first.id, {
            {"linked", "Everyday Checking", {}, "Harbor Credit Union", core::Money::fromCents(12345), "2026-12-01"},
            {"ignored", "Reserve Savings", {}, "Harbor Credit Union", std::nullopt, {}},
            {"undecided", "Travel Savings", {}, "Paper Bank", std::nullopt, {}}
        }};
        const auto storedAt = sys_days{2026y/December/2} + 4h + 5min + 6s;
        const auto stored = core::storeDownload(db, batch, storedAt);
        CHECK(stored.newAccounts == (std::vector<std::string>{"linked", "ignored", "undecided"}));
        CHECK(info(db, first.id).lastDownload == "2026-12-02T04:05:06Z");
        CHECK(info(db, first.id).lastFailure == core::FeedFailure::None);

        const auto today = 2026y/December/2;
        const auto reach = 2026y/September/4;
        CHECK(core::linkFeedAccounts(ledger, first.id,
            {{"linked", "Everyday Checking", core::LinkChoice::Kind::Existing, 1, {}},
             {"ignored", "Reserve Savings", core::LinkChoice::Kind::Ignore, 0, {}},
             {"undecided", "Travel Savings", core::LinkChoice::Kind::Skip, 0, {}}},
            today, reach) == 1);

        auto summary = info(db, first.id);
        CHECK(summary.linked == 1 && summary.ignored == 1 && summary.undecided == 1);
        const auto accounts = core::savedFeedAccounts(db, first.id);
        CHECK(accounts.size() == 3);
        const auto linked = std::find_if(accounts.begin(), accounts.end(), [](const auto& account) {
            return account.externalId == "linked";
        });
        CHECK(linked != accounts.end() && linked->institution == "Harbor Credit Union" &&
              linked->balance == core::Money::fromCents(12345));

        core::recordFeedFailure(db, first.id, core::FeedFailure::DownloadFailed);
        CHECK(info(db, first.id).lastFailure == core::FeedFailure::DownloadFailed);
        CHECK(info(db, second.id).connection.name == "Travel" && info(db, second.id).connection.active);
        core::disconnectFeed(ledger, second, [](const auto&) {});
        CHECK(!info(db, second.id).connection.active);
        CHECK(core::feedConnections(db).size() == 2);
        CHECK(ledger.violations().empty());
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}

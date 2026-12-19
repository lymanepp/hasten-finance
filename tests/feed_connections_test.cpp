// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/database.h"
#include "core/download.h"
#include "core/feed.h"
#include "core/history.h"
#include "core/import_file.h"
#include "core/ledger.h"
#include "core/schema.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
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
        // Version 14 allowed duplicates. Upgrading keeps unique names and
        // numbers duplicate SimpleFIN names oldest-first.
        const auto historyMigrationPath = std::filesystem::temp_directory_path() / "hasten-connection-history.hasten";
        std::filesystem::remove(historyMigrationPath);
        {
            core::Database oldDb(core::utf8Path(historyMigrationPath));
            core::Ledger oldLedger(oldDb);
            oldDb.exec("DROP TRIGGER feed_link_log_delete; DROP TRIGGER feed_link_log_insert; "
                       "DROP TRIGGER feed_link_log_update; DROP TRIGGER feed_link_move_pending_update; "
                       "DROP TRIGGER feed_link_move_pending_insert; ALTER TABLE feed_link DROP COLUMN replaced_external_ids; "
                       "DROP INDEX feed_connection_name_unique; "
                       "ALTER TABLE feed_account_snapshot DROP COLUMN account_generation; "
                       "ALTER TABLE feed_sync DROP COLUMN account_list_complete; "
                       "ALTER TABLE feed_sync DROP COLUMN account_generation");
            core::addFeedConnection(oldLedger,
                {"legacy:history", "simplefin", "cred:history", "Daily"},
                sys_days{2026y/December/1});
            core::renameFeedConnection(oldLedger, "legacy:history", "Earlier name");
            core::renameFeedConnection(oldLedger, "legacy:history", "Daily");
            oldDb.exec("PRAGMA user_version = 14");
        }
        {
            core::Database upgradedDb(core::utf8Path(historyMigrationPath));
            core::Ledger upgradedLedger(upgradedDb);
            core::undo(upgradedLedger);
            auto name = upgradedDb.prepare("SELECT name FROM feed_connection WHERE id='legacy:history'");
            CHECK(name.step() && name.text(0) == "Earlier name");
        }
        for (const auto& entry : std::filesystem::directory_iterator(historyMigrationPath.parent_path()))
            if (entry.path().filename().string().rfind(historyMigrationPath.filename().string(), 0) == 0)
                std::filesystem::remove(entry.path());

        {
            core::Database linkDb(":memory:");
            core::Ledger linkLedger(linkDb);
            core::FeedConnection connection{"simplefin:link-scope", "simplefin", "cred:link-scope", "Link scope"};
            core::addFeedConnection(linkLedger, connection);
            linkDb.exec("INSERT INTO account(id,name,kind) VALUES"
                        "(1,'First checking','bank'),(2,'Second checking','bank'),(3,'Third checking','bank')");
            const auto today = 2026y/December/10;
            const auto reach = 2026y/September/12;
            core::linkFeedAccounts(linkLedger, connection.id,
                {{"old-a", "Old account A", core::LinkChoice::Kind::Existing, 1, {}}}, today, reach);
            CHECK(core::storeFeed(linkDb, {connection.id, {
                {"old-a", "Old account A", {{"item-a", "2026-12-01", core::Money::fromCents(-100), "A purchase", "{}"}}}
            }}) == 1);
            core::changeFeedLink(linkLedger, connection.id, "old-a", std::nullopt);
            core::linkFeedAccounts(linkLedger, connection.id,
                {{"current-b", "Current account B", core::LinkChoice::Kind::Existing, 1, {}}}, today, reach);
            CHECK(core::storeFeed(linkDb, {connection.id, {
                {"current-b", "Current account B", {
                    {"item-b", "2026-12-02", core::Money::fromCents(-200), "B purchase", "{}"},
                    {"item-ignored", "2026-12-02", core::Money::fromCents(-250), "Ignored purchase", "{}"}
                }}
            }}) == 2);
            const auto itemIgnored = linkDb.queryInt("SELECT id FROM feed_item WHERE provider_txn_id='item-ignored'");
            core::ignore(linkLedger, itemIgnored);

            core::changeFeedLink(linkLedger, connection.id, "current-b", 2);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-a'") == 1);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-b'") == 2);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-ignored'") == 2);
            CHECK(linkDb.queryInt("SELECT count(*) FROM feed_ignore WHERE feed_item_id=" + std::to_string(itemIgnored)) == 1);
            CHECK(linkDb.queryInt("SELECT count(*) FROM feed_link_pending_origin") == 2);
            core::undo(linkLedger);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-a'") == 1);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-b'") == 1);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-ignored'") == 1);
            CHECK(linkDb.queryInt("SELECT count(*) FROM feed_ignore WHERE feed_item_id=" + std::to_string(itemIgnored)) == 1);
            core::redo(linkLedger);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-a'") == 1);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-b'") == 2);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-ignored'") == 2);

            core::changeFeedLink(linkLedger, connection.id, "current-b", 3);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-a'") == 1);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-b'") == 3);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-ignored'") == 3);
            CHECK(linkDb.queryInt("SELECT count(*) FROM feed_link_pending_origin") == 2);
            core::undo(linkLedger);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-b'") == 2);
            core::redo(linkLedger);
            CHECK(linkDb.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='item-b'") == 3);
            CHECK(linkDb.queryInt("SELECT count(*) FROM feed_link_pending_origin") == 2);

            CHECK(core::storeFeed(linkDb, {connection.id, {
                {"current-b", "Current account B", {
                    {"item-c", "2026-12-03", core::Money::fromCents(-300), "B accepted", "{}"},
                    {"item-d", "2026-12-04", core::Money::fromCents(-400), "B ignored", "{}"}
                }}
            }}) == 2);
            core::changeFeedLink(linkLedger, connection.id, "current-b", 2);
            const auto itemC = linkDb.queryInt("SELECT id FROM feed_item WHERE provider_txn_id='item-c'");
            const auto itemD = linkDb.queryInt("SELECT id FROM feed_item WHERE provider_txn_id='item-d'");
            CHECK(linkDb.queryInt("SELECT count(*) FROM feed_link_pending_origin") == 4);
            core::accept(linkLedger, itemC);
            core::ignore(linkLedger, itemD);
            CHECK(linkDb.queryInt("SELECT count(*) FROM feed_link_pending_origin") == 4);
            core::changeFeedLink(linkLedger, connection.id, "current-b", std::nullopt);
            CHECK(linkDb.queryInt("SELECT count(*) FROM feed_link_pending_origin") == 0);
        }

        {
            core::Database undoLinkDb(":memory:");
            core::Ledger undoLinkLedger(undoLinkDb);
            core::FeedConnection connection{"simplefin:undo-link-chain", "simplefin", "cred:undo-link-chain", "Undo chain"};
            core::addFeedConnection(undoLinkLedger, connection);
            undoLinkDb.exec("INSERT INTO account(id,name,kind) VALUES(1,'Before','bank'),(2,'After','bank')");
            core::linkFeedAccounts(undoLinkLedger, connection.id,
                {{"account", "Checking", core::LinkChoice::Kind::Existing, 1, {}}},
                2026y/December/10, 2026y/September/12);
            CHECK(core::storeFeed(undoLinkDb, {connection.id, {{"account", "Checking", {
                {"accepted-item", "2026-12-01", core::Money::fromCents(-100), "Purchase", "{}"}
            }}}}) == 1);
            const auto acceptedItem = undoLinkDb.queryInt("SELECT id FROM feed_item WHERE provider_txn_id='accepted-item'");
            core::changeFeedLink(undoLinkLedger, connection.id, "account", 2);
            core::accept(undoLinkLedger, acceptedItem);
            CHECK(undoLinkDb.queryInt("SELECT account_id FROM feed_item WHERE id=" + std::to_string(acceptedItem)) == 2);
            core::undo(undoLinkLedger);
            CHECK(undoLinkDb.queryInt("SELECT count(*) FROM feed_match WHERE feed_item_id=" + std::to_string(acceptedItem)) == 0);
            core::undo(undoLinkLedger);
            CHECK(undoLinkDb.queryInt("SELECT account_id FROM feed_item WHERE id=" + std::to_string(acceptedItem)) == 1);
        }

        const auto migrationPath = std::filesystem::temp_directory_path() / "hasten-connection-names.hasten";
        std::filesystem::remove(migrationPath);
        {
            core::Database oldDb(core::utf8Path(migrationPath));
            core::Ledger oldLedger(oldDb);
            oldDb.exec("DROP TRIGGER feed_link_log_delete; DROP TRIGGER feed_link_log_insert; "
                       "DROP TRIGGER feed_link_log_update; DROP TRIGGER feed_link_move_pending_update; "
                       "DROP TRIGGER feed_link_move_pending_insert; ALTER TABLE feed_link DROP COLUMN replaced_external_ids; "
                       "DROP INDEX feed_connection_name_unique; "
                       "ALTER TABLE feed_account_snapshot DROP COLUMN account_generation; "
                       "ALTER TABLE feed_sync DROP COLUMN account_list_complete; "
                       "ALTER TABLE feed_sync DROP COLUMN account_generation");
            oldDb.exec("INSERT INTO feed_connection(id,kind,credential_name,created,name) VALUES"
                       "('legacy:old','simplefin','cred:old','2026-12-01T00:00:00Z','SimpleFIN'),"
                       "('legacy:unique','simplefin','cred:unique','2026-12-01T01:00:00Z','Daily'),"
                       "('legacy:reserved','simplefin','cred:reserved','2026-12-01T01:30:00Z','SimpleFIN 2'),"
                       "('legacy:middle','simplefin','cred:middle','2026-12-01T02:00:00Z','SimpleFIN'),"
                       "('legacy:new','simplefin','cred:new','2026-12-01T03:00:00Z','simplefin')");
            oldDb.exec("PRAGMA user_version = 14");
        }
        {
            core::Database upgradedDb(core::utf8Path(migrationPath));
            core::Ledger upgradedLedger(upgradedDb);
            CHECK(upgradedDb.queryInt("PRAGMA user_version") == core::kSchemaVersion);
            auto migratedNames = upgradedDb.prepare("SELECT id,name FROM feed_connection ORDER BY created");
            const std::vector<std::pair<std::string, std::string>> expectedNames{
                {"legacy:old", "SimpleFIN"}, {"legacy:unique", "Daily"}, {"legacy:reserved", "SimpleFIN 2"},
                {"legacy:middle", "SimpleFIN 3"}, {"legacy:new", "SimpleFIN 4"}
            };
            for (const auto& [id, name] : expectedNames) {
                CHECK(migratedNames.step() && migratedNames.text(0) == id && migratedNames.text(1) == name);
            }
            CHECK(!migratedNames.step());
            CHECK(upgradedDb.queryInt("SELECT count(*) FROM feed_connection WHERE name='Daily'") == 1);
            const auto firstFree = core::newFeedConnection(upgradedDb, "simplefin", "new");
            CHECK(firstFree.name == "SimpleFIN 5");
            core::addFeedConnection(upgradedLedger, firstFree, sys_days{2026y/December/5});
            CHECK(upgradedDb.queryInt("SELECT count(*) FROM feed_connection WHERE name='SimpleFIN 5'") == 1);
            core::undo(upgradedLedger);
            CHECK(upgradedDb.queryInt("SELECT count(*) FROM feed_connection WHERE id='simplefin:new'") == 0);
            core::undo(upgradedLedger);
            CHECK(upgradedDb.queryInt("SELECT count(*) FROM feed_connection WHERE id='legacy:new'") == 0);
        }
        for (const auto& entry : std::filesystem::directory_iterator(migrationPath.parent_path()))
            if (entry.path().filename().string().rfind(migrationPath.filename().string(), 0) == 0)
                std::filesystem::remove(entry.path());

        {
            core::Database undoDb(":memory:");
            core::Ledger undoLedger(undoDb);
            core::FeedConnection owner{"undo:owner", "simplefin", "cred:owner", "Reserved name"};
            core::FeedConnection other{"undo:other", "simplefin", "cred:other", "Other name"};
            core::addFeedConnection(undoLedger, owner, sys_days{2026y/December/1});
            core::addFeedConnection(undoLedger, other, sys_days{2026y/December/2});
            core::renameFeedConnection(undoLedger, owner.id, "Temporary name");
            undoDb.exec("UPDATE session_state SET logging=0; UPDATE feed_connection SET name='Reserved name' WHERE id='undo:other'; UPDATE session_state SET logging=1");
            bool undoRefused = false;
            try { core::undo(undoLedger); }
            catch (const std::runtime_error& error) {
                undoRefused = std::string(error.what()).find("can't be undone") != std::string::npos;
            }
            CHECK(undoRefused);
            CHECK(undoDb.queryInt("SELECT count(*) FROM feed_connection WHERE name='Temporary name'") == 1);
            CHECK(undoDb.queryInt("SELECT count(*) FROM feed_connection WHERE name='Reserved name'") == 1);
        }

        {
            core::Database lifecycleDb(":memory:");
            core::Ledger lifecycleLedger(lifecycleDb);
            core::FeedConnection connection{"simplefin:lifecycle", "simplefin", "cred:lifecycle", "Lifecycle"};
            core::addFeedConnection(lifecycleLedger, connection, sys_days{2026y/December/1});
            lifecycleDb.exec("INSERT INTO account(id,name,kind) VALUES(1,'Fictional checking','bank'),(2,'Fictional savings','bank')");
            core::FeedBatch initial{connection.id, {
                {"old-id", "Fictional Checking x1111", {}, "Sample Bank", std::nullopt, {}},
                {"still-id", "Fictional Savings x2222", {}, "Sample Bank", std::nullopt, {}}
            }, {}, true};
            core::storeDownload(lifecycleDb, initial, sys_days{2026y/December/2});
            core::linkFeedAccounts(lifecycleLedger, connection.id,
                {{"old-id", "Fictional Checking x1111", core::LinkChoice::Kind::Existing, 1, {}},
                 {"still-id", "Fictional Savings x2222", core::LinkChoice::Kind::Existing, 2, {}}},
                2026y/December/2, 2026y/September/4);

            core::FeedBatch partial{connection.id, {
                {"replacement-id", "Fictional Checking x1234", {}, "Sample Bank", std::nullopt, {}}
            }, {}, false};
            const auto partialResult = core::storeDownload(lifecycleDb, partial, sys_days{2026y/December/3});
            CHECK(partialResult.staleLinks.empty());

            auto completeAccounts = partial.accounts;
            completeAccounts.push_back({"still-id", "Fictional Savings x2222", {}, "Sample Bank", std::nullopt, {}});
            core::FeedBatch complete{connection.id, completeAccounts, {}, true};
            const auto appeared = core::storeDownload(lifecycleDb, complete, sys_days{2026y/December/4});
            CHECK(appeared.staleLinks.size() == 1 && appeared.staleLinks.front().externalId == "old-id");
            CHECK(lifecycleDb.queryInt("SELECT count(*) FROM feed_link WHERE external_account_id='old-id'") == 1);
            const auto staleLinks = core::feedAccountLinks(lifecycleDb, connection.id);
            CHECK(staleLinks.size() == 2 && staleLinks.front().stale && !staleLinks.back().stale);
            const auto downloadInfo = core::feedAccountDownloadInfos(lifecycleDb, 1);
            CHECK(downloadInfo.size() == 1 && downloadInfo.front().stale);
            CHECK(downloadInfo.front().lastSeen == "2026-12-02T00:00:00Z");
            CHECK(downloadInfo.front().lastDownload == "2026-12-04T00:00:00Z");
            const auto stillReported = core::feedAccountDownloadInfos(lifecycleDb, 2);
            CHECK(stillReported.size() == 1 && !stillReported.front().stale);
            CHECK(stillReported.front().lastSeen == "2026-12-04T00:00:00Z");
            const auto repeated = core::storeDownload(lifecycleDb, complete, sys_days{2026y/December/5});
            CHECK(repeated.staleLinks.empty());

            core::FeedBatch reappeared{connection.id, {
                {"old-id", "Fictional Checking x1111", {}, "Sample Bank", std::nullopt, {}},
                {"replacement-id", "Fictional Checking x1234", {}, "Sample Bank", std::nullopt, {}},
                {"still-id", "Fictional Savings x2222", {}, "Sample Bank", std::nullopt, {}}
            }, {}, true};
            const auto returned = core::storeDownload(lifecycleDb, reappeared, sys_days{2026y/December/6});
            CHECK(returned.staleLinks.empty());
            CHECK(returned.newAccounts == (std::vector<std::string>{"replacement-id"}));
            CHECK(!core::feedAccountLinks(lifecycleDb, connection.id).front().stale);

            core::FeedBatch empty{connection.id, {}, {}, true};
            const auto emptyResult = core::storeDownload(lifecycleDb, empty, sys_days{2026y/December/7});
            CHECK(emptyResult.staleLinks.empty());
            CHECK(!core::feedAccountLinks(lifecycleDb, connection.id).front().stale);
        }

        {
            core::Database cacheDb(":memory:");
            core::Ledger cacheLedger(cacheDb);
            core::FeedConnection connection{"simplefin:cached-link", "simplefin", "cred:cached-link", "Cached link"};
            core::addFeedConnection(cacheLedger, connection);
            cacheDb.exec("INSERT INTO account(id,name,kind) VALUES(1,'Cached checking','bank')");
            core::FeedBatch firstList{connection.id, {
                {"seed", "Seed savings", {}, "Sample Bank", std::nullopt, {}}
            }, {}, true};
            core::storeDownload(cacheDb, firstList);
            core::FeedBatch currentList{connection.id, {
                {"seed", "Seed savings", {}, "Sample Bank", std::nullopt, {}},
                {"other", "Other savings", {}, "Sample Bank", std::nullopt, {}}
            }, {}, true};
            core::storeDownload(cacheDb, currentList);
            core::storeDownload(cacheDb, currentList);
            core::FeedBatch cached{connection.id, {
                {"cached-new", "Cached checking x1234", {}, "Sample Bank", std::nullopt, {}}
            }};
            core::linkFeedAccounts(cacheLedger, connection.id,
                {{"cached-new", "Cached checking x1234", core::LinkChoice::Kind::Existing, 1, {}}},
                2026y/December/4, 2026y/September/6, &cached);
            const auto links = core::feedAccountLinks(cacheDb, connection.id);
            CHECK(links.size() == 1 && links.front().externalId == "cached-new" && !links.front().stale);
            CHECK(cacheDb.queryInt("SELECT account_generation FROM feed_account_snapshot WHERE provider='simplefin:cached-link' AND external_account_id='cached-new'") == 3);
        }

        {
            core::Database snapshotDb(":memory:");
            core::Ledger snapshotLedger(snapshotDb);
            core::FeedConnection connection{"simplefin:snapshots", "simplefin", "cred:snapshots", "Snapshots"};
            core::addFeedConnection(snapshotLedger, connection);
            snapshotDb.exec("INSERT INTO account(id,name,kind) VALUES(1,'Linked checking','bank')");
            core::FeedBatch initial{connection.id, {
                {"linked", "Linked checking x1111", {}, "Sample Bank", std::nullopt, {}},
                {"ignored", "Ignored savings x2222", {}, "Sample Bank", std::nullopt, {}},
                {"pending", "Pending savings x3333", {}, "Sample Bank", std::nullopt, {}},
                {"also-pending", "Other savings x4444", {}, "Sample Bank", std::nullopt, {}}
            }, {}, true};
            core::storeDownload(snapshotDb, initial);
            core::linkFeedAccounts(snapshotLedger, connection.id,
                {{"linked", "Linked checking x1111", core::LinkChoice::Kind::Existing, 1, {}},
                 {"ignored", "Ignored savings x2222", core::LinkChoice::Kind::Ignore, 0, {}}},
                2026y/December/2, 2026y/September/4);

            core::FeedBatch partial{connection.id, {
                {"replacement", "Replacement savings x5555", {}, "Sample Bank", std::nullopt, {}}
            }, {}, false};
            core::storeDownload(snapshotDb, partial);
            CHECK(snapshotDb.queryInt("SELECT count(*) FROM feed_account_snapshot WHERE provider='simplefin:snapshots'") == 5);

            core::FeedBatch complete{connection.id, partial.accounts, {}, true};
            core::storeDownload(snapshotDb, complete);
            CHECK(snapshotDb.queryInt("SELECT count(*) FROM feed_account_snapshot WHERE provider='simplefin:snapshots'") == 3);
            CHECK(snapshotDb.queryInt("SELECT count(*) FROM feed_account_snapshot WHERE provider='simplefin:snapshots' AND external_account_id IN ('linked','ignored','replacement')") == 3);
            CHECK(core::savedFeedAccounts(snapshotDb, connection.id).size() == 3);

            core::recordFeedFailure(snapshotDb, connection.id, core::FeedFailure::DownloadFailed);
            CHECK(snapshotDb.queryInt("SELECT count(*) FROM feed_account_snapshot WHERE provider='simplefin:snapshots'") == 3);

            core::FeedBatch returned{connection.id, {
                {"linked", "Linked checking x1111", {}, "Sample Bank", std::nullopt, {}},
                {"ignored", "Ignored savings x2222", {}, "Sample Bank", std::nullopt, {}},
                {"replacement", "Replacement savings x5555", {}, "Sample Bank", std::nullopt, {}}
            }, {}, true};
            const auto reappeared = core::storeDownload(snapshotDb, returned);
            CHECK(reappeared.newAccounts == (std::vector<std::string>{"replacement"}));
            CHECK(snapshotDb.queryInt("SELECT count(*) FROM feed_account_snapshot WHERE provider='simplefin:snapshots'") == 3);

            core::FeedBatch empty{connection.id, {}, {}, true};
            core::storeDownload(snapshotDb, empty);
            CHECK(snapshotDb.queryInt("SELECT count(*) FROM feed_account_snapshot WHERE provider='simplefin:snapshots'") == 2);
            CHECK(snapshotDb.queryInt("SELECT count(*) FROM feed_account_snapshot WHERE provider='simplefin:snapshots' AND external_account_id IN ('linked','ignored')") == 2);
        }

        {
            core::Database countDb(":memory:");
            core::Ledger countLedger(countDb);
            core::FeedConnection connection{"simplefin:count", "simplefin", "cred:count", "Count"};
            core::addFeedConnection(countLedger, connection);
            auto countInfo = info(countDb, connection.id);
            CHECK(!countInfo.accountsKnown && countInfo.undecided == 0);

            core::FeedBatch empty{connection.id, {}, {}, true};
            core::storeDownload(countDb, empty);
            countInfo = info(countDb, connection.id);
            CHECK(countInfo.accountsKnown && countInfo.undecided == 0);

            core::FeedBatch populated{connection.id, {
                {"new-account", "New savings x1234", {}, "Sample Bank", std::nullopt, {}}
            }, {}, true};
            core::storeDownload(countDb, populated);
            countInfo = info(countDb, connection.id);
            CHECK(countInfo.accountsKnown && countInfo.undecided == 1);
        }

        core::Database db(":memory:");
        core::Ledger ledger(db);
        core::FeedConnection first{"simplefin:main", "simplefin", "credential:main", "Everyday"};
        core::FeedConnection second{"simplefin:closed", "simplefin", "credential:closed", "Travel"};
        const auto when = sys_days{2026y/December/1};
        core::addFeedConnection(ledger, first, when);
        core::addFeedConnection(ledger, second, when + hours{1});

        CHECK(info(db, first.id).connection.name == "Everyday");
        bool addDuplicateRejected = false;
        try { core::addFeedConnection(ledger, {"simplefin:duplicate", "simplefin", "credential:duplicate", " eVERYday "}, when + hours{2}); }
        catch (const std::invalid_argument& error) {
            addDuplicateRejected = std::string(error.what()).find("already") != std::string::npos;
        }
        CHECK(addDuplicateRejected && core::feedConnections(db).size() == 2);
        bool duplicateRejected = false;
        try { core::renameFeedConnection(ledger, first.id, "  tRAVEL  "); }
        catch (const std::invalid_argument& error) {
            duplicateRejected = std::string(error.what()).find("already") != std::string::npos;
        }
        CHECK(duplicateRejected && info(db, first.id).connection.name == "Everyday");
        core::renameFeedConnection(ledger, second.id, " travel ");
        CHECK(info(db, second.id).connection.name == "travel");
        core::undo(ledger);
        CHECK(info(db, second.id).connection.name == "Travel");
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

        const auto details = core::feedAccountDownloadInfos(db, 1);
        CHECK(details.size() == 1 && details.front().connection.id == first.id &&
              details.front().connection.name == "Main checking");
        CHECK(details.front().externalAccountName == "Everyday Checking" &&
              details.front().externalAccountId == "linked");
        CHECK(details.front().startDate == "2026-09-04" &&
              details.front().lastSeen == "2026-12-02T04:05:06Z" &&
              details.front().lastDownload == "2026-12-02T04:05:06Z");
        CHECK(details.front().connection.active && details.front().lastFailure == core::FeedFailure::None);
        CHECK(core::feedAccountDownloadInfos(db, 2).empty());

        auto summary = info(db, first.id);
        CHECK(summary.linked == 1 && summary.ignored == 1 && summary.undecided == 1);
        const auto accounts = core::savedFeedAccounts(db, first.id);
        CHECK(accounts.size() == 3);
        const auto linked = std::find_if(accounts.begin(), accounts.end(), [](const auto& account) {
            return account.externalId == "linked";
        });
        CHECK(linked != accounts.end() && linked->institution == "Harbor Credit Union" &&
              linked->balance == core::Money::fromCents(12345));

        // Repairing a link previews its effect, moves only pending rows, and
        // remains one undoable change, even when the destination is closed.
        db.exec("INSERT INTO account(id,name,kind,closed) VALUES(2,'Closed reserve','bank',1),(3,'Shared travel','bank',0)");
        CHECK(core::linkFeedAccounts(ledger, second.id,
            {{"travel-link", "Travel checking", core::LinkChoice::Kind::Existing, 3, {}}}, today, reach) == 1);
        core::FeedAccount withItem{"linked", "Everyday Checking", {
            {"move-1", "2026-12-01", core::Money::fromCents(-500), "Market", "{}"},
            {"matched-1", "2026-12-01", core::Money::fromCents(-700), "Rent", "{}"}
        }};
        CHECK(core::storeFeed(db, {first.id, {withItem}}) == 2);
        db.exec("INSERT INTO category(id,name,kind) VALUES(1,'Housing','expense');"
                "INSERT INTO txn(id,account_id,date,payee,cleared) VALUES(999,1,'2026-12-01','Rent',2);"
                "INSERT INTO split(id,txn_id,seq,category_id,amount) VALUES(999,999,0,1,-700);"
                "INSERT INTO reconciliation(id,account_id,statement_date,ending_balance) VALUES(1,1,'2026-12-01',-700);"
                "INSERT INTO feed_match(feed_item_id,txn_id) SELECT id,999 FROM feed_item WHERE provider_txn_id='matched-1'");
        const auto crossConnection = core::previewFeedLinkChange(db, first.id, "linked", 3);
        CHECK(crossConnection.otherConnections == (std::vector<std::string>{"Travel"}));
        core::changeFeedLink(ledger, first.id, "linked", 3);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='move-1'") == 3);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='matched-1'") == 1);
        CHECK(db.queryInt("SELECT account_id FROM txn WHERE id=999 AND cleared=2") == 1);
        CHECK(db.queryInt("SELECT account_id FROM reconciliation WHERE id=1") == 1);
        CHECK(core::storeFeed(db, {first.id, {withItem}}) == 0);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item WHERE provider='simplefin:main'") == 2);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT account_id FROM feed_link WHERE provider='simplefin:main' AND external_account_id='linked'") == 1);
        const auto preview = core::previewFeedLinkChange(db, first.id, "linked", 2);
        CHECK(preview.fromAccount == "Fictional checking" && preview.toAccount == "Closed reserve");
        CHECK(preview.pending == 1 && preview.matched == 1 && preview.destinationClosed);
        core::changeFeedLink(ledger, first.id, "linked", 2);
        CHECK(db.queryInt("SELECT account_id FROM feed_link WHERE provider='simplefin:main' AND external_account_id='linked'") == 2);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='move-1'") == 2);
        CHECK(core::storeFeed(db, {first.id, {withItem}}) == 0);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item WHERE provider='simplefin:main'") == 2);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT account_id FROM feed_link WHERE provider='simplefin:main' AND external_account_id='linked'") == 1);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='move-1'") == 1);
        core::redo(ledger);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='move-1'") == 2);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='matched-1'") == 1);

        core::changeFeedLink(ledger, first.id, "linked", 2, std::string("replacement-id"));
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin:main' AND external_account_id='replacement-id' AND account_id=2") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item WHERE provider_txn_id='move-1' AND external_account_id='linked'") == 1);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin:main' AND external_account_id='linked'") == 1);
        core::redo(ledger);
        core::changeFeedLink(ledger, first.id, "replacement-id", 3);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='move-1'") == 3);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='move-1'") == 2);

        bool refusedConflict = false;
        db.exec("INSERT INTO feed_conflict(feed_item_id,external_account_id,posted,amount,description,raw,received) "
                "SELECT id,'other-id','2026-12-01',-500,'Market','{}','2026-12-02T00:00:00Z' "
                "FROM feed_item WHERE provider_txn_id='move-1'");
        try { core::changeFeedLink(ledger, first.id, "replacement-id", 1); }
        catch (const std::invalid_argument&) { refusedConflict = true; }
        CHECK(refusedConflict);
        core::changeFeedLink(ledger, first.id, "replacement-id", std::nullopt);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin:main' AND external_account_id='replacement-id'") == 0);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='move-1'") == 2);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin:main' AND external_account_id='replacement-id'") == 1);
        core::redo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin:main' AND external_account_id='replacement-id'") == 0);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin:main' AND external_account_id='replacement-id'") == 1);

        // Pending rows survive unlinking, then follow a later link to a new
        // local account. Undoing and redoing that relink restores their owner.
        CHECK(core::linkFeedAccounts(ledger, first.id,
            {{"cycle-link", "Everyday Checking", core::LinkChoice::Kind::Existing, 1, {}}}, today, reach) == 1);
        const core::FeedBatch cycleBatch{first.id, {{"cycle-link", "Everyday Checking", {
            {"cycle-transaction", "2026-12-02", core::Money::fromCents(-25), "Cafe", "{}"}
        }}}};
        CHECK(core::storeFeed(db, cycleBatch) == 1);
        core::changeFeedLink(ledger, first.id, "cycle-link", std::nullopt);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='cycle-transaction'") == 1);
        CHECK(core::linkFeedAccounts(ledger, first.id,
            {{"cycle-link", "Everyday Checking", core::LinkChoice::Kind::Existing, 3, {}}}, today, reach) == 1);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='cycle-transaction'") == 3);
        CHECK(core::storeFeed(db, cycleBatch) == 0);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item WHERE provider_txn_id='cycle-transaction'") == 1);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='cycle-transaction'") == 1);
        core::redo(ledger);
        CHECK(db.queryInt("SELECT account_id FROM feed_item WHERE provider_txn_id='cycle-transaction'") == 3);
        CHECK(core::storeFeed(db, cycleBatch) == 0);

        core::FeedConnection health{"simplefin:health", "simplefin", "credential:health", "Health"};
        core::FeedConnection ambiguousHealth{"simplefin:ambiguous-health", "simplefin", "credential:ambiguous-health", "Other health"};
        core::FeedConnection education{"simplefin:education", "simplefin", "credential:education", "Education"};
        core::addFeedConnection(ledger, health, when + hours{2});
        core::addFeedConnection(ledger, ambiguousHealth, when + hours{3});
        core::addFeedConnection(ledger, education, when + hours{4});
        db.exec("INSERT INTO account(id,name,kind,tax_treatment) VALUES"
                "(4,'Family HSA primary','investment','tax_free'),(5,'Family HSA backup','investment','tax_free'),"
                "(6,'Family HSA account one','investment','tax_free'),(7,'Family HSA account two','investment','tax_free'),"
                "(8,'529 Plan account x3333','investment','tax_free'),"
                "(10,'Retirement 529 College Plan x4444','investment','tax_free')");
        CHECK(core::linkFeedAccounts(ledger, health.id,
            {{"old-hsa-primary", "Family HSA primary x1111", core::LinkChoice::Kind::Existing, 4, {}},
             {"old-hsa-backup", "Family HSA backup x2222", core::LinkChoice::Kind::Existing, 5, {}}}, today, reach) == 2);
        CHECK(core::linkFeedAccounts(ledger, ambiguousHealth.id,
            {{"old-hsa-one", "Family HSA account one", core::LinkChoice::Kind::Existing, 6, {}},
             {"old-hsa-two", "Family HSA account two", core::LinkChoice::Kind::Existing, 7, {}}}, today, reach) == 2);
        CHECK(core::linkFeedAccounts(ledger, education.id,
            {{"old-529", "529 Plan x3333", core::LinkChoice::Kind::Existing, 8, {}},
             {"old-529-second", "Retirement 529 College Plan x4444", core::LinkChoice::Kind::Existing, 10, {}}}, today, reach) == 2);
        core::storeDownload(db, {health.id, {
            {"old-hsa-primary", "Family HSA primary x1111", {
                {"hsa-duplicate", "2026-12-01", core::Money::fromCents(-100), "Contribution", "{}"}
            }, "Fictional Trust", core::Money::fromCents(100000), "2026-12-01"},
            {"old-hsa-backup", "Family HSA backup x2222", {}, "Fictional Trust", core::Money::fromCents(200000), "2026-12-01"}
        }});
        core::storeDownload(db, {ambiguousHealth.id, {
            {"old-hsa-one", "Family HSA account one", {}, "Fictional Trust", core::Money::fromCents(100000), "2026-12-01"},
            {"old-hsa-two", "Family HSA account two", {}, "Fictional Trust", core::Money::fromCents(100000), "2026-12-01"}
        }});
        core::storeDownload(db, {education.id, {
            {"old-529", "529 Plan x3333", {}, "Fictional Trust", core::Money::fromCents(300000), "2026-12-01"},
            {"old-529-second", "Retirement 529 College Plan x4444", {}, "Fictional Trust", core::Money::fromCents(400000), "2026-12-01"}
        }});
        const auto replacements = core::suggestFeedLinkReplacements(db, health.id, {
            {"new-hsa-primary", "Family HSA primary x9999", {}, "Fictional Trust", core::Money::fromCents(100000), "2026-12-02"},
            {"old-hsa-backup", "Family HSA backup x2222", {}, "Fictional Trust", core::Money::fromCents(200000), "2026-12-02"}
        });
        CHECK(replacements.size() == 1 && replacements.front().oldExternalId == "old-hsa-primary" &&
              replacements.front().newExternalId == "new-hsa-primary" && replacements.front().accountId == 4);
        core::changeFeedLink(ledger, health.id, replacements.front().oldExternalId,
                             replacements.front().accountId, replacements.front().newExternalId);
        const core::FeedBatch replacementBatch{health.id, {
            {"new-hsa-primary", "Family HSA primary x9999", {
                {"hsa-duplicate", "2026-12-01", core::Money::fromCents(-100), "Contribution", "{}"}
            }, "Fictional Trust", core::Money::fromCents(100000), "2026-12-02"}
        }};
        core::storeDownload(db, replacementBatch);
        core::storeDownload(db, replacementBatch);
        CHECK(db.queryInt("SELECT count(*) FROM feed_item WHERE provider='simplefin:health' AND provider_txn_id='hsa-duplicate'") == 1);
        CHECK(db.queryInt("SELECT count(*) FROM feed_conflict c JOIN feed_item f ON f.id=c.feed_item_id "
                          "WHERE f.provider='simplefin:health' AND f.provider_txn_id='hsa-duplicate'") == 1);
        core::undo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin:health' AND external_account_id='old-hsa-primary'") == 1);
        core::redo(ledger);
        CHECK(db.queryInt("SELECT count(*) FROM feed_link WHERE provider='simplefin:health' AND external_account_id='new-hsa-primary'") == 1);
        const auto ambiguous = core::suggestFeedLinkReplacements(db, ambiguousHealth.id, {
            {"new-hsa", "Family HSA account new", {}, "Fictional Trust", core::Money::fromCents(100000), "2026-12-02"}
        });
        CHECK(ambiguous.empty());
        const auto differentSubtype = core::suggestFeedLinkReplacements(db, education.id, {
            {"new-roth", "Roth IRA x3333", {}, "Fictional Trust", core::Money::fromCents(100000), "2026-12-02"}
        });
        CHECK(differentSubtype.empty());
        const auto educationReplacements = core::suggestFeedLinkReplacements(db, education.id, {
            {"new-529-a", "Cedar College Education 529 Plan x3333", {}, "Fictional Trust", core::Money::fromCents(300000), "2026-12-02"},
            {"new-529-b", "Cedar Retirement 529 Plan x4444", {}, "Fictional Trust", core::Money::fromCents(400000), "2026-12-02"}
        });
        CHECK(educationReplacements.size() == 2);
        CHECK(educationReplacements[0].oldExternalId == "old-529" && educationReplacements[0].newExternalId == "new-529-a");
        CHECK(educationReplacements[1].oldExternalId == "old-529-second" && educationReplacements[1].newExternalId == "new-529-b");
        const auto tiedEducation = core::suggestFeedLinkReplacements(db, education.id, {
            {"new-529-tie-a", "529 Plan x3333", {}, "Fictional Trust", core::Money::fromCents(300000), "2026-12-02"},
            {"new-529-tie-b", "529 Plan x3333", {}, "Fictional Trust", core::Money::fromCents(300000), "2026-12-02"}
        });
        CHECK(tiedEducation.empty());

        core::recordFeedFailure(db, first.id, core::FeedFailure::DownloadFailed);
        CHECK(info(db, first.id).lastFailure == core::FeedFailure::DownloadFailed);
        CHECK(info(db, second.id).connection.name == "Travel" && info(db, second.id).connection.active);
        core::disconnectFeed(ledger, second, [](const auto&) {});
        CHECK(!info(db, second.id).connection.active);
        ledger.write([](core::Database& file) {
            file.exec("INSERT INTO account(id,name,kind) VALUES(9,'Legacy linked account','bank')");
            file.exec("INSERT INTO feed_link(provider,external_account_id,account_id,start_date) "
                      "VALUES('simplefin:closed','legacy-account',9,'2026-01-01')");
        });
        const auto legacyDetails = core::feedAccountDownloadInfos(db, 9);
        CHECK(legacyDetails.size() == 1 && legacyDetails.front().externalAccountName.empty() &&
              !legacyDetails.front().connection.active);
        CHECK(core::feedConnections(db).size() == 5);
        CHECK(ledger.violations().empty());
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}

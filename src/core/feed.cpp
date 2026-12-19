// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/feed.h"

#include "core/balances.h"
#include "core/database.h"
#include "core/ledger.h"
#include "core/simplefin.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <limits>
#include <map>
#include <tuple>
#include <set>
#include <stdexcept>

namespace core {
namespace {

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::chrono::sys_days dayOf(const std::string& iso)
{
    const auto year = std::stoi(iso.substr(0, 4));
    const auto month = std::stoi(iso.substr(5, 2));
    const auto day = std::stoi(iso.substr(8, 2));
    return std::chrono::sys_days{std::chrono::year_month_day{std::chrono::year{year}, std::chrono::month{static_cast<unsigned>(month)},
                                                              std::chrono::day{static_cast<unsigned>(day)}}};
}

// YYYY-MM-DD naming a day that exists, leap days included.
bool realDate(const std::string& iso)
{
    return parseIsoDate(iso).has_value();
}

bool validIso(const std::string& iso)
{
    return parseIsoDate(iso).has_value();
}

std::optional<std::string> reconciledThrough(Database& db, std::int64_t accountId, const std::string& today)
{
    auto statement = db.prepare("SELECT max(statement_date) FROM reconciliation WHERE account_id=?1");
    statement.bind(1, accountId);
    statement.step();
    if (!statement.isNull(0))
        return statement.text(0);
    auto txn = db.prepare("SELECT max(date) FROM txn WHERE account_id=?1 AND void=0 AND cleared=2 AND date<=?2");
    txn.bind(1, accountId).bind(2, today);
    txn.step();
    if (txn.isNull(0))
        return std::nullopt;
    return txn.text(0);
}

} // namespace

namespace {
std::string isoUtc(std::chrono::system_clock::time_point when);
std::size_t storeItems(Database& db, const FeedBatch& batch,
                       std::chrono::system_clock::time_point when = std::chrono::system_clock::now(), StoreResult* stats = nullptr);
}

std::size_t storeFeed(Database& db, const FeedBatch& batch)
{
    Transaction transaction(db);
    const std::size_t added = storeItems(db, batch);
    transaction.commit();
    return added;
}

namespace {
// Inside the caller's transaction.
std::size_t storeItems(Database& db, const FeedBatch& batch, std::chrono::system_clock::time_point when, StoreResult* stats)
{
    if (batch.provider.empty())
        throw std::invalid_argument("Missing feed provider");

    auto insert = db.prepare(
        "INSERT INTO feed_item(account_id, provider, provider_txn_id, posted, amount, description, raw, external_account_id) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(account_id, provider, provider_txn_id) DO NOTHING");
    auto conflict = db.prepare(
        "INSERT INTO feed_conflict(feed_item_id,external_account_id,posted,amount,description,raw,received) "
        "SELECT id,?8,?4,?5,?6,?7,?9 FROM effective_feed_item WHERE account_id=?1 AND provider=?2 AND provider_txn_id=?3 "
        "AND (posted<>?4 OR amount<>?5 OR description<>?6 OR external_account_id<>?8) ON CONFLICT DO NOTHING");
    const auto received = isoUtc(when);
    const std::string today = received.substr(0, 10);
    const std::string reach = isoDate(std::chrono::year_month_day{
        dayOf(today) - std::chrono::days{kSimpleFinReachDays - 1}});
    auto link = db.prepare("SELECT account_id, start_date FROM feed_link WHERE provider = ?1 AND external_account_id = ?2");
    auto elsewhere = db.prepare("SELECT 1 FROM feed_item WHERE provider=?1 AND provider_txn_id=?2 "
                                "AND external_account_id=?3 AND account_id<>?4 LIMIT 1");
    std::map<std::int64_t, std::optional<std::string>> reconciled;
    std::size_t added = 0;
    for (const auto& account : batch.accounts) {
        if (account.externalId.empty())
            throw std::invalid_argument("Missing feed account ID");
        link.reset();
        link.bind(1, batch.provider).bind(2, account.externalId);
        if (!link.step())
            continue;
        const std::int64_t accountId = link.integer(0);
        const std::string start = link.text(1);
        link.reset();
        for (const auto& item : account.items) {
            if (item.transactionId.empty())
                throw std::invalid_argument("Missing feed transaction ID");
            if (!realDate(item.posted))
                throw std::invalid_argument("A downloaded transaction has a date that isn't a real YYYY-MM-DD day.");
            if (item.posted < start) { // Dates are YYYY-MM-DD, so text order is date order.
                if (stats) {
                    auto point = reconciled.find(accountId);
                    if (point == reconciled.end())
                        point = reconciled.emplace(accountId, reconciledThrough(db, accountId, today)).first;
                    if (item.posted >= reach && (!point->second || item.posted > *point->second)) {
                        auto& skipped = stats->skippedByAccount[accountId];
                        ++skipped.count;
                        if (skipped.earliestDate.empty() || item.posted < skipped.earliestDate)
                            skipped.earliestDate = item.posted;
                    }
                }
                continue;
            }
            // A corrected local link must not re-import an already matched
            // transaction from the same provider account under its new
            // local account. Other accounts' IDs stay independent.
            elsewhere.reset();
            elsewhere.bind(1, batch.provider).bind(2, item.transactionId).bind(3, account.externalId).bind(4, accountId);
            if (elsewhere.step()) continue;
            const auto bindItem = [&](Statement& q) {
                q.bind(1, accountId).bind(2, batch.provider).bind(3, item.transactionId)
                    .bind(4, item.posted).bind(5, item.amount.cents()).bind(6, item.description)
                    .bind(7, item.raw).bind(8, account.externalId);
            };
            bindItem(insert);
            insert.run();
            if (db.changes() != 0) {
                ++added;
                if (stats)
                    ++stats->byAccount[accountId];
            } else {
                bindItem(conflict);
                conflict.bind(9, received).run();
            }
        }
    }
    return added;
}
} // namespace

namespace {
std::string isoUtc(std::chrono::system_clock::time_point when)
{
    const std::time_t seconds = std::chrono::system_clock::to_time_t(when);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    char text[32];
    std::strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return text;
}

void requireConnection(Database& db, const std::string& provider)
{
    auto query = db.prepare("SELECT 1 FROM feed_connection WHERE id = ?1 AND disconnected IS NULL");
    query.bind(1, provider);
    if (!query.step())
        throw std::invalid_argument("The ledger has no connection to download through: connect again.");
}
} // namespace

std::optional<FeedConnection> latestFeedConnection(Database& db)
{
    auto query = db.prepare("SELECT id, kind, credential_name, name FROM feed_connection WHERE disconnected IS NULL ORDER BY created DESC, rowid DESC LIMIT 1");
    if (!query.step())
        return std::nullopt;
    return FeedConnection{query.text(0), query.text(1), query.text(2), query.text(3), true};
}

std::vector<FeedRequest> feedRequests(Database& db, Date today)
{
    using namespace std::chrono;
    const sys_days end(today);
    const auto reach = end - days{kSimpleFinReachDays - 1};
    std::vector<FeedRequest> requests;
    auto q = db.prepare("SELECT c.id,c.kind,c.credential_name,c.name,max(f.posted),"
                        "min(CASE WHEN NOT EXISTS (SELECT 1 FROM effective_feed_item gap WHERE gap.provider=l.provider "
                        "AND gap.account_id=l.account_id AND gap.posted>=l.start_date) THEN l.start_date END) "
                        "FROM feed_connection c LEFT JOIN feed_link l ON l.provider=c.id "
                        "LEFT JOIN effective_feed_item f ON f.provider=c.id AND f.account_id=l.account_id "
                        "WHERE c.disconnected IS NULL GROUP BY c.id ORDER BY c.created DESC,c.rowid DESC");
    while (q.step()) {
        auto start = end - days{kSimpleFinWindowDays - 1};
        if (!q.isNull(4))
            start = dayOf(q.text(4)) - days{7};
        if (!q.isNull(5))
            start = std::min(start, dayOf(q.text(5)));
        requests.push_back({{q.text(0), q.text(1), q.text(2), q.text(3), true}, Date{std::clamp(start, reach, end)}, today});
    }
    return requests;
}

std::vector<FeedConnectionInfo> feedConnections(Database& db)
{
    std::vector<FeedConnectionInfo> result;
    auto query = db.prepare(
        "SELECT c.id,c.kind,c.credential_name,c.name,c.disconnected,coalesce(s.last_download,''),coalesce(e.failure,''),"
        "(SELECT count(*) FROM feed_link l WHERE l.provider=c.id),"
        "(SELECT count(*) FROM feed_account_ignore i WHERE i.provider=c.id),"
        "(SELECT count(*) FROM feed_account_snapshot a WHERE a.provider=c.id "
        "AND NOT EXISTS(SELECT 1 FROM feed_link l WHERE l.provider=c.id AND l.external_account_id=a.external_account_id) "
        "AND NOT EXISTS(SELECT 1 FROM feed_account_ignore i WHERE i.provider=c.id AND i.external_account_id=a.external_account_id)),"
        "coalesce(s.account_generation,0)>0 "
        "FROM feed_connection c LEFT JOIN feed_sync s ON s.provider=c.id "
        "LEFT JOIN feed_sync_failure e ON e.provider=c.id ORDER BY c.created DESC,c.rowid DESC");
    while (query.step()) {
        FeedConnectionInfo info;
        info.connection = {query.text(0), query.text(1), query.text(2), query.text(3), query.isNull(4)};
        info.lastDownload = query.text(5);
        const auto failure = query.text(6);
        if (failure == "needs_sign_in") info.lastFailure = FeedFailure::NeedsSignIn;
        else if (failure == "download_failed") info.lastFailure = FeedFailure::DownloadFailed;
        info.linked = static_cast<std::size_t>(query.integer(7));
        info.ignored = static_cast<std::size_t>(query.integer(8));
        info.undecided = static_cast<std::size_t>(query.integer(9));
        info.accountsKnown = query.integer(10) != 0;
        result.push_back(std::move(info));
    }
    return result;
}

std::vector<FeedAccountDownloadInfo> feedAccountDownloadInfos(Database& db, std::int64_t accountId)
{
    std::vector<FeedAccountDownloadInfo> result;
    auto query = db.prepare(
        "SELECT c.id,c.kind,c.credential_name,c.name,c.disconnected IS NULL,coalesce(s.name,''),"
        "l.external_account_id,l.start_date,coalesce(s.last_seen,''),coalesce(d.last_download,''),coalesce(f.failure,''),"
        "coalesce(d.account_list_complete=1 AND EXISTS(SELECT 1 FROM feed_account_snapshot current "
        "WHERE current.provider=l.provider AND current.account_generation=d.account_generation) AND "
        "(s.external_account_id IS NULL OR s.account_generation<d.account_generation),0) "
        "FROM feed_link l JOIN feed_connection c ON c.id=l.provider "
        "LEFT JOIN feed_account_snapshot s ON s.provider=l.provider AND s.external_account_id=l.external_account_id "
        "LEFT JOIN feed_sync d ON d.provider=c.id "
        "LEFT JOIN feed_sync_failure f ON f.provider=c.id "
        "WHERE l.account_id=?1 ORDER BY c.created DESC,c.rowid DESC");
    query.bind(1, accountId);
    while (query.step()) {
        FeedAccountDownloadInfo info;
        info.connection = {query.text(0), query.text(1), query.text(2), query.text(3), query.integer(4) != 0};
        info.externalAccountName = query.text(5);
        info.externalAccountId = query.text(6);
        info.startDate = query.text(7);
        info.lastSeen = query.text(8);
        info.lastDownload = query.text(9);
        const auto failure = query.text(10);
        if (failure == "needs_sign_in") info.lastFailure = FeedFailure::NeedsSignIn;
        else if (failure == "download_failed") info.lastFailure = FeedFailure::DownloadFailed;
        info.stale = query.integer(11) != 0;
        result.push_back(std::move(info));
    }
    return result;
}

std::vector<FeedAccount> savedFeedAccounts(Database& db, const std::string& provider)
{
    std::vector<FeedAccount> result;
    auto query = db.prepare("SELECT external_account_id,name,institution,balance,balance_date FROM feed_account_snapshot "
                            "WHERE provider=?1 ORDER BY institution COLLATE NOCASE,name COLLATE NOCASE,external_account_id");
    query.bind(1, provider);
    while (query.step()) {
        FeedAccount account;
        account.externalId = query.text(0);
        account.name = query.text(1);
        account.institution = query.text(2);
        if (!query.isNull(3)) account.balance = Money::fromCents(query.integer(3));
        account.balanceDate = query.text(4);
        result.push_back(std::move(account));
    }
    return result;
}

std::vector<FeedAccountLink> feedAccountLinks(Database& db, const std::string& provider)
{
    std::vector<FeedAccountLink> result;
    auto query = db.prepare("SELECT l.external_account_id,l.account_id,a.name,"
                            "coalesce(f.account_list_complete=1 AND EXISTS(SELECT 1 FROM feed_account_snapshot current "
                            "WHERE current.provider=l.provider AND current.account_generation=f.account_generation) "
                            "AND (s.external_account_id IS NULL OR s.account_generation<f.account_generation),0) "
                            "FROM feed_link l JOIN account a ON a.id=l.account_id "
                            "LEFT JOIN feed_account_snapshot s ON s.provider=l.provider AND s.external_account_id=l.external_account_id "
                            "LEFT JOIN feed_sync f ON f.provider=l.provider WHERE l.provider=?1 "
                            "ORDER BY l.external_account_id");
    query.bind(1, provider);
    while (query.step())
        result.push_back({query.text(0), query.integer(1), query.text(2), query.integer(3) != 0});
    return result;
}

FeedLinkPreview previewFeedLinkChange(Database& db, const std::string& provider,
                                      const std::string& externalId,
                                      std::optional<std::int64_t> destinationAccountId,
                                      std::optional<std::string> replacementExternalId)
{
    FeedLinkPreview preview;
    preview.externalId = externalId;
    preview.unlink = !destinationAccountId;
    auto source = db.prepare("SELECT l.account_id,a.name FROM feed_link l JOIN account a ON a.id=l.account_id "
                             "WHERE l.provider=?1 AND l.external_account_id=?2");
    source.bind(1, provider).bind(2, externalId);
    if (!source.step())
        throw std::invalid_argument("This feed account is no longer linked.");
    const auto sourceId = source.integer(0);
    preview.fromAccount = source.text(1);
    if (destinationAccountId) {
        auto destination = db.prepare("SELECT name,closed FROM account WHERE id=?1");
        destination.bind(1, *destinationAccountId);
        if (!destination.step())
            throw std::invalid_argument("The chosen account no longer exists.");
        preview.toAccount = destination.text(0);
        preview.destinationClosed = destination.integer(1) != 0;
        if (*destinationAccountId != sourceId) {
            auto occupied = db.prepare("SELECT 1 FROM feed_link WHERE provider=?1 AND account_id=?2 AND external_account_id<>?3");
            occupied.bind(1, provider).bind(2, *destinationAccountId).bind(3, externalId);
            if (occupied.step())
                throw std::invalid_argument("That account already receives another feed account from this connection.");
        }
        auto other = db.prepare("SELECT c.name FROM feed_link l JOIN feed_connection c ON c.id=l.provider "
                                "WHERE l.account_id=?1 AND l.provider<>?2 ORDER BY c.name COLLATE NOCASE");
        other.bind(1, *destinationAccountId).bind(2, provider);
        while (other.step()) preview.otherConnections.push_back(other.text(0));
    }
    if (replacementExternalId) {
        if (replacementExternalId->empty())
            throw std::invalid_argument("A replacement feed account has no ID.");
        auto collision = db.prepare("SELECT 1 FROM feed_link WHERE provider=?1 AND external_account_id=?2 AND external_account_id<>?3");
        collision.bind(1, provider).bind(2, *replacementExternalId).bind(3, externalId);
        if (collision.step())
            throw std::invalid_argument("The replacement feed account is already linked.");
    }
    auto counts = db.prepare("SELECT sum(CASE WHEN m.feed_item_id IS NULL THEN 1 ELSE 0 END), "
                             "sum(CASE WHEN m.feed_item_id IS NOT NULL THEN 1 ELSE 0 END), "
                             "sum(CASE WHEN EXISTS(SELECT 1 FROM feed_conflict c WHERE c.feed_item_id=f.id AND c.resolved=0) THEN 1 ELSE 0 END) "
                             "FROM effective_feed_item f LEFT JOIN feed_match m ON m.feed_item_id=f.id "
                             "WHERE f.provider=?1 AND f.account_id=?2");
    // A replacement ID may leave earlier downloads tagged with the old ID;
    // they still belong to the link's local account for the preview.
    counts.bind(1, provider).bind(2, sourceId);
    if (counts.step()) {
        preview.pending = counts.isNull(0) ? 0 : static_cast<std::size_t>(counts.integer(0));
        preview.matched = counts.isNull(1) ? 0 : static_cast<std::size_t>(counts.integer(1));
        preview.conflicts = counts.isNull(2) ? 0 : static_cast<std::size_t>(counts.integer(2));
    }
    if (destinationAccountId && *destinationAccountId != sourceId && preview.conflicts)
        throw std::invalid_argument("Resolve this feed account's unaccepted conflicts before moving its link.");
    return preview;
}

void changeFeedLink(Ledger& ledger, const std::string& provider, const std::string& externalId,
                    std::optional<std::int64_t> destinationAccountId,
                    std::optional<std::string> replacementExternalId)
{
    ledger.write([&](Database& db) {
        previewFeedLinkChange(db, provider, externalId, destinationAccountId, replacementExternalId);
        if (!destinationAccountId) {
            db.prepare("DELETE FROM feed_link WHERE provider=?1 AND external_account_id=?2")
                .bind(1, provider).bind(2, externalId).run();
            if (db.changes() != 1) throw std::invalid_argument("This feed account is no longer linked.");
            return;
        }
        const auto newId = replacementExternalId.value_or(externalId);
        db.prepare("UPDATE feed_link SET external_account_id=?1,account_id=?2,"
                   "replaced_external_ids=CASE WHEN ?1<>external_account_id AND NOT EXISTS("
                   "SELECT 1 FROM json_each(replaced_external_ids) WHERE value=external_account_id) "
                   "THEN json_insert(replaced_external_ids,'$[#]',external_account_id) "
                   "ELSE replaced_external_ids END WHERE provider=?3 AND external_account_id=?4")
            .bind(1, newId).bind(2, *destinationAccountId).bind(3, provider).bind(4, externalId).run();
        if (db.changes() != 1) throw std::invalid_argument("This feed account is no longer linked.");
        db.prepare("DELETE FROM feed_account_ignore WHERE provider=?1 AND external_account_id=?2")
            .bind(1, provider).bind(2, newId).run();
    });
}

namespace {

std::string trimConnectionName(const std::string& name)
{
    const auto first = name.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = name.find_last_not_of(" \t\r\n");
    return name.substr(first, last - first + 1);
}

bool connectionNameExists(Database& db, const std::string& name, const std::string& except = {})
{
    auto query = db.prepare(
        "SELECT 1 FROM feed_connection WHERE trim(name,char(9)||char(10)||char(13)||' ') COLLATE NOCASE = "
        "trim(?1,char(9)||char(10)||char(13)||' ') COLLATE NOCASE AND (?2='' OR id<>?2) LIMIT 1");
    query.bind(1, name).bind(2, except);
    return query.step();
}

} // namespace

void renameFeedConnection(Ledger& ledger, const std::string& provider, const std::string& name)
{
    const std::string trimmed = trimConnectionName(name);
    if (trimmed.empty())
        throw std::invalid_argument("A connection name can't be empty.");
    if (trimmed.size() > 80)
        throw std::invalid_argument("A connection name must be 80 characters or fewer.");
    ledger.write([&](Database& db) {
        if (connectionNameExists(db, trimmed, provider))
            throw std::invalid_argument("A connection with that name already exists.");
        db.prepare("UPDATE feed_connection SET name=?1 WHERE id=?2").bind(1, trimmed).bind(2, provider).run();
        if (db.changes() != 1)
            throw FeedError("This connection no longer exists.");
    });
}

void recordFeedFailure(Database& db, const std::string& provider, FeedFailure failure)
{
    if (failure == FeedFailure::None) {
        db.prepare("DELETE FROM feed_sync_failure WHERE provider=?1").bind(1, provider).run();
        return;
    }
    const char* code = failure == FeedFailure::NeedsSignIn ? "needs_sign_in" : "download_failed";
    db.prepare("INSERT INTO feed_sync_failure(provider,failure) VALUES(?1,?2) "
               "ON CONFLICT(provider) DO UPDATE SET failure=excluded.failure")
        .bind(1, provider).bind(2, code).run();
}

void disconnectFeed(Ledger& ledger, const FeedConnection& connection,
                    const std::function<void(const FeedConnection&)>& removeCredential)
{
    ledger.write([&](Database& db) {
        db.prepare("UPDATE feed_connection SET disconnected=strftime('%Y-%m-%dT%H:%M:%SZ','now') "
                   "WHERE id=?1 AND credential_name=?2 AND disconnected IS NULL")
            .bind(1, connection.id).bind(2, connection.credentialName).run();
        if (db.changes() != 1)
            throw FeedError("This connection is no longer active.");
        // Neither disconnect nor the original claim can be replayed once
        // the credential is gone. Leave unrelated history accessible.
        db.prepare("INSERT OR REPLACE INTO undo_state(group_id,state) "
                   "SELECT DISTINCT group_id,'abandoned' FROM change_log WHERE table_name='feed_connection' "
                   "AND json_extract(after,'$.id')=?1").bind(1, connection.id).run();
        removeCredential(connection); // failure rolls back the marker and history
    });
}

FeedConnection newFeedConnection(Database& db, const std::string& kind, const std::string& random)
{
    if (kind != kSimpleFinProvider)
        throw std::invalid_argument("Unknown kind of feed connection: " + kind);
    FeedConnection connection{simpleFinConnectionId(random), kind, kSimpleFinCredential};
    connection.credentialName += "/" + connection.id;
    connection.name = "SimpleFIN";
    for (std::size_t suffix = 2; connectionNameExists(db, connection.name); ++suffix)
        connection.name = "SimpleFIN " + std::to_string(suffix);
    return connection;
}

void addFeedConnection(Ledger& ledger, const FeedConnection& connection, std::chrono::system_clock::time_point when)
{
    ledger.write([&](Database& db) {
        const std::string name = trimConnectionName(connection.name);
        if (name.empty())
            throw std::invalid_argument("A connection name can't be empty.");
        if (name.size() > 80)
            throw std::invalid_argument("A connection name must be 80 characters or fewer.");
        if (connectionNameExists(db, name))
            throw std::invalid_argument("A connection with that name already exists.");
        db.prepare("INSERT INTO feed_connection (id, kind, credential_name, created, name) VALUES (?1, ?2, ?3, ?4, ?5)")
            .bind(1, connection.id).bind(2, connection.kind).bind(3, connection.credentialName)
            .bind(4, isoUtc(when)).bind(5, name).run();
    });
}

namespace {
// Inside the caller's transaction. Saving cached rows during linking must
// not advance the connection's last-download time.
std::size_t storeLinked(Database& db, const FeedBatch& batch,
                        std::chrono::system_clock::time_point when = std::chrono::system_clock::now(),
                        StoreResult* stats = nullptr, std::optional<std::int64_t> generation = std::nullopt)
{
    const auto added = storeItems(db, batch, when, stats);
    if (!generation) {
        auto current = db.prepare("SELECT account_generation FROM feed_sync WHERE provider=?1");
        current.bind(1, batch.provider);
        if (current.step()) generation = current.integer(0);
    }
    auto snapshot = db.prepare(
        "INSERT INTO feed_account_snapshot(provider,external_account_id,institution,name,balance,balance_date,last_seen,account_generation) "
        "VALUES(?1,?2,?3,?4,?5,?6,?7,?8) ON CONFLICT(provider,external_account_id) DO UPDATE SET "
        "institution=excluded.institution,name=excluded.name,balance=excluded.balance,balance_date=excluded.balance_date,last_seen=excluded.last_seen,"
        "account_generation=CASE WHEN ?9 THEN excluded.account_generation ELSE feed_account_snapshot.account_generation END");
    auto balance = db.prepare("INSERT INTO feed_balance(provider, external_account_id, balance_date, balance) VALUES (?1, ?2, ?3, ?4) "
                              "ON CONFLICT(provider, external_account_id, balance_date) DO UPDATE SET balance = excluded.balance");
    const auto linked = linkedExternalIds(db, batch.provider);
    for (const auto& account : batch.accounts) {
        const std::optional<std::int64_t> cents = account.balance
            ? std::optional<std::int64_t>(account.balance->cents()) : std::nullopt;
        const std::string balanceDate = account.balance && validIso(account.balanceDate) ? account.balanceDate : "";
        snapshot.bind(1, batch.provider).bind(2, account.externalId).bind(3, account.institution)
            .bind(4, account.name).bind(5, cents).bind(6, balanceDate).bind(7, isoUtc(when))
            .bind(8, generation.value_or(0)).bind(9, generation.has_value()).run();
        if (account.balance && validIso(account.balanceDate) && linked.count(account.externalId))
            balance.bind(1, batch.provider).bind(2, account.externalId).bind(3, account.balanceDate).bind(4, account.balance->cents()).run();
    }
    return added;
}
} // namespace

StoreResult storeDownload(Database& db, const FeedBatch& batch, std::chrono::system_clock::time_point when)
{
    StoreResult result;
    Transaction transaction(db);
    requireConnection(db, batch.provider);
    std::int64_t previousGeneration = 0;
    auto generationQuery = db.prepare("SELECT account_generation FROM feed_sync WHERE provider=?1");
    generationQuery.bind(1, batch.provider);
    if (generationQuery.step()) previousGeneration = generationQuery.integer(0);
    if (batch.accountListComplete && previousGeneration == std::numeric_limits<std::int64_t>::max())
        throw std::overflow_error("The feed account-list history is full.");
    const std::int64_t generation = previousGeneration + (batch.accountListComplete ? 1 : 0);
    result.added = storeLinked(db, batch, when, &result,
                               batch.accountListComplete ? std::optional(generation) : std::nullopt);
    if (batch.accountListComplete && !batch.accounts.empty()) {
        const std::set<std::string> present = [&] {
            std::set<std::string> ids;
            for (const auto& account : batch.accounts) ids.insert(account.externalId);
            return ids;
        }();
        for (const auto& link : feedAccountLinks(db, batch.provider)) {
            if (present.count(link.externalId)) continue;
            auto snapshot = db.prepare("SELECT account_generation FROM feed_account_snapshot "
                                       "WHERE provider=?1 AND external_account_id=?2");
            snapshot.bind(1, batch.provider).bind(2, link.externalId);
            if (!snapshot.step() || snapshot.integer(0) == previousGeneration)
                result.staleLinks.push_back(link);
        }
    }
    std::vector<std::string> ids;
    for (const auto& account : batch.accounts)
        ids.push_back(account.externalId);
    db.prepare("INSERT INTO feed_sync(provider,last_download,account_generation,account_list_complete) VALUES (?1,?2,?3,?4) "
               "ON CONFLICT(provider) DO UPDATE SET last_download=excluded.last_download,"
               "account_generation=excluded.account_generation,account_list_complete=excluded.account_list_complete")
        .bind(1, batch.provider).bind(2, isoUtc(when)).bind(3, generation).bind(4, batch.accountListComplete).run();
    if (batch.accountListComplete) {
        db.prepare("DELETE FROM feed_account_snapshot WHERE provider=?1 AND account_generation<?2 "
                   "AND NOT EXISTS(SELECT 1 FROM feed_link l WHERE l.provider=feed_account_snapshot.provider "
                   "AND l.external_account_id=feed_account_snapshot.external_account_id) "
                   "AND NOT EXISTS(SELECT 1 FROM feed_account_ignore i WHERE i.provider=feed_account_snapshot.provider "
                   "AND i.external_account_id=feed_account_snapshot.external_account_id)")
            .bind(1, batch.provider).bind(2, generation).run();
    }
    db.prepare("DELETE FROM feed_sync_failure WHERE provider=?1").bind(1, batch.provider).run();
    result.newAccounts = newFeedAccounts(db, batch.provider, ids);
    transaction.commit();
    return result;
}

std::string defaultStartDate(Database& db, std::int64_t accountId, Date today, Date reach)
{
    using namespace std::chrono;
    const std::string reachDate = isoDate(reach);
    const std::string todayDate = isoDate(today);
    std::string start = reachDate;
    if (const auto reconciled = reconciledThrough(db, accountId, todayDate)) {
        const auto after = dayOf(*reconciled) + days{1};
        start = isoDate(year_month_day{after});
    }
    return std::max(start, reachDate);
}

std::optional<std::string> linkStartDate(Database& db, const std::string& provider,
                                         const std::string& externalId)
{
    auto link = db.prepare("SELECT start_date FROM feed_link WHERE provider=?1 AND external_account_id=?2");
    link.bind(1, provider).bind(2, externalId);
    if (!link.step())
        return std::nullopt;
    return link.text(0);
}

std::vector<FeedLinkRecovery> feedLinksNeedingRecovery(Database& db, const std::string& provider,
                                                      Date today, Date reach)
{
    std::vector<FeedLinkRecovery> links;
    auto query = db.prepare("SELECT l.external_account_id,l.account_id,a.name,l.start_date "
                            "FROM feed_link l JOIN account a ON a.id=l.account_id "
                            "WHERE l.provider=?1 ORDER BY a.name COLLATE NOCASE");
    query.bind(1, provider);
    while (query.step()) {
        const auto id = query.integer(1);
        const auto start = query.text(3);
        const auto intended = defaultStartDate(db, id, today, reach);
        if (start > intended)
            links.push_back({query.text(0), id, query.text(2), start, intended});
    }
    return links;
}

std::set<std::string> ignoredExternalIds(Database& db, const std::string& provider)
{
    std::set<std::string> ids;
    auto query = db.prepare("SELECT external_account_id FROM feed_account_ignore WHERE provider = ?1");
    query.bind(1, provider);
    while (query.step())
        ids.insert(query.text(0));
    return ids;
}

std::vector<std::string> newFeedAccounts(Database& db, const std::string& provider, const std::vector<std::string>& externalIds)
{
    auto known = linkedExternalIds(db, provider);
    for (auto& id : ignoredExternalIds(db, provider))
        known.insert(id);
    std::vector<std::string> fresh;
    for (const auto& id : externalIds)
        if (!id.empty() && known.insert(id).second) // Inserting also drops repeats
            fresh.push_back(id);
    return fresh;
}

std::set<std::string> linkedExternalIds(Database& db, const std::string& provider)
{
    std::set<std::string> ids;
    auto query = db.prepare("SELECT external_account_id FROM feed_link WHERE provider = ?1");
    query.bind(1, provider);
    while (query.step())
        ids.insert(query.text(0));
    return ids;
}

std::set<std::int64_t> linkedAccountIds(Database& db, const std::string& provider)
{
    std::set<std::int64_t> ids;
    auto query = db.prepare("SELECT account_id FROM feed_link WHERE provider = ?1");
    query.bind(1, provider);
    while (query.step())
        ids.insert(query.integer(0));
    return ids;
}

std::size_t linkFeedAccounts(Ledger& ledger, const std::string& provider, const std::vector<LinkChoice>& choices,
                             Date today, Date reach, const FeedBatch* cached)
{
    std::size_t linked = 0;
    if (std::none_of(choices.begin(), choices.end(), [](const LinkChoice& c) { return c.kind != LinkChoice::Kind::Skip; }))
        return 0;
    ledger.write([&](Database& db) {
        linked = 0; // The write may be retried by no one, but a clean count costs nothing.
        requireConnection(db, provider);
        const auto taken = linkedAccountIds(db, provider);
        const auto feeds = linkedExternalIds(db, provider);
        std::set<std::string> chosenFeeds;
        std::set<std::int64_t> chosenAccounts;
        std::set<std::string> chosenNames;
        auto nameOf = db.prepare("SELECT name FROM account WHERE id = ?1");
        auto nameTaken = db.prepare("SELECT 1 FROM account WHERE name = ?1");
        auto insertAccount = db.prepare("INSERT INTO account (name, kind, tax_treatment) VALUES (?1, ?2, ?3)");
        auto insertIgnore = db.prepare("INSERT OR IGNORE INTO feed_account_ignore (provider, external_account_id) VALUES (?1, ?2)");
        auto removeIgnore = db.prepare("DELETE FROM feed_account_ignore WHERE provider = ?1 AND external_account_id = ?2");
        auto insertLink = db.prepare("INSERT INTO feed_link (provider, external_account_id, account_id, start_date) VALUES (?1, ?2, ?3, ?4)");
        for (const auto& choice : choices) {
            if (choice.kind == LinkChoice::Kind::Skip)
                continue;
            const std::string label = choice.externalName.empty() ? std::string("a feed account") : "\"" + choice.externalName + "\"";
            if (choice.externalId.empty())
                throw std::invalid_argument("A feed account has no ID.");
            if (!chosenFeeds.insert(choice.externalId).second)
                throw std::invalid_argument("The same feed account was chosen twice: " + label + ".");
            if (feeds.count(choice.externalId))
                throw std::invalid_argument(label + " is already linked to an account.");
            if (choice.kind == LinkChoice::Kind::Ignore) {
                insertIgnore.bind(1, provider).bind(2, choice.externalId).run();
                continue;
            }
            removeIgnore.bind(1, provider).bind(2, choice.externalId).run(); // Linking it later undoes the ignore
            std::int64_t account = choice.accountId;
            std::string start;
            if (choice.kind == LinkChoice::Kind::Existing) {
                nameOf.reset();
                nameOf.bind(1, account);
                if (!nameOf.step())
                    throw std::invalid_argument("The account chosen for " + label + " no longer exists.");
                const std::string name = nameOf.text(0);
                nameOf.reset();
                if (taken.count(account))
                    throw std::invalid_argument("\"" + name + "\" already takes a feed account, and an account takes only one.");
                if (!chosenAccounts.insert(account).second)
                    throw std::invalid_argument("Two feed accounts were chosen for \"" + name + "\", and an account takes only one.");
                start = defaultStartDate(db, account, today, reach);
            } else {
                std::string name = choice.newNameProvided || !choice.newName.empty()
                    ? choice.newName : suggestedFeedAccountName(choice.externalName);
                while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.pop_back();
                const auto firstName = std::find_if_not(name.begin(), name.end(), [](unsigned char c) { return std::isspace(c); });
                name.erase(name.begin(), firstName);
                if (name.empty())
                    throw std::invalid_argument("A new account needs a name.");
                nameTaken.reset();
                nameTaken.bind(1, name);
                const bool exists = nameTaken.step();
                nameTaken.reset();
                // Account names are unique ignoring case (the column's collation).
                if (exists || !chosenNames.insert(lower(name)).second)
                    throw std::invalid_argument("An account named \"" + name + "\" already exists.");
                const std::string accountKind = choice.newKind.empty()
                    ? suggestedFeedAccountKind(name) : choice.newKind;
                static const std::set<std::string> kinds{"bank", "cash", "credit_card", "asset", "liability", "investment"};
                if (!kinds.count(accountKind))
                    throw std::invalid_argument("Choose a supported type for the new account.");
                const std::string taxTreatment = accountKind == "investment"
                    ? (choice.newTaxTreatment.empty() ? suggestedFeedAccountTaxTreatment(name) : choice.newTaxTreatment)
                    : "taxable";
                static const std::set<std::string> taxTreatments{"taxable", "tax_deferred", "tax_free"};
                if (!taxTreatments.count(taxTreatment))
                    throw std::invalid_argument("Choose a supported tax treatment for the investment account.");
                insertAccount.bind(1, name).bind(2, accountKind).bind(3, taxTreatment).run();
                account = db.lastInsertId();
                start = isoDate(reach);
            }
            insertLink.bind(1, provider).bind(2, choice.externalId).bind(3, account).bind(4, start).run();
            ++linked;
        }
        if (cached && linked) {
            if (cached->provider != provider)
                throw std::invalid_argument("The download belongs to a different connection.");
            FeedBatch initial{provider, {}};
            for (const auto& account : cached->accounts)
                if (!feeds.contains(account.externalId) && chosenFeeds.contains(account.externalId))
                    initial.accounts.push_back(account);
            storeLinked(db, initial);
        }
    });
    return linked;
}

std::string lastFourDigits(const std::string& name)
{
    std::string run, last;
    for (std::size_t i = 0; i <= name.size(); ++i) {
        if (i < name.size() && std::isdigit(static_cast<unsigned char>(name[i]))) {
            run += name[i];
            continue;
        }
        if (run.size() >= 4)
            last = run.substr(run.size() - 4);
        run.clear();
    }
    return last;
}

namespace {

enum class FeedAccountKind { Unknown, Bank, CreditCard, Investment };
struct AccountProfile {
    FeedAccountKind kind = FeedAccountKind::Unknown;
    std::string subtype;
    std::vector<std::string> words;
};

std::vector<std::string> wordsIn(const std::string& value)
{
    std::vector<std::string> result;
    std::string word;
    const auto flush = [&] {
        if (!word.empty()) {
            result.push_back(std::move(word));
            word.clear();
        }
    };
    for (unsigned char c : value) {
        if (std::isalnum(c)) {
            word += static_cast<char>(std::tolower(c));
            continue;
        }
        flush();
    }
    flush();
    for (std::size_t i = 0; i + 1 < result.size();) {
        if ((result[i] == "401" || result[i] == "403") && result[i + 1] == "k") {
            result[i] += "k";
            result.erase(result.begin() + static_cast<std::ptrdiff_t>(i + 1));
        } else {
            ++i;
        }
    }
    return result;
}

AccountProfile profile(const std::string& name)
{
    AccountProfile result;
    result.words = wordsIn(name);
    const std::set<std::string> terms(result.words.begin(), result.words.end());
    const bool hasBankWord = terms.count("checking") || terms.count("savings") || terms.count("share") || terms.count("draft") ||
        (terms.count("money") && terms.count("market"));
    const bool hasCardWord = terms.count("card") || terms.count("cards") || terms.count("visa") ||
        terms.count("mastercard") || terms.count("amex");
    const bool hasSpecificInvestmentWord = terms.count("hsa") || (terms.count("health") && terms.count("savings")) ||
        terms.count("ira") || terms.count("roth") || terms.count("401k") || terms.count("403b") || terms.count("529") ||
        terms.count("brokerage") || terms.count("investment");
    if (hasSpecificInvestmentWord) {
        result.kind = FeedAccountKind::Investment;
        if (terms.count("hsa") || (terms.count("health") && terms.count("savings"))) result.subtype = "hsa";
        else if (terms.count("ira") || terms.count("roth")) result.subtype = "ira";
        else if (terms.count("401k")) result.subtype = "401k";
        else if (terms.count("403b")) result.subtype = "403b";
        else if (terms.count("529")) result.subtype = "529";
    } else if (hasCardWord) {
        result.kind = FeedAccountKind::CreditCard;
    } else if (hasBankWord) {
        result.kind = FeedAccountKind::Bank;
    } else if (terms.count("credit")) {
        result.kind = FeedAccountKind::CreditCard;
    } else if (terms.count("individual") || terms.count("joint")) {
        result.kind = FeedAccountKind::Investment;
    }
    return result;
}

AccountProfile profile(const std::string& name, const std::string& description, const std::string& kind)
{
    AccountProfile result = profile(name + " " + description);
    if (kind == "investment") result.kind = FeedAccountKind::Investment;
    else if (kind == "credit_card") result.kind = FeedAccountKind::CreditCard;
    else if (kind == "bank" || kind == "cash") result.kind = FeedAccountKind::Bank;
    else result.kind = FeedAccountKind::Unknown;
    return result;
}

double editSimilarity(const std::string& a, const std::string& b)
{
    if (a.empty() || b.empty()) return 0;
    std::vector<std::size_t> previous(b.size() + 1), current(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) previous[j] = j;
    for (std::size_t i = 1; i <= a.size(); ++i) {
        current[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j)
            current[j] = std::min({current[j - 1] + 1, previous[j] + 1, previous[j - 1] + (a[i - 1] == b[j - 1] ? 0U : 1U)});
        previous.swap(current);
    }
    return 1.0 - static_cast<double>(previous.back()) / static_cast<double>(std::max(a.size(), b.size()));
}

double tokenSimilarity(const std::vector<std::string>& a, const std::vector<std::string>& b)
{
    static const std::set<std::string> generic{"account", "the", "and", "of", "joint", "individual", "x"};
    const auto useful = [&](const std::string& word) {
        if (generic.count(word)) return false;
        const auto firstDigit = std::find_if(word.begin(), word.end(), [](unsigned char c) { return std::isdigit(c); });
        if (firstDigit == word.end()) return true;
        if (std::all_of(firstDigit, word.end(), [](unsigned char c) { return std::isdigit(c); })) return false;
        const std::string prefix(word.begin(), firstDigit);
        return prefix != "x";
    };
    std::set<std::string> left, right;
    for (const auto& word : a) if (useful(word)) left.insert(word);
    for (const auto& word : b) if (useful(word)) right.insert(word);
    if (left.empty() || right.empty()) return 0;
    std::size_t common = 0;
    std::set<std::string> used;
    for (const auto& word : left) {
        std::string match;
        double best = 0;
        for (const auto& other : right) {
            if (used.count(other)) continue;
            const double score = word == other ? 1.0
                : (std::min(word.size(), other.size()) >= 5 ? editSimilarity(word, other) : 0.0);
            if (score > best) { best = score; match = other; }
        }
        if (!match.empty() && best >= 0.8) {
            used.insert(match);
            ++common;
        }
    }
    return static_cast<double>(common) / static_cast<double>(left.size() + right.size() - common);
}

bool sameKnownKind(FeedAccountKind feed, const std::string& accountKind)
{
    if (feed == FeedAccountKind::Unknown) return true;
    if (feed == FeedAccountKind::Investment) return accountKind == "investment";
    if (feed == FeedAccountKind::CreditCard) return accountKind == "credit_card";
    return accountKind == "bank";
}

bool sharesTypeWord(const AccountProfile& a, const AccountProfile& b)
{
    static const std::set<std::string> typeWords{
        "hsa", "ira", "roth", "401k", "403b", "brokerage", "investment", "individual",
        "checking", "savings", "money", "market", "card", "cards", "visa", "mastercard", "amex", "credit"};
    for (const auto& word : a.words)
        if (typeWords.count(word) && std::find(b.words.begin(), b.words.end(), word) != b.words.end()) return true;
    return false;
}

} // namespace

std::string suggestedFeedAccountName(const std::string& providerName)
{
    std::string name = providerName;
    const std::string originalName = providerName;
    const auto trim = [](std::string& value) {
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
        const auto first = std::find_if_not(value.begin(), value.end(), [](unsigned char c) { return std::isspace(c); });
        value.erase(value.begin(), first);
    };
    trim(name);

    if (!name.empty() && name.back() == ')') {
        const auto open = name.rfind('(');
        if (open != std::string::npos && name.size() - open == 6 &&
            std::all_of(name.begin() + static_cast<std::ptrdiff_t>(open + 1), name.end() - 1,
                        [](unsigned char c) { return std::isdigit(c); })) {
            name.erase(open);
            trim(name);
            return name.empty() ? originalName : name;
        }
    }

    std::size_t digits = name.size();
    while (digits > 0 && std::isdigit(static_cast<unsigned char>(name[digits - 1]))) --digits;
    if (name.size() - digits < 4)
        return name;
    std::string prefix = name.substr(0, digits);
    std::string normalizedPrefix = lower(prefix);
    while (!normalizedPrefix.empty() && std::isspace(static_cast<unsigned char>(normalizedPrefix.back())))
        normalizedPrefix.pop_back();
    const bool xMarker = normalizedPrefix.ends_with(" x");
    std::size_t markerLength = 0;
    if (xMarker || normalizedPrefix.ends_with('#') || normalizedPrefix.ends_with('*') ||
        normalizedPrefix.ends_with(':') || normalizedPrefix.ends_with('-'))
        markerLength = 1;
    else if (normalizedPrefix.ends_with("..."))
        markerLength = 3;
    else if (normalizedPrefix.ends_with("\xE2\x80\x93") || normalizedPrefix.ends_with("\xE2\x80\x94"))
        markerLength = 3; // en dash or em dash
    const bool explicitMarker = markerLength != 0;
    const bool dashMarker = normalizedPrefix.ends_with('-') || normalizedPrefix.ends_with("\xE2\x80\x93") ||
                            normalizedPrefix.ends_with("\xE2\x80\x94");
    bool accountTypeInName = false;
    for (const auto& word : wordsIn(prefix))
        if (word == "checking" || word == "savings" || word == "share" || word == "draft" || word == "hsa" ||
            word == "ira" || word == "roth" || word == "401k" || word == "403b" || word == "brokerage" ||
            word == "visa" || word == "mastercard" || word == "amex" || word == "card" || word == "account" ||
            word == "cash" || word == "wallet" || word == "asset" || word == "property" || word == "liability" ||
            word == "debt" || word == "loan" || word == "mortgage" || word == "line" || word == "credit" ||
            word == "home" || word == "value")
            accountTypeInName = true;
    const bool terminalYear = name.size() - digits == 4 && std::stoi(name.substr(digits)) >= 1900 &&
                              std::stoi(name.substr(digits)) <= 2199;
    // The provider's fund/plan labels use a dash before target-date years.
    // Keep the exception deliberately limited to these exact whole words.
    const auto prefixWords = wordsIn(prefix);
    const bool targetDateName = std::find(prefixWords.begin(), prefixWords.end(), "fund") != prefixWords.end() ||
                                std::find(prefixWords.begin(), prefixWords.end(), "plan") != prefixWords.end();
    if (terminalYear && dashMarker && targetDateName)
        return name;
    if (!explicitMarker && terminalYear && accountTypeInName)
        return name;
    if (!explicitMarker && !accountTypeInName)
        return name; // A terminal year or other meaningful number stays put.
    name = std::move(prefix);
    trim(name);
    if (markerLength) {
        name.erase(name.size() - markerLength);
        trim(name);
    }
    return name.empty() ? originalName : name;
}

std::string suggestedFeedAccountKind(const std::string& providerName)
{
    const auto account = profile(providerName);
    const std::set<std::string> terms(account.words.begin(), account.words.end());
    if (terms.count("mortgage") || terms.count("loan") || terms.count("liability") || terms.count("debt") ||
        (terms.count("line") && terms.count("credit"))) return "liability";
    if (terms.count("asset") || terms.count("property") ||
        (terms.count("home") && (terms.count("value") || terms.count("equity")))) return "asset";
    if (account.kind == FeedAccountKind::Investment) return "investment";
    if (account.kind == FeedAccountKind::CreditCard) return "credit_card";
    if (account.kind == FeedAccountKind::Bank) return "bank";
    if (terms.count("cash") || terms.count("wallet")) return "cash";
    return "bank"; // A visible, editable default for ambiguous provider names.
}

std::string suggestedFeedAccountTaxTreatment(const std::string& providerName)
{
    const auto account = profile(providerName);
    if (account.kind != FeedAccountKind::Investment) return "taxable";
    const std::set<std::string> terms(account.words.begin(), account.words.end());
    if (terms.count("hsa") || (terms.count("health") && terms.count("savings")) || terms.count("roth") || terms.count("529"))
        return "tax_free";
    if (terms.count("ira") || terms.count("401k") || terms.count("403b"))
        return "tax_deferred";
    return "taxable";
}

std::vector<LinkSuggestion> suggestLinks(Database& db, const std::string& provider,
                                         const std::vector<FeedAccount>& feeds, Date today)
{
    constexpr int kNearDays = 5;
    const auto taken = linkedAccountIds(db, provider);
    const auto alreadyLinked = linkedExternalIds(db, provider);
    struct Candidate {
        std::int64_t id;
        std::string name;
        int recent;
        bool suffix, typeWord, balance, institution;
        bool eligible;
        double nameScore;
        auto rank() const { return std::tie(suffix, typeWord, nameScore, recent, balance, institution); }
        bool operator<(const Candidate& o) const { return rank() < o.rank(); }
        bool sameEvidence(const Candidate& o) const { return rank() == o.rank(); }
    };
    struct FeedCandidates {
        AccountProfile profile;
        std::string suffix;
        std::vector<Candidate> candidates;
        LinkSuggestion result;
    };
    const auto reasonsFor = [](const Candidate& candidate, const std::string& suffix, bool eliminated) {
        std::vector<std::string> reasons;
        if (eliminated) reasons.push_back("only remaining compatible account");
        if (candidate.suffix) reasons.push_back("last four " + suffix + " matches '" + candidate.name + "'");
        if (candidate.typeWord) reasons.push_back("matching account type words");
        else if (candidate.nameScore >= 0.5) reasons.push_back("similar account name words");
        if (candidate.recent > 0)
            reasons.push_back(std::to_string(candidate.recent) + (candidate.recent == 1 ? " recent amount matches" : " recent amounts match"));
        if (candidate.balance) reasons.push_back("balance matches");
        if (candidate.institution) reasons.push_back("same institution");
        return reasons;
    };

    std::vector<FeedCandidates> rows;
    rows.reserve(feeds.size());
    auto accounts = db.prepare("SELECT id, name, kind, description FROM account WHERE closed = 0 "
                               "AND kind IN ('bank', 'cash', 'credit_card', 'investment') ORDER BY id");
    auto entries = db.prepare("SELECT t.date, sum(s.amount) FROM txn t JOIN split s ON s.txn_id = t.id "
                              "WHERE t.account_id = ?1 AND " + kContributes + " AND t.date >= ?2 GROUP BY t.id");
    for (const auto& feed : feeds) {
        FeedCandidates row;
        row.profile = profile(feed.name);
        row.suffix = lastFourDigits(feed.name);
        row.result.externalId = feed.externalId;
        if (row.profile.kind == FeedAccountKind::Unknown) row.result.reasons.push_back("kind unknown");
        if (alreadyLinked.count(feed.externalId)) {
            rows.push_back(std::move(row));
            continue;
        }
        Date balanceDay = today;
        if (validIso(feed.balanceDate)) balanceDay = std::chrono::year_month_day{dayOf(feed.balanceDate)};

        std::string earliest;
        for (const auto& item : feed.items)
            if (validIso(item.posted) && (earliest.empty() || item.posted < earliest)) earliest = item.posted;
        const auto institutionWords = wordsIn(feed.institution);

        accounts.reset();
        while (accounts.step()) {
            const std::int64_t id = accounts.integer(0);
            if (taken.count(id)) continue;
            const std::string name = accounts.text(1), accountKind = accounts.text(2), description = accounts.text(3);
            if (!sameKnownKind(row.profile.kind, accountKind)) continue;
            const AccountProfile accountProfile = profile(name, description, accountKind);
            if (row.profile.kind == FeedAccountKind::Investment && !row.profile.subtype.empty() &&
                !accountProfile.subtype.empty() && row.profile.subtype != accountProfile.subtype) continue;

            Candidate candidate{id, name, 0, false, sharesTypeWord(row.profile, accountProfile), false, false, false, 0};
            const auto accountNameFour = lastFourDigits(name);
            const auto descriptionFour = lastFourDigits(description);
            candidate.suffix = !row.suffix.empty() && (accountNameFour == row.suffix || descriptionFour == row.suffix);
            const auto nameWords = wordsIn(name + " " + description);
            candidate.nameScore = tokenSimilarity(row.profile.words, nameWords);
            candidate.balance = feed.balance && accountBalance(db, id, balanceDay) == feed.balance->cents();
            candidate.institution = !institutionWords.empty() && tokenSimilarity(institutionWords, nameWords) >= 0.5;

            if (!earliest.empty()) {
                std::vector<std::pair<std::chrono::sys_days, std::int64_t>> open;
                entries.reset();
                entries.bind(1, id).bind(2, isoDate(std::chrono::year_month_day{dayOf(earliest) - std::chrono::days{kNearDays}}));
                while (entries.step()) open.emplace_back(dayOf(entries.text(0)), entries.integer(1));
                entries.reset();
                for (const auto& item : feed.items) {
                    if (!validIso(item.posted)) continue;
                    const auto day = dayOf(item.posted);
                    const auto hit = std::find_if(open.begin(), open.end(), [&](const auto& entry) {
                        return entry.second == item.amount.cents() && std::chrono::abs(entry.first - day) <= std::chrono::days{kNearDays};
                    });
                    if (hit != open.end()) { ++candidate.recent; open.erase(hit); }
                }
            }
            const bool nameMatch = candidate.typeWord || candidate.nameScore >= 0.5;
            const bool strongNameMatch = candidate.typeWord && candidate.nameScore >= 0.8;
            const bool supporting = candidate.recent > 0 || candidate.balance || candidate.institution;
            candidate.eligible = candidate.suffix || (row.profile.kind != FeedAccountKind::Unknown &&
                (strongNameMatch || (nameMatch && supporting)));
            if (candidate.eligible || nameMatch || supporting) row.candidates.push_back(std::move(candidate));
        }
        std::sort(row.candidates.begin(), row.candidates.end(), [](const Candidate& a, const Candidate& b) { return b < a; });
        std::vector<const Candidate*> eligible;
        for (const auto& candidate : row.candidates)
            if (candidate.eligible) eligible.push_back(&candidate);
        std::sort(eligible.begin(), eligible.end(), [](const Candidate* a, const Candidate* b) { return *b < *a; });
        if (eligible.size() > 1 && eligible[0]->sameEvidence(*eligible[1])) {
            row.result.reasons.push_back("two candidates");
        } else if (!eligible.empty()) {
            const auto& best = *eligible.front();
            row.result.accountId = best.id;
            const auto reasons = reasonsFor(best, row.suffix, false);
            row.result.reasons.insert(row.result.reasons.end(), reasons.begin(), reasons.end());
        } else if (!row.candidates.empty()) {
            row.result.reasons.push_back(row.profile.kind == FeedAccountKind::Unknown
                ? "last-four match required for unknown account kind"
                : "recent amount overlap alone is not enough");
        } else if (row.profile.kind != FeedAccountKind::Unknown) {
            row.result.reasons.push_back("no compatible account evidence");
        }
        rows.push_back(std::move(row));
    }

    // Resolve direct matches first. Stronger evidence wins; an exact tie stays
    // undecided until other, clearer feed rows eliminate a candidate.
    std::map<std::int64_t, std::vector<std::size_t>> proposals;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i].result.accountId) proposals[*rows[i].result.accountId].push_back(i);
    for (const auto& [accountId, competitors] : proposals) {
        (void)accountId;
        if (competitors.size() < 2) continue;
        const auto proposed = [&](std::size_t index) -> const Candidate& {
            const auto& candidates = rows[index].candidates;
            return *std::find_if(candidates.begin(), candidates.end(), [&](const Candidate& item) {
                return item.id == *rows[index].result.accountId;
            });
        };
        std::size_t winner = competitors.front();
        for (const auto i : competitors)
            if (proposed(winner) < proposed(i)) winner = i;
        const bool tied = std::count_if(competitors.begin(), competitors.end(), [&](std::size_t i) {
            return proposed(winner).sameEvidence(proposed(i));
        }) > 1;
        for (const auto i : competitors) {
            if (i == winner && !tied) continue;
            rows[i].result.accountId.reset();
            rows[i].result.reasons.push_back(tied ? "two feed accounts compete for one account"
                                                  : "another feed account has stronger evidence for this account");
        }
    }

    std::set<std::int64_t> assigned;
    for (const auto& row : rows)
        if (row.result.accountId) assigned.insert(*row.result.accountId);
    bool changed = true;
    while (changed) {
        changed = false;
        std::map<std::int64_t, std::vector<std::size_t>> remainingClaims;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto& row = rows[i];
            if (row.result.accountId || alreadyLinked.count(row.result.externalId) || row.profile.kind == FeedAccountKind::Unknown)
                continue;
            std::vector<const Candidate*> available;
            for (const auto& candidate : row.candidates)
                if (!assigned.count(candidate.id) && candidate.eligible)
                    available.push_back(&candidate);
            if (available.size() == 1) remainingClaims[available.front()->id].push_back(i);
        }
        for (const auto& [id, claimants] : remainingClaims) {
            if (claimants.size() != 1) continue;
            const auto index = claimants.front();
            const auto& candidate = *std::find_if(rows[index].candidates.begin(), rows[index].candidates.end(),
                [&](const Candidate& item) { return item.id == id; });
            rows[index].result.accountId = id;
            if (std::find(rows[index].result.reasons.begin(), rows[index].result.reasons.end(), "two candidates") != rows[index].result.reasons.end())
                rows[index].result.reasons.erase(std::remove(rows[index].result.reasons.begin(), rows[index].result.reasons.end(), "two candidates"),
                                                 rows[index].result.reasons.end());
            const auto reasons = reasonsFor(candidate, rows[index].suffix, true);
            rows[index].result.reasons.insert(rows[index].result.reasons.end(), reasons.begin(), reasons.end());
            assigned.insert(id);
            changed = true;
        }
    }
    std::vector<LinkSuggestion> results;
    results.reserve(rows.size());
    for (auto& row : rows) results.push_back(std::move(row.result));
    return results;
}

std::optional<LinkSuggestion> suggestLink(Database& db, const std::string& provider, const FeedAccount& feed, Date today)
{
    auto results = suggestLinks(db, provider, {feed}, today);
    if (results.empty() || !results.front().accountId) return std::nullopt;
    return std::move(results.front());
}

std::vector<FeedLinkReplacement> suggestFeedLinkReplacements(
    Database& db, const std::string& provider, const std::vector<FeedAccount>& currentAccounts)
{
    const auto links = feedAccountLinks(db, provider);
    const auto snapshots = savedFeedAccounts(db, provider);
    const auto ignored = ignoredExternalIds(db, provider);
    std::set<std::string> present;
    for (const auto& feed : currentAccounts) present.insert(feed.externalId);
    std::vector<FeedAccountLink> stale;
    for (const auto& link : links)
        if (!present.count(link.externalId)) stale.push_back(link);
    std::vector<const FeedAccount*> fresh;
    const auto linked = linkedExternalIds(db, provider);
    for (const auto& feed : currentAccounts)
        if (!linked.count(feed.externalId) && !ignored.count(feed.externalId)) fresh.push_back(&feed);

    struct Candidate {
        std::size_t oldIndex;
        std::size_t newIndex;
        int evidence;
        double nameScore;
        std::vector<std::string> reasons;
    };
    std::vector<Candidate> candidates;
    auto detail = db.prepare("SELECT description,kind FROM account WHERE id=?1");
    for (std::size_t oi = 0; oi < stale.size(); ++oi) {
        const auto& old = stale[oi];
        const auto snapshot = std::find_if(snapshots.begin(), snapshots.end(), [&](const auto& item) {
            return item.externalId == old.externalId;
        });
        detail.reset();
        detail.bind(1, old.accountId);
        if (!detail.step()) continue;
        const auto oldName = snapshot == snapshots.end() ? old.accountName : snapshot->name;
        const AccountProfile local = profile(old.accountName, detail.text(0), detail.text(1));
        const AccountProfile former = profile(oldName);
        const auto oldInstitution = snapshot == snapshots.end() ? std::string{} : snapshot->institution;
        for (std::size_t ni = 0; ni < fresh.size(); ++ni) {
            const auto& next = *fresh[ni];
            const auto current = profile(next.name);
            if (current.kind == FeedAccountKind::Unknown || !sameKnownKind(current.kind, detail.text(1))) continue;
            if (current.kind == FeedAccountKind::Investment && !current.subtype.empty() &&
                !local.subtype.empty() && current.subtype != local.subtype) continue;
            if (former.kind != FeedAccountKind::Unknown && current.kind != FeedAccountKind::Unknown &&
                former.kind != current.kind) continue;
            if (!former.subtype.empty() && !current.subtype.empty() && former.subtype != current.subtype) continue;

            Candidate candidate{oi, ni, 0, tokenSimilarity(current.words, wordsIn(old.accountName)), {}};
            const auto nextFour = lastFourDigits(next.name);
            const bool suffix = !nextFour.empty() &&
                (nextFour == lastFourDigits(old.accountName) || nextFour == lastFourDigits(detail.text(0)) ||
                 nextFour == lastFourDigits(oldName));
            if (suffix) { ++candidate.evidence; candidate.reasons.push_back("matching last four digits"); }
            const double feedNameScore = tokenSimilarity(current.words, wordsIn(oldName));
            candidate.nameScore = std::max(candidate.nameScore, feedNameScore);
            const bool name = candidate.nameScore >= 0.65;
            if (name) { ++candidate.evidence; candidate.reasons.push_back("matching account name"); }
            const bool institution = !oldInstitution.empty() && !next.institution.empty() &&
                tokenSimilarity(wordsIn(oldInstitution), wordsIn(next.institution)) >= 0.5;
            if (institution) { ++candidate.evidence; candidate.reasons.push_back("matching institution"); }
            bool balance = false;
            if (snapshot != snapshots.end() && snapshot->balance && next.balance) {
                const auto before = static_cast<long double>(snapshot->balance->cents());
                const auto after = static_cast<long double>(next.balance->cents());
                balance = std::abs(before - after) <= std::max(10000.0L, std::abs(before) * 0.02L);
            }
            if (balance) { ++candidate.evidence; candidate.reasons.push_back("similar balance"); }
            // Kind alone is never enough. Require distinct support from the
            // account identity and another reliable provider detail.
            if ((suffix || name) && candidate.evidence >= 2)
                candidates.push_back(std::move(candidate));
        }
    }
    const auto bestFor = [&](bool byOld, std::size_t index) -> std::optional<Candidate> {
        std::vector<Candidate> matches;
        for (const auto& candidate : candidates)
            if ((byOld ? candidate.oldIndex : candidate.newIndex) == index) matches.push_back(candidate);
        if (matches.empty()) return std::nullopt;
        std::sort(matches.begin(), matches.end(), [](const Candidate& a, const Candidate& b) {
            return std::tie(a.evidence, a.nameScore) > std::tie(b.evidence, b.nameScore);
        });
        if (matches.size() > 1 && matches[0].evidence == matches[1].evidence && matches[0].nameScore == matches[1].nameScore)
            return std::nullopt;
        return matches.front();
    };
    std::vector<FeedLinkReplacement> result;
    for (const auto& candidate : candidates) {
        const auto oldBest = bestFor(true, candidate.oldIndex);
        const auto newBest = bestFor(false, candidate.newIndex);
        if (!oldBest || !newBest || oldBest->newIndex != candidate.newIndex || newBest->oldIndex != candidate.oldIndex)
            continue;
        const auto& old = stale[candidate.oldIndex];
        result.push_back({old.externalId, fresh[candidate.newIndex]->externalId,
                          old.accountId, old.accountName, candidate.reasons});
    }
    return result;
}

void includeEarlierFeedItems(Ledger& ledger, const std::string& provider,
                             const std::string& externalId, Date start, Date reach)
{
    const std::string requested = isoDate(start);
    const std::string earliest = isoDate(reach);
    if (requested < earliest)
        throw std::invalid_argument("The start date is earlier than the provider's history limit.");
    ledger.write([&](Database& db) {
        requireConnection(db, provider);
        auto link = db.prepare("SELECT start_date FROM feed_link WHERE provider=?1 AND external_account_id=?2");
        link.bind(1, provider).bind(2, externalId);
        if (!link.step())
            throw std::invalid_argument("That feed account is not linked.");
        if (requested >= link.text(0))
            throw std::invalid_argument("Choose a date earlier than the current download start.");
        db.prepare("UPDATE feed_link SET start_date=?1 WHERE provider=?2 AND external_account_id=?3")
            .bind(1, requested).bind(2, provider).bind(3, externalId).run();
    });
}

} // namespace core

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
    if (iso.size() != 10 || iso[4] != '-' || iso[7] != '-')
        return false;
    for (std::size_t i = 0; i < iso.size(); ++i)
        if (i != 4 && i != 7 && !std::isdigit(static_cast<unsigned char>(iso[i])))
            return false;
    const std::chrono::year_month_day day{std::chrono::year{std::stoi(iso.substr(0, 4))},
                                          std::chrono::month{static_cast<unsigned>(std::stoi(iso.substr(5, 2)))},
                                          std::chrono::day{static_cast<unsigned>(std::stoi(iso.substr(8, 2)))}};
    return day.ok();
}

bool validIso(const std::string& iso)
{
    return iso.size() == 10 && iso[4] == '-' && iso[7] == '-' &&
           std::all_of(iso.begin(), iso.end(), [](char c) { return c == '-' || std::isdigit(static_cast<unsigned char>(c)); });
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
        "SELECT id,?8,?4,?5,?6,?7,?9 FROM feed_item WHERE account_id=?1 AND provider=?2 AND provider_txn_id=?3 "
        "AND (posted<>?4 OR amount<>?5 OR description<>?6 OR external_account_id<>?8) ON CONFLICT DO NOTHING");
    const auto received = isoUtc(when);
    const std::string today = received.substr(0, 10);
    const std::string reach = isoDate(std::chrono::year_month_day{
        dayOf(today) - std::chrono::days{kSimpleFinReachDays - 1}});
    auto link = db.prepare("SELECT account_id, start_date FROM feed_link WHERE provider = ?1 AND external_account_id = ?2");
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
            // A ten-character date must be a real calendar day before the cutoff looks at it,
            // or an impossible one before the cutoff would be skipped without a word. Other
            // malformed text reaches the table's CHECK, which refuses it.
            if (item.posted.size() == start.size()) {
                if (!realDate(item.posted))
                    throw std::invalid_argument("A downloaded transaction has a date that isn't a real day.");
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
            }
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
    auto query = db.prepare("SELECT id, kind, credential_name FROM feed_connection WHERE disconnected IS NULL ORDER BY created DESC, rowid DESC LIMIT 1");
    if (!query.step())
        return std::nullopt;
    return FeedConnection{query.text(0), query.text(1), query.text(2)};
}

std::vector<FeedRequest> feedRequests(Database& db, Date today)
{
    using namespace std::chrono;
    const sys_days end(today);
    const auto reach = end - days{kSimpleFinReachDays - 1};
    std::vector<FeedRequest> requests;
    auto q = db.prepare("SELECT c.id,c.kind,c.credential_name,max(f.posted),"
                        "min(CASE WHEN NOT EXISTS (SELECT 1 FROM feed_item gap WHERE gap.provider=l.provider "
                        "AND gap.account_id=l.account_id AND gap.posted>=l.start_date) THEN l.start_date END) "
                        "FROM feed_connection c LEFT JOIN feed_link l ON l.provider=c.id "
                        "LEFT JOIN feed_item f ON f.provider=c.id AND f.account_id=l.account_id "
                        "WHERE c.disconnected IS NULL GROUP BY c.id ORDER BY c.created DESC,c.rowid DESC");
    while (q.step()) {
        auto start = end - days{kSimpleFinWindowDays - 1};
        if (!q.isNull(3))
            start = dayOf(q.text(3)) - days{7};
        if (!q.isNull(4))
            start = std::min(start, dayOf(q.text(4)));
        requests.push_back({{q.text(0), q.text(1), q.text(2)}, Date{std::clamp(start, reach, end)}, today});
    }
    return requests;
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

FeedConnection newFeedConnection(Database&, const std::string& kind, const std::string& random)
{
    if (kind != kSimpleFinProvider)
        throw std::invalid_argument("Unknown kind of feed connection: " + kind);
    FeedConnection connection{simpleFinConnectionId(random), kind, kSimpleFinCredential};
    connection.credentialName += "/" + connection.id;
    return connection;
}

void addFeedConnection(Ledger& ledger, const FeedConnection& connection, std::chrono::system_clock::time_point when)
{
    ledger.write([&](Database& db) {
        db.prepare("INSERT INTO feed_connection (id, kind, credential_name, created) VALUES (?1, ?2, ?3, ?4)")
            .bind(1, connection.id).bind(2, connection.kind).bind(3, connection.credentialName).bind(4, isoUtc(when)).run();
    });
}

namespace {
// Inside the caller's transaction. Saving cached rows during linking must
// not advance the connection's last-download time.
std::size_t storeLinked(Database& db, const FeedBatch& batch,
                        std::chrono::system_clock::time_point when = std::chrono::system_clock::now(), StoreResult* stats = nullptr)
{
    const auto added = storeItems(db, batch, when, stats);
    auto balance = db.prepare("INSERT INTO feed_balance(provider, external_account_id, balance_date, balance) VALUES (?1, ?2, ?3, ?4) "
                              "ON CONFLICT(provider, external_account_id, balance_date) DO UPDATE SET balance = excluded.balance");
    const auto linked = linkedExternalIds(db, batch.provider);
    for (const auto& account : batch.accounts) {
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
    result.added = storeLinked(db, batch, when, &result);
    std::vector<std::string> ids;
    for (const auto& account : batch.accounts)
        ids.push_back(account.externalId);
    db.prepare("INSERT INTO feed_sync(provider, last_download) VALUES (?1, ?2) "
               "ON CONFLICT(provider) DO UPDATE SET last_download = excluded.last_download")
        .bind(1, batch.provider).bind(2, isoUtc(when)).run();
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
        auto insertAccount = db.prepare("INSERT INTO account (name, kind) VALUES (?1, ?2)");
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
                const std::string name = choice.newName.empty() ? choice.externalName : choice.newName;
                if (name.empty())
                    throw std::invalid_argument("A new account needs a name.");
                nameTaken.reset();
                nameTaken.bind(1, name);
                const bool exists = nameTaken.step();
                nameTaken.reset();
                // Account names are unique ignoring case (the column's collation).
                if (exists || !chosenNames.insert(lower(name)).second)
                    throw std::invalid_argument("An account named \"" + name + "\" already exists.");
                const std::string lowerName = lower(lower(name) + " ");
                const bool card = (lowerName.find("credit") != std::string::npos || lowerName.find("card") != std::string::npos) &&
                                  lowerName.find("debit") == std::string::npos;
                insertAccount.bind(1, name).bind(2, card ? "credit_card" : "bank").run();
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

// The first word of the institution's name worth comparing, lower case.
std::string institutionWord(const std::string& institution)
{
    static const std::set<std::string> generic = {"the", "bank", "banks", "credit", "union", "financial", "federal", "national", "trust",
                                                  "savings", "first", "of", "and", "card", "cards", "services", "online", "www"};
    std::string word;
    for (std::size_t i = 0; i <= institution.size(); ++i) {
        if (i < institution.size() && std::isalnum(static_cast<unsigned char>(institution[i]))) {
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(institution[i])));
            continue;
        }
        if (word.size() >= 3 && !generic.count(word))
            return word;
        word.clear();
    }
    return {};
}

} // namespace

std::optional<LinkSuggestion> suggestLink(Database& db, const std::string& provider, const FeedAccount& feed, Date today)
{
    constexpr int kNearDays = 5;
    const auto taken = linkedAccountIds(db, provider);
    const std::string four = lastFourDigits(feed.name);
    const std::string word = institutionWord(feed.institution);
    Date balanceDay = today;
    if (validIso(feed.balanceDate))
        balanceDay = std::chrono::year_month_day{dayOf(feed.balanceDate)};

    struct Candidate {
        std::int64_t id;
        int recent;
        bool four, balance, institution;
        bool operator<(const Candidate& o) const
        {
            return std::tie(recent, four, balance, institution) < std::tie(o.recent, o.four, o.balance, o.institution);
        }
        bool sameEvidence(const Candidate& o) const { return !(*this < o) && !(o < *this); }
    };
    std::vector<Candidate> found;
    auto accounts = db.prepare("SELECT id, name FROM account WHERE closed = 0 AND kind IN ('bank', 'cash', 'credit_card') ORDER BY id");
    auto entries = db.prepare("SELECT t.date, sum(s.amount) FROM txn t JOIN split s ON s.txn_id = t.id "
                              "WHERE t.account_id = ?1 AND " + kContributes + " AND t.date >= ?2 GROUP BY t.id");
    std::string earliest;
    for (const auto& item : feed.items)
        if (validIso(item.posted) && (earliest.empty() || item.posted < earliest))
            earliest = item.posted;
    while (accounts.step()) {
        const std::int64_t id = accounts.integer(0);
        if (taken.count(id))
            continue;
        const std::string name = lower(accounts.text(1));
        Candidate candidate{id, 0, false, false, false};
        if (!earliest.empty()) {
            // Each entry pairs with one item at most: the same amount, nearby in time.
            std::vector<std::pair<std::chrono::sys_days, std::int64_t>> open;
            entries.reset();
            entries.bind(1, id).bind(2, isoDate(std::chrono::year_month_day{dayOf(earliest) - std::chrono::days{kNearDays}}));
            while (entries.step())
                open.emplace_back(dayOf(entries.text(0)), entries.integer(1));
            entries.reset();
            for (const auto& item : feed.items) {
                if (!validIso(item.posted))
                    continue;
                const auto day = dayOf(item.posted);
                const auto hit = std::find_if(open.begin(), open.end(), [&](const auto& e) {
                    return e.second == item.amount.cents() && std::chrono::abs(e.first - day) <= std::chrono::days{kNearDays};
                });
                if (hit != open.end()) {
                    ++candidate.recent;
                    open.erase(hit);
                }
            }
        }
        candidate.four = !four.empty() && name.find(four) != std::string::npos;
        candidate.balance = feed.balance && cashBalance(db, id, balanceDay) == feed.balance->cents();
        candidate.institution = !word.empty() && name.find(word) != std::string::npos;
        const bool enough = candidate.recent >= 2 || (candidate.four && (candidate.institution || candidate.balance)) ||
                            (candidate.balance && candidate.institution);
        if (enough)
            found.push_back(candidate);
    }
    if (found.empty())
        return std::nullopt;
    std::sort(found.begin(), found.end(), [](const Candidate& a, const Candidate& b) { return b < a; });
    if (found.size() > 1 && found[0].sameEvidence(found[1]))
        return std::nullopt; // Can't tell them apart: ask, don't guess.
    const Candidate& best = found.front();
    LinkSuggestion suggestion;
    suggestion.accountId = best.id;
    if (best.recent > 0)
        suggestion.reasons.push_back(std::to_string(best.recent) + (best.recent == 1 ? " recent amount matches" : " recent amounts match"));
    if (best.four)
        suggestion.reasons.push_back("last four digits " + four);
    if (best.balance)
        suggestion.reasons.push_back("balance matches");
    if (best.institution)
        suggestion.reasons.push_back("same institution");
    return suggestion;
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

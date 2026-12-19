// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/download.h"
#include "core/description.h"
#include "core/balances.h"
#include "core/dates.h"
#include "core/ledger.h"
#include "core/matcher.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_map>

namespace core {
namespace {
using Id = std::int64_t;

struct Item {
    Id account;
    std::string date;
    Id amount;
    std::string description;
};

// An inbox item belongs to its original local account even after unlinking.
Item pending(Database& db, Id item)
{
    auto q = db.prepare("SELECT account_id,posted,amount,description FROM effective_feed_item WHERE id=?1 "
                        "AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=?1) "
                        "AND NOT EXISTS (SELECT 1 FROM feed_conflict WHERE feed_item_id=?1 AND resolved=0) "
                        "AND NOT EXISTS (SELECT 1 FROM feed_ignore WHERE feed_item_id=?1)");
    q.bind(1, item);
    if (!q.step())
        throw std::invalid_argument("This download is no longer pending.");
    return {q.integer(0), q.text(1), q.integer(2), q.text(3)};
}

void link(Database& db, Id item, Id txn, bool accepted)
{
    auto prior = db.prepare("SELECT cleared FROM txn WHERE id=?1 AND cleared<>2 AND void=0 "
                            "AND NOT EXISTS (SELECT 1 FROM feed_match WHERE txn_id=?1)");
    prior.bind(1, txn);
    if (!prior.step())
        throw std::invalid_argument("This transaction cannot be matched.");
    const auto cleared = prior.integer(0);
    db.prepare("INSERT INTO feed_match(feed_item_id,txn_id) VALUES(?1,?2)").bind(1, item).bind(2, txn).run();
    db.prepare("INSERT INTO feed_match_state VALUES(?1,?2,?3)").bind(1, item).bind(2, cleared).bind(3, int(accepted)).run();
    if (!cleared)
        db.prepare("UPDATE txn SET cleared=1 WHERE id=?1").bind(1, txn).run();
}

void applyMatch(Database& db, const ItemSuggestion& suggestion, Id txn)
{
    const auto& choices = suggestion.candidates;
    auto chosen = std::find_if(choices.begin(), choices.end(), [txn](const auto& c) { return c.txnId == txn; });
    if (chosen == choices.end())
        throw std::invalid_argument("Choose a transaction from this download's candidates.");
    if (chosen->noAmount) {
        // A net-zero allocation isn't a blank amount. Never overwrite split
        // allocations, investment cash or one side of a paired transfer.
        db.prepare("UPDATE split SET amount=(SELECT amount FROM effective_feed_item WHERE id=?1) "
                   "WHERE txn_id=?2 AND amount=0 AND transfer_account_id IS NULL "
                   "AND (SELECT count(*) FROM split WHERE txn_id=?2)=1 "
                   "AND NOT EXISTS (SELECT 1 FROM invest WHERE txn_id=?2)")
            .bind(1, suggestion.feedItemId).bind(2, txn).run();
        if (!db.changes())
            throw std::invalid_argument("Enter the amount on the original transaction before matching.");
    }
    link(db, suggestion.feedItemId, txn, false);
}

Id acceptTransfer(Database& db, Id item, Id other)
{
    const auto a = pending(db, item), b = pending(db, other);
    auto side = [&](Id id, const Item& row, Id destination) {
        auto name = renameDownload(db, row.description);
        if (!name.byRule) {
            auto q = db.prepare("SELECT name FROM account WHERE id=?1");
            q.bind(1, destination);
            if (!q.step())
                throw std::invalid_argument("Transfer account unavailable.");
            name.payee = q.text(0);
        }
        db.prepare("INSERT INTO txn(account_id,date,payee) VALUES(?1,?2,?3)")
            .bind(1, row.account).bind(2, row.date).bind(3, name.payee).run();
        const Id txn = db.lastInsertId();
        db.prepare("INSERT INTO split(txn_id,seq,amount,transfer_account_id) VALUES(?1,0,?2,?3)")
            .bind(1, txn).bind(2, row.amount).bind(3, destination).run();
        const Id split = db.lastInsertId();
        link(db, id, txn, true);
        return std::pair{txn, split};
    };
    const auto left = side(item, a, b.account);
    const auto right = side(other, b, a.account);
    auto pair = db.prepare("UPDATE split SET partner_id=?2 WHERE id=?1");
    pair.bind(1, left.second).bind(2, right.second).run();
    pair.bind(1, right.second).bind(2, left.second).run();
    return left.first;
}

std::optional<Id> transferPartner(Database& db, Id account, Id item)
{
    for (const auto& s : suggestMatches(db, account))
        if (s.feedItemId == item && s.transfer)
            return s.transfer->item;
    return std::nullopt;
}

void requireChange(Database& db)
{
    if (!db.changes())
        throw std::invalid_argument("This selection is no longer available.");
}
} // namespace

AcceptanceDetails downloadAcceptanceDetails(Database& db, Id item)
{
    const Item row = pending(db, item);
    auto name = renameDownload(db, row.description);
    if (!name.categoryId) {
        auto memory = db.prepare("SELECT l.category_id FROM memorized_payee p JOIN memorized_line l "
                                 "ON l.memorized_id=p.id WHERE p.payee=?1 ORDER BY l.seq LIMIT 1");
        memory.bind(1, name.payee);
        if (memory.step()) name.categoryId = memory.optionalInteger(0);
    }
    return {row.date, name.payee, {}, row.amount, name.categoryId, std::nullopt};
}

std::vector<DownloadListItem> downloadedItems(Database& db, Id account)
{
    std::vector<DownloadListItem> result;
    auto query = db.prepare("SELECT f.id,f.posted,f.description,f.amount,g.feed_item_id FROM effective_feed_item f "
        "LEFT JOIN feed_ignore g ON g.feed_item_id=f.id LEFT JOIN feed_match m ON m.feed_item_id=f.id "
        "WHERE f.account_id=?1 AND m.feed_item_id IS NULL "
        "AND NOT EXISTS(SELECT 1 FROM feed_conflict c WHERE c.feed_item_id=f.id AND c.resolved=0) ORDER BY f.posted,f.id");
    query.bind(1, account);
    while (query.step())
        result.push_back({query.integer(0), query.text(1), query.text(2), query.integer(3), !query.isNull(4)});
    return result;
}

std::vector<DownloadConflict> downloadConflicts(Database& db, Id account)
{
    std::vector<DownloadConflict> result;
    std::unordered_map<Id, std::size_t> indexByItem;
    auto items = db.prepare("SELECT e.id,e.posted,e.amount,e.description,e.external_account_id,m.txn_id,coalesce(t.cleared,0) "
        "FROM effective_feed_item e JOIN feed_conflict c ON c.feed_item_id=e.id AND c.resolved=0 "
        "LEFT JOIN feed_match m ON m.feed_item_id=e.id LEFT JOIN txn t ON t.id=m.txn_id "
        "WHERE e.account_id=?1 GROUP BY e.id ORDER BY e.posted,e.id");
    items.bind(1, account);
    while (items.step()) {
        DownloadConflict row;
        row.feedItemId = items.integer(0);
        row.posted = items.text(1);
        row.amount = items.integer(2);
        row.description = items.text(3);
        row.sourceAccountId = items.text(4);
        if (!items.isNull(5)) {
            row.matchedTxn = items.integer(5);
            row.matchedReconciled = items.integer(6) == 2;
        }
        indexByItem.emplace(row.feedItemId, result.size());
        result.push_back(std::move(row));
    }
    auto versions = db.prepare("SELECT c.feed_item_id,c.id,c.posted,c.amount,c.description,c.received,c.external_account_id "
        "FROM feed_conflict c JOIN effective_feed_item e ON e.id=c.feed_item_id "
        "WHERE e.account_id=?1 AND c.resolved=0 ORDER BY c.feed_item_id,c.received,c.id");
    versions.bind(1, account);
    while (versions.step()) {
        const auto found = indexByItem.find(versions.integer(0));
        if (found == indexByItem.end()) continue;
        result[found->second].versions.push_back({versions.integer(1), versions.text(2), versions.text(4),
            versions.text(5), versions.integer(3), versions.text(6)});
    }
    return result;
}

namespace {
std::vector<Id> checkedVersionIds(Database& db, Id item, const std::vector<Id>& displayed)
{
    if (displayed.empty())
        throw std::invalid_argument("Refresh the download conflicts before resolving them.");
    auto query = db.prepare("SELECT id FROM feed_conflict WHERE feed_item_id=?1 AND resolved=0 ORDER BY id");
    query.bind(1, item);
    std::vector<Id> current;
    while (query.step()) current.push_back(query.integer(0));
    auto expected = displayed;
    std::sort(expected.begin(), expected.end());
    if (std::adjacent_find(expected.begin(), expected.end()) != expected.end() || expected != current)
        throw std::invalid_argument("The downloaded versions changed. Refresh the review list.");
    for (Id id : expected) {
        if (id <= 0) throw std::invalid_argument("Invalid downloaded version.");
    }
    return expected;
}

void resolveVersions(Database& db, Id item, const std::vector<Id>& ids)
{
    std::string sql = "UPDATE feed_conflict SET resolved=1 WHERE feed_item_id=?1 AND id IN (";
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i) sql += ',';
        sql.push_back('?');
        sql += std::to_string(i + 2);
    }
    sql += ')';
    auto update = db.prepare(sql);
    update.bind(1, item);
    for (std::size_t i = 0; i < ids.size(); ++i)
        update.bind(static_cast<int>(i + 2), ids[i]);
    update.run();
}
} // namespace

void keepCurrentDownload(Ledger& ledger, Id item, const std::vector<Id>& displayedVersions)
{
    ledger.write([&](Database& db) {
        const auto ids = checkedVersionIds(db, item, displayedVersions);
        resolveVersions(db, item, ids);
    });
}

void useLatestDownload(Ledger& ledger, Id item, const std::vector<Id>& displayedVersions)
{
    ledger.write([&](Database& db) {
        const auto ids = checkedVersionIds(db, item, displayedVersions);
        auto latest = db.prepare("SELECT posted,amount,description FROM feed_conflict WHERE feed_item_id=?1 "
                                 "AND resolved=0 ORDER BY received DESC,id DESC LIMIT 1");
        latest.bind(1, item);
        if (!latest.step()) throw std::invalid_argument("Refresh the download conflicts before resolving them.");
        const std::string posted = latest.text(0), description = latest.text(2);
        const auto amount = latest.integer(1);
        auto match = db.prepare("SELECT m.txn_id,t.cleared FROM feed_match m JOIN txn t ON t.id=m.txn_id WHERE m.feed_item_id=?1");
        match.bind(1, item);
        if (match.step()) {
            const Id txn = match.integer(0);
            if (match.integer(1) == 2)
                throw std::invalid_argument("This download is matched to a reconciled transaction and cannot be changed.");
            releaseMatch(db, txn);
        }
        db.prepare("INSERT INTO feed_item_review(feed_item_id,posted,amount,description) VALUES(?1,?2,?3,?4) "
                   "ON CONFLICT(feed_item_id) DO UPDATE SET posted=excluded.posted,amount=excluded.amount,description=excluded.description")
            .bind(1, item).bind(2, posted).bind(3, amount).bind(4, description).run();
        resolveVersions(db, item, ids);
    });
}

static Id acceptItem(Ledger& ledger, Id item, const std::optional<Id>* expected, const AcceptanceDetails* details = nullptr)
{
    Id txn = 0;
    ledger.write([&](Database& db) {
        const auto row = pending(db, item);
        const auto partner = transferPartner(db, row.account, item);
        if (expected && partner != *expected)
            throw std::invalid_argument("This transfer suggestion has changed.");
        if (partner) {
            if (details)
                throw std::invalid_argument("Edit the transfer's paired entries from the register after accepting it.");
            txn = acceptTransfer(db, item, *partner);
            return;
        }
        auto name = renameDownload(db, row.description);
        if (!name.categoryId) {
            auto memory = db.prepare("SELECT l.category_id FROM memorized_payee p JOIN memorized_line l "
                                     "ON l.memorized_id=p.id WHERE p.payee=?1 ORDER BY l.seq LIMIT 1");
            memory.bind(1, name.payee);
            if (memory.step())
                name.categoryId = memory.optionalInteger(0);
        }
        const std::string requestedDate = details ? details->date : row.date;
        const std::string payee = details ? details->payee : name.payee;
        const auto amount = details ? details->amount : row.amount;
        auto category = name.categoryId;
        std::optional<Id> transfer;
        if (details) {
            category = details->category;
            transfer = details->transfer;
            if (category && transfer)
                throw std::invalid_argument("Choose a category or a transfer destination, not both.");
        }
        if (payee.empty())
            throw std::invalid_argument("Enter a payee before accepting this download.");
        const auto validDate = parseDate(requestedDate, DateOrder::YearMonthDay,
                                        std::chrono::year{2000}/1/1, std::chrono::year{2000}/1/1);
        if (!validDate || isoDate(*validDate) != requestedDate)
            throw std::invalid_argument("Enter the transaction date as YYYY-MM-DD.");
        const std::string date = isoDate(*validDate);
        if (transfer && amount == std::numeric_limits<std::int64_t>::min())
            throw std::invalid_argument("That amount is too large for a transfer.");
        db.prepare("INSERT INTO txn(account_id,date,payee,memo) VALUES(?1,?2,?3,?4)")
            .bind(1, row.account).bind(2, date).bind(3, payee).bind(4, details ? details->memo : std::string{}).run();
        txn = db.lastInsertId();
        db.prepare("INSERT INTO split(txn_id,seq,amount,category_id,transfer_account_id) VALUES(?1,0,?2,?3,?4)")
            .bind(1, txn).bind(2, amount).bind(3, category).bind(4, transfer).run();
        if (transfer) {
            auto destination = db.prepare("SELECT id FROM account WHERE id=?1 AND id<>?2 AND closed=0");
            destination.bind(1, *transfer).bind(2, row.account);
            if (!destination.step())
                throw std::invalid_argument("Choose a different open account for the transfer.");
            db.prepare("INSERT INTO txn(account_id,date,payee,memo) VALUES(?1,?2,?3,?4)")
                .bind(1, *transfer).bind(2, date).bind(3, payee).bind(4, details ? details->memo : std::string{}).run();
            const Id partnerTxn = db.lastInsertId();
            db.prepare("INSERT INTO split(txn_id,seq,amount,transfer_account_id) VALUES(?1,0,?2,?3)")
                .bind(1, partnerTxn).bind(2, -amount).bind(3, row.account).run();
            const Id partnerSplit = db.lastInsertId();
            db.prepare("UPDATE split SET partner_id=?2 WHERE txn_id=?1 AND seq=0").bind(1, txn).bind(2, partnerSplit).run();
            db.prepare("UPDATE split SET partner_id=(SELECT id FROM split WHERE txn_id=?1 AND seq=0) WHERE id=?2")
                .bind(1, txn).bind(2, partnerSplit).run();
        }
        link(db, item, txn, true);
    });
    return txn;
}

Id accept(Ledger& ledger, Id item)
{
    return acceptItem(ledger, item, nullptr);
}

Id acceptReviewed(Ledger& ledger, Id item, std::optional<Id> partner)
{
    return acceptItem(ledger, item, &partner);
}

Id acceptReviewed(Ledger& ledger, Id item, std::optional<Id> partner, const AcceptanceDetails& details)
{
    return acceptItem(ledger, item, &partner, &details);
}

void rejectTransfer(Ledger& ledger, Id item, Id other)
{
    ledger.write([&](Database& db) {
        if (transferPartner(db, pending(db, item).account, item) != other)
            throw std::invalid_argument("This transfer suggestion has changed.");
        for (Id id : {item, other})
            db.prepare("INSERT INTO review(kind,state,resolved) VALUES('not_transfer',?1,1)")
                .bind(1, std::to_string(id)).run();
    });
}

void match(Ledger& ledger, Id item, Id txn)
{
    ledger.write([&](Database& db) {
        for (const auto& suggestion : suggestMatches(db, pending(db, item).account)) {
            if (suggestion.feedItemId == item) {
                applyMatch(db, suggestion, txn);
                return;
            }
        }
        throw std::invalid_argument("This download has no matching transaction.");
    });
}

std::size_t acceptAll(Ledger& ledger, Id account)
{
    std::size_t count = 0;
    ledger.write([&](Database& db) {
        // Score once. An earlier match in this batch must not train the next.
        for (const auto& suggestion : suggestMatches(db, account)) {
            if (suggestion.transfer) {
                acceptTransfer(db, suggestion.feedItemId, suggestion.transfer->item);
                ++count;
            } else if (suggestion.outcome == MatchOutcome::Suggested && suggestion.confidence >= kAutoAcceptConfidence
                && suggestion.suggestedTxnId) {
                applyMatch(db, suggestion, *suggestion.suggestedTxnId);
                ++count;
            }
        }
    });
    return count;
}

void ignore(Ledger& ledger, Id item)
{
    ledger.write([&](Database& db) {
        pending(db, item);
        db.prepare("INSERT INTO feed_ignore VALUES(?1)").bind(1, item).run();
    });
}

void restore(Ledger& ledger, Id item)
{
    ledger.write([&](Database& db) {
        db.prepare("DELETE FROM feed_ignore WHERE feed_item_id=?1").bind(1, item).run();
        requireChange(db);
    });
}

void releaseMatch(Database& db, Id txn)
{
    auto q = db.prepare("SELECT t.cleared,s.prior_cleared FROM feed_match m JOIN txn t ON t.id=m.txn_id "
                        "LEFT JOIN feed_match_state s USING(feed_item_id) WHERE t.id=?1");
    q.bind(1, txn);
    if (!q.step() || q.integer(0) == 2)
        throw std::invalid_argument("Choose a matched transaction that hasn't been reconciled.");
    // Pre-migration links have no saved status. Leave it intact.
    const auto prior = q.optionalInteger(1);
    if (q.step())
        throw std::invalid_argument("This transaction has multiple legacy matches.");
    db.prepare("DELETE FROM feed_match WHERE txn_id=?1").bind(1, txn).run();
    if (prior)
        db.prepare("UPDATE txn SET cleared=?1 WHERE id=?2 AND cleared<>?1").bind(1, *prior).bind(2, txn).run();
}

void unmatch(Ledger& ledger, Id txn)
{
    ledger.write([&](Database& db) { releaseMatch(db, txn); });
}

void learnDownloadName(Database& db, Id txn, const std::string& payee)
{
    if (payee.empty())
        return;
    auto q = db.prepare("SELECT f.description FROM feed_match m JOIN feed_match_state s USING(feed_item_id) "
                        "JOIN effective_feed_item f ON f.id=m.feed_item_id WHERE m.txn_id=?1 AND s.accepted=1");
    q.bind(1, txn);
    if (!q.step())
        return;
    const auto name = downloadedName(q.text(0));
    if (name.empty())
        return;
    // Reuse the winning rule (including its optional category) on a second rename.
    auto existing = db.prepare("SELECT id FROM rename_rule WHERE pattern=?1 OR "
                               "(match_kind='start' AND pattern=substr(?1,1,length(pattern))) "
                               "ORDER BY match_kind='exact' DESC,length(pattern) DESC LIMIT 1");
    existing.bind(1, name);
    if (existing.step()) {
        db.prepare("UPDATE rename_rule SET payee=?1 WHERE id=?2").bind(1, payee).bind(2, existing.integer(0)).run();
        return;
    }
    // Only shorten to a literal prefix: a nickname must not match unrelated shops.
    db.prepare("INSERT INTO rename_rule(pattern,match_kind,payee) "
               "SELECT CASE WHEN substr(?1,1,length(?2))=?2 COLLATE NOCASE THEN ?2 ELSE ?1 END,"
               "CASE WHEN length(?1)>length(?2) THEN 'start' ELSE 'exact' END,?2")
        .bind(1, name).bind(2, payee).run();
}

void editRule(Ledger& ledger, Id id, const RenameRule& rule)
{
    ledger.write([&](Database& db) {
        db.prepare("UPDATE rename_rule SET pattern=?1,match_kind=?2,payee=?3,category_id=?4 WHERE id=?5")
            .bind(1, rule.pattern).bind(2, rule.exact ? "exact" : "start").bind(3, rule.payee)
            .bind(4, rule.categoryId).bind(5, id).run();
        requireChange(db);
    });
}

void removeRule(Ledger& ledger, Id id)
{
    ledger.write([&](Database& db) {
        db.prepare("DELETE FROM rename_rule WHERE id=?1").bind(1, id).run();
        requireChange(db);
    });
}
} // namespace core

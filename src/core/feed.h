// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/dates.h"
#include "core/money.h"

#include <chrono>
#include <functional>
#include <map>
#include <cstdint>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace core {

class Database;
class Ledger;

// A failure to reach or understand a provider. The message is safe to show
// and to log: it never holds a credential, an access URL or a response.
class FeedError : public std::runtime_error {
public:
    enum class Category { General, NeedsSignIn };
    explicit FeedError(const std::string& message, Category category = Category::General)
        : std::runtime_error(message), category_(category) {}
    Category category() const { return category_; }

private:
    Category category_;
};

struct PostedItem {
    std::string transactionId;
    std::string posted; // YYYY-MM-DD in the bank's calendar
    Money amount; // Signed change to the account balance
    std::string description;
    std::string raw; // Original transaction only, never credentials or headers
};

struct FeedAccount {
    std::string externalId;
    std::string name;
    std::vector<PostedItem> items;
    // What the provider says about the account itself, where it says it.
    std::string institution = {};
    std::optional<Money> balance = {};
    std::string balanceDate = {}; // YYYY-MM-DD, empty when unknown
};

struct FeedBatch {
    std::string provider; // Stable identifier, independent of display name
    std::vector<FeedAccount> accounts;
    std::vector<std::string> messages = {}; // The provider's own notices, for the person to read
    bool accountListComplete = false; // A valid, complete provider account list; empty lists are valid
};

// One authenticated connection. Adapters own credentials, protocol limits,
// pagination and pending-item filtering. Fetch on a worker before writing.
// Report failures by exception without including secrets in the message.
class FeedProvider {
public:
    virtual ~FeedProvider() = default;
    virtual FeedBatch fetchPosted(Date first, Date last) = 0; // Inclusive
};

// A connection to a feed provider, as the ledger keeps it (decision 9). The
// secret is in the credential store under `credentialName`, never here.
struct FeedConnection {
    std::string id; // The `provider` of everything it downloads
    std::string kind; // "simplefin"
    std::string credentialName;
    std::string name = "SimpleFIN";
    bool active = true;
};

enum class FeedFailure { None, NeedsSignIn, DownloadFailed };

struct FeedConnectionInfo {
    FeedConnection connection;
    std::string lastDownload;
    FeedFailure lastFailure = FeedFailure::None;
    std::size_t linked = 0;
    std::size_t ignored = 0;
    std::size_t undecided = 0;
    bool accountsKnown = false;
};

struct FeedAccountLink {
    std::string externalId;
    std::int64_t accountId = 0;
    std::string accountName;
    bool stale = false;
};

struct FeedAccountDownloadInfo {
    FeedConnection connection;
    std::string externalAccountName;
    std::string externalAccountId;
    std::string startDate;
    std::string lastSeen;
    std::string lastDownload;
    FeedFailure lastFailure = FeedFailure::None;
    bool stale = false;
};

struct FeedRequest {
    FeedConnection connection;
    Date first;
    Date last;
};

struct FeedLinkRecovery {
    std::string externalId;
    std::int64_t accountId = 0;
    std::string accountName;
    std::string startDate;
    std::string defaultStartDate;
};

// Active connections only, newest first. Snapshot these before network I/O.
std::vector<FeedRequest> feedRequests(Database& db, Date today);
// Connections for the manager, newest first, with provider account counts.
std::vector<FeedConnectionInfo> feedConnections(Database& db);
std::vector<FeedAccountDownloadInfo> feedAccountDownloadInfos(Database& db, std::int64_t accountId);
std::vector<FeedAccount> savedFeedAccounts(Database& db, const std::string& provider);
std::vector<FeedAccountLink> feedAccountLinks(Database& db, const std::string& provider);

struct FeedLinkPreview {
    std::string externalId;
    std::string fromAccount;
    std::string toAccount;
    std::size_t pending = 0;
    std::size_t matched = 0;
    std::size_t conflicts = 0;
    bool unlink = false;
    bool destinationClosed = false;
    std::vector<std::string> otherConnections;
};

// Preview and apply a repair to an existing link. A null destination unlinks it.
// A replacement ID changes the provider key while retaining its start date.
FeedLinkPreview previewFeedLinkChange(Database& db, const std::string& provider,
                                      const std::string& externalId,
                                      std::optional<std::int64_t> destinationAccountId,
                                      std::optional<std::string> replacementExternalId = std::nullopt);
void changeFeedLink(Ledger& ledger, const std::string& provider, const std::string& externalId,
                    std::optional<std::int64_t> destinationAccountId,
                    std::optional<std::string> replacementExternalId = std::nullopt);
void renameFeedConnection(Ledger& ledger, const std::string& provider, const std::string& name);
// A safe operational status, deliberately kept outside the edit history.
void recordFeedFailure(Database& db, const std::string& provider, FeedFailure failure);
std::optional<std::string> linkStartDate(Database& db, const std::string& provider,
                                         const std::string& externalId);
std::vector<FeedLinkRecovery> feedLinksNeedingRecovery(Database& db, const std::string& provider,
                                                      Date today, Date reach);
void disconnectFeed(Ledger& ledger, const FeedConnection& connection,
                    const std::function<void(const FeedConnection&)>& removeCredential);

// The newest active connection, if the ledger has one.
std::optional<FeedConnection> latestFeedConnection(Database& db);

// A connection for a claim about to be made: `kind`'s ID with the random
// part, and a credential name unique across ledgers. The connection is
// stored by addFeedConnection.
FeedConnection newFeedConnection(Database& db, const std::string& kind, const std::string& random);

// Records the connection, undoably. `when` is its creation time (UTC).
void addFeedConnection(Ledger& ledger, const FeedConnection& connection,
                       std::chrono::system_clock::time_point when = std::chrono::system_clock::now());

// Stores the batch's items for the accounts linked in feed_link under the
// batch's provider; unlinked accounts stay out, and so do items posted
// before the link's start date. Returns newly stored items. Matching to
// ledger entries is a separate step.
std::size_t storeFeed(Database& db, const FeedBatch& batch);

// What storing a download did.
struct StoreResult {
    std::size_t added = 0;
    std::map<std::int64_t, std::size_t> byAccount;
    struct Skipped {
        std::size_t count = 0;
        std::string earliestDate;
    };
    std::map<std::int64_t, Skipped> skippedByAccount;
    std::vector<std::string> newAccounts; // IDs of feed accounts neither linked nor ignored
    std::vector<FeedAccountLink> staleLinks; // Newly absent from a complete, non-empty account list
};

// storeFeed, then the new-account check, for a batch from a live fetch or
// from a saved response alike. Nothing is downloaded for a new account until
// the person chooses what to do with it.
//
// It also keeps, for the linked accounts, the balance the provider reported
// on its date (one row per account per day; a newer report that day
// replaces it), and the time of this download (`when`, UTC), all in one
// transaction with the items. These are downloaded data, never in the edit
// history, and storing never creates a transaction: that is for the person
// to accept or match. Throws std::invalid_argument, storing nothing, if the
// batch's provider isn't a connection of the ledger.
StoreResult storeDownload(Database& db, const FeedBatch& batch,
                          std::chrono::system_clock::time_point when = std::chrono::system_clock::now());

// The first day a newly linked account downloads from: the later of `reach`
// and the day after its newest reconciled point. Future, cleared and uncleared
// transactions do not move the cutoff.
std::string defaultStartDate(Database& db, std::int64_t accountId, Date today, Date reach);

// What the person chose for one unlinked feed account.
struct LinkChoice {
    std::string externalId;
    std::string externalName; // The feed's name, which a new account takes by default
    enum class Kind { Skip, Existing, New, Ignore } kind = Kind::Skip;
    std::int64_t accountId = 0; // Existing
    std::string newName;        // New account name
    bool newNameProvided = false; // Preserve an explicitly empty UI value for validation.
    std::string newKind;        // New: bank, cash, credit_card, asset, liability or investment
    std::string newTaxTreatment; // New investment: taxable, tax_deferred or tax_free

    LinkChoice() = default;
    LinkChoice(std::string id, std::string name, Kind choiceKind = Kind::Skip, std::int64_t existingAccount = 0,
               std::string accountName = {}, std::string accountKind = {}, std::string taxTreatment = {})
        : externalId(std::move(id)), externalName(std::move(name)), kind(choiceKind), accountId(existingAccount),
          newName(std::move(accountName)), newKind(std::move(accountKind)), newTaxTreatment(std::move(taxTreatment)) {}
};

// Defaults shown when creating a ledger account from a provider account.
std::string suggestedFeedAccountName(const std::string& providerName);
std::string suggestedFeedAccountKind(const std::string& providerName);
std::string suggestedFeedAccountTaxTreatment(const std::string& providerName);

// If provided, the cached batch seeds newly linked accounts in the same write.
// Links the chosen feed accounts, creating the new accounts, and remembers
// the ignored ones, as one undoable change. A linked account's ignore, if
// it had one, is removed in the same change. Skips (decide later) write
// nothing and leave the account new; if every choice is a skip, nothing is
// written at all. Throws std::invalid_argument, with nothing changed and
// a message to show, when the provider isn't a connection of the ledger, a Hasten account would take two feed accounts, a
// feed account is already linked or chosen twice, an account is missing or
// a new name is taken. Returns the number linked (ignored ones aren't counted).
std::size_t linkFeedAccounts(Ledger& ledger, const std::string& provider, const std::vector<LinkChoice>& choices,
                             Date today, Date reach, const FeedBatch* cached = nullptr);

// Moves one existing link's cutoff earlier, within provider reach, as one undoable change.
void includeEarlierFeedItems(Ledger& ledger, const std::string& provider,
                             const std::string& externalId, Date start, Date reach);

// Of the provider's account IDs, those neither linked nor ignored: the new
// accounts the person has yet to decide about. In the order given, without
// repeats. Provider-generic: file imports use it too.
std::vector<std::string> newFeedAccounts(Database& db, const std::string& provider, const std::vector<std::string>& externalIds);

std::set<std::string> ignoredExternalIds(Database& db, const std::string& provider);
std::set<std::string> linkedExternalIds(Database& db, const std::string& provider);
std::set<std::int64_t> linkedAccountIds(Database& db, const std::string& provider);

// A guess at which Hasten account a feed account feeds, with the evidence
// in decision 9's order. Never linked without the person's choice.
struct LinkSuggestion {
    std::string externalId;
    std::optional<std::int64_t> accountId;
    std::vector<std::string> reasons; // For display: "5 recent amounts match", ...
};
std::vector<LinkSuggestion> suggestLinks(Database& db, const std::string& provider,
                                         const std::vector<FeedAccount>& accounts, Date today);
std::optional<LinkSuggestion> suggestLink(Database& db, const std::string& provider, const FeedAccount& account,
                                          Date today);

struct FeedLinkReplacement {
    std::string oldExternalId;
    std::string newExternalId;
    std::int64_t accountId = 0;
    std::string accountName;
    std::vector<std::string> reasons;
};
// Explicit, unambiguous replacement candidates for linked IDs absent from
// the current batch. Candidates are offered for review and never applied.
std::vector<FeedLinkReplacement> suggestFeedLinkReplacements(
    Database& db, const std::string& provider, const std::vector<FeedAccount>& currentAccounts);

// The last four digits in an account's name, or "" if it has none: the last
// run of four or more digits, its final four.
std::string lastFourDigits(const std::string& name);

} // namespace core

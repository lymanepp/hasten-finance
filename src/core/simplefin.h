// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/feed.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// SimpleFIN's protocol, without any network or Qt: reading the /accounts
// answer, planning requests inside the provider's limits, and checking the
// addresses we are given. https://www.simplefin.org/protocol.html
namespace core {

// The kind of provider. A connection's own ID, the `provider` value stored
// with its items, links, ignores and balances, is this and a colon and a
// random part made when the connection is claimed: "simplefin:3f2a…". It is
// kept in the ledger (feed_connection), never derived from the access URL, so two
// connections whose accounts reuse an external ID stay apart.
inline constexpr const char* kSimpleFinProvider = "simplefin";
inline constexpr const char* kSimpleFinCredential = "Hasten/SimpleFIN"; // Prefix for new names, also the legacy trial name
inline constexpr const char* kSimpleFinUserAgent = "hasten-feed/0.1";   // A bare default is turned away by SimpleFIN's firewall
inline constexpr int kSimpleFinReachDays = 90;  // A request reaches back at most this far
inline constexpr int kSimpleFinWindowDays = 45; // and covers at most this many days

// Reads the answer of GET /accounts. Only posted transactions are kept (a
// transaction whose `posted` is 0, or that says it is pending, is skipped).
// Each item's `raw` is that transaction's own JSON text. Dates are the
// calendar date in UTC of the posted timestamp: SimpleFIN stamps a posting
// with the bank's day at midnight UTC, so UTC gives the bank's date whatever
// zone this computer is in. Throws FeedError for anything malformed, a
// repeated account ID included; the message never quotes the input.
FeedBatch parseSimpleFin(std::string_view json);

// Reads saved answers (one per window, as a fetch keeps them) into the batch
// a live fetch would have returned. Throws FeedError if any is malformed.
// The batch is for `connection`, the ID its items are stored under.
FeedBatch parseSimpleFinResponses(const std::vector<std::string>& responses, const std::string& connection);

// "simplefin:" and `random`, a connection's ID. Throws std::invalid_argument
// if `random` is empty or holds anything but letters, digits and hyphens.
std::string simpleFinConnectionId(const std::string& random);

// "YYYY-MM-DD" of a Unix timestamp, in UTC. Throws FeedError outside 1970..9999.
std::string dateFromUnix(std::int64_t seconds);

// The days a download covers, inclusive.
struct FetchWindow {
    Date first;
    Date last;
};

// Splits [first, last] into windows of at most kSimpleFinWindowDays, oldest
// first, after cutting the start so the whole range spans at most
// kSimpleFinReachDays ending at `last`. Empty if last is before first.
std::vector<FetchWindow> fetchWindows(Date first, Date last);

// The start-date and end-date query values for a window: midnight UTC at its
// start, and midnight UTC after its last day (SimpleFIN's end is exclusive).
struct UnixRange {
    std::int64_t start;
    std::int64_t end;
};
UnixRange requestRange(const FetchWindow& window);

// Joins what several windows returned into one batch: an account's items by
// transaction ID (the first copy wins), its details from the latest window.
FeedBatch mergeBatches(std::vector<FeedBatch> batches);

// Runs `fetch` for each window of [first, last], oldest first, and merges the
// answers. A failure in any window propagates and nothing is returned, so a
// download is whole or absent, never half of one.
FeedBatch fetchWindowed(Date first, Date last, const std::function<FeedBatch(const FetchWindow&)>& fetch);

// An access URL taken apart. `base` has no credentials in it.
struct AccessUrl {
    std::string base; // https://host[:port]/path, no trailing slash
    std::string user;
    std::string password;
};

// Accepts only HTTPS addresses on simplefin.org or below it, with a user
// name and password. Throws FeedError (never quoting the address) otherwise.
AccessUrl parseAccessUrl(std::string_view url);

// The claim address inside a setup token (Base64 of an HTTPS address on
// simplefin.org). Throws FeedError if it is anything else.
std::string claimUrlFromToken(std::string_view token);

// Accepts the access URL that a claim returned, or throws FeedError.
void checkAccessUrl(std::string_view url);

} // namespace core

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/credential.h"
#include "core/feed.h"
#include "core/simplefin.h"

#include <memory>
#include <functional>
#include <string>
#include <vector>
#include <QUrl>

// SimpleFIN over HTTPS, with no widgets: the app uses it, and so can a
// headless command that runs on a schedule (phase 4, step 9). Calls block;
// run them off the UI thread. Failures are core::FeedError or
// core::CredentialError, whose messages never hold the access URL.
namespace feedclient {

// Test seam for exercising the real HTTP request code against a loopback server.
using RequestUrlMapper = std::function<QUrl(const QUrl&)>;

// What one fetch brought back: SimpleFIN's answers as received (one per
// window of at most 45 days, oldest first), and what they say. The answers
// may be saved and stored later: core::parseSimpleFinResponses() turns saved
// ones back into the batch, and core::storeDownload() stores either.
struct FeedDownload {
    std::vector<std::string> responses;
    core::FeedBatch batch;
};

class SimpleFinClient {
public:
    // `connection` is the connection's ID (core::simpleFinConnectionId), which
    // the batch carries as its provider.
    SimpleFinClient(std::shared_ptr<core::CredentialStore> credentials, std::string connection,
                    RequestUrlMapper requestUrlMapper = {})
        : credentials_(std::move(credentials)), connection_(std::move(connection)), requestUrlMapper_(std::move(requestUrlMapper)) {}

    // Posted transactions from first to last inclusive, cut to SimpleFIN's
    // 90-day reach and fetched in windows of at most 45 days. All or
    // nothing: a failure in any window returns nothing.
    FeedDownload download(core::Date first, core::Date last);

    // Exchanges a setup token, once, for the access URL, and keeps that in
    // `credentials` (it is never returned or logged).
    static void claim(const std::string& setupToken, core::CredentialStore& credentials,
                      RequestUrlMapper requestUrlMapper = {});

private:
    std::shared_ptr<core::CredentialStore> credentials_;
    std::string connection_;
    RequestUrlMapper requestUrlMapper_;
};

// A core::FeedProvider over the client, for code that wants the interface.
class SimpleFinProvider final : public core::FeedProvider {
public:
    SimpleFinProvider(std::shared_ptr<core::CredentialStore> credentials, std::string connection)
        : client_(std::move(credentials), std::move(connection)) {}
    core::FeedBatch fetchPosted(core::Date first, core::Date last) override { return client_.download(first, last).batch; }

private:
    SimpleFinClient client_;
};

} // namespace feedclient

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "feedclient/simplefinclient.h"
#include <QDate>
#include <QDateTime>
#include <QStringList>
#include <map>

namespace feedclient {
inline core::Date dateOf(QDate date) { return std::chrono::year{date.year()} / date.month() / date.day(); }
using Fetch = std::function<FeedDownload(const core::FeedConnection&, core::Date, core::Date)>;
using Failure = std::function<void(const core::FeedRequest&, core::FeedFailure)>;
FeedDownload fetchSimpleFin(const core::FeedConnection& connection, core::Date first, core::Date last);

struct Delivery {
    core::FeedBatch batch;
    core::Date first;
    core::StoreResult stored;
};
struct Summary {
    std::vector<Delivery> deliveries;
    std::vector<std::pair<std::string, core::FeedFailure>> failures;
    QStringList errors;
    QString message(core::Database& db) const;
};

// A worker only fetches. Its caller decides whether to store or queue each result.
using Receive = std::function<void(const core::FeedRequest&, FeedDownload)>;
QStringList fetchEach(const std::vector<core::FeedRequest>& requests, const Fetch& fetch, const Receive& receive,
                      const Failure& failure = {});
QString inboxPath(const QString& ledger);
std::vector<std::string> staleConnections(core::Database& db, QDateTime now);
bool backgroundFetch(const QString& ledger, const Fetch& fetch = fetchSimpleFin);
Summary drainInbox(core::Database& db, const QString& ledger);
} // namespace feedclient

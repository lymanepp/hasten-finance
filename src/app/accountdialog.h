// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/feed.h"

#include <QDialog>
#include <cstdint>
#include <functional>
#include <vector>

// An account's details: what it is and a summary of its activity.
// Read-only until account editing arrives.
class AccountDialog final : public QDialog {
    Q_OBJECT
public:
    using DownloadStatus = std::function<QString(const core::FeedAccountDownloadInfo&)>;
    // `balance` is the account bar's total, in cents, holdings included.
    AccountDialog(core::Database& db, std::int64_t account, std::int64_t balance,
                  std::vector<core::FeedAccountDownloadInfo> downloads, DownloadStatus downloadStatus,
                  QWidget* parent);

signals:
    void connectionsRequested(QString provider, QString externalAccountId);

private:
    void setDownloadStatus(std::size_t index, const QString& status);
};

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "connectdialog.h"
#include "feedclient/sync.h"

#include <QDialog>
#include <map>

class QLabel;
class QListWidget;
class QPushButton;
namespace core { class Database; class Ledger; }

enum class FeedCredentialState { Present, Missing, Unavailable };

class ConnectionsDialog final : public QDialog {
    Q_OBJECT
public:
    using CredentialCheck = std::function<FeedCredentialState(const core::FeedConnection&)>;
    using DownloadCache = std::map<std::string, feedclient::Delivery>;

    ConnectionsDialog(core::Database& db, core::Ledger& ledger, DownloadCache& cached,
                      CredentialCheck credentialCheck, QWidget* parent = nullptr);

    void refresh();
    void setBusy(bool busy);
    void showNewAccounts(const std::string& provider);
    void showFeedAccount(const std::string& provider, const std::string& externalAccountId);
    static QString formatStatus(const core::FeedConnection& connection, core::FeedFailure failure,
                                const CredentialCheck& credentialCheck);

signals:
    void addRequested();
    void downloadRequested(QString provider);
    void replaceTokenRequested(QString provider);
    void disconnectRequested(QString provider);
    void backgroundPreferenceRequested();
    void historyChanged();
    void accountChoicesSaved(QString provider, bool linked, QString recoveryStart);
    void recoveryIncluded(QString provider, QString startDate);

private:
    void selectionChanged();
    void refreshSelected();
    QString statusText(const core::FeedConnectionInfo& info) const;
    core::FeedBatch batchFor(const std::string& provider) const;
    void clearFilter();

    core::Database& db_;
    core::Ledger& ledger_;
    DownloadCache& cached_;
    CredentialCheck credentialCheck_;
    QListWidget* connections_;
    QLabel* selectedName_;
    QLabel* status_;
    QLabel* lastDownload_;
    QLabel* lastError_;
    QLabel* counts_;
    ConnectionAccountsPane* accounts_;
    QPushButton* download_;
    QPushButton* rename_;
    QPushButton* replace_;
    QPushButton* disconnect_;
    QPushButton* saveChoices_;
    QPushButton* background_;
    bool busy_ = false;
    std::string filteredProvider_;
    std::set<std::string> filter_;
    std::string selectedProvider_;
};

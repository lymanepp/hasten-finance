// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/feed.h"
#include "downloadpanel.h"
#include "feedclient/sync.h"
#include "feedclient/schedule.h"

#include <QMainWindow>
#include <QDate>
#include <QPointer>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

class QDockWidget;
class ReconcileDialog;
class ConnectionsDialog;
class QLabel;
class QPushButton;
class QLineEdit;
class QLockFile;
class QMenu;
class QTableView;
class QTreeWidget;
class QTreeWidgetItem;
class RegisterModel;
class RegisterView;
enum class FeedCredentialState;
namespace core { class Database; class Ledger; }

// What reaches the bank: tests replace it. Both calls block, so the window
// runs them on a worker thread.
struct FeedServices {
    // Posted transactions from first to last, inclusive.
    std::function<feedclient::FeedDownload(const core::FeedConnection& connection, core::Date first, core::Date last)> download;
    // Exchanges a setup token for access, which is kept in the credential store under the connection's credential name.
    std::function<void(const core::FeedConnection& connection, const std::string& setupToken)> claim;
    // Roll back a successful claim when saving its ledger row fails.
    std::function<void(const core::FeedConnection&)> forget = {};
    std::function<FeedCredentialState(const core::FeedConnection&)> credentialState = {};
    std::function<void(const core::FeedConnection& connection, const core::FeedConnection& temporary)> replaceCredential = {};
    feedclient::Run schedule = {};
};

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;
    bool openLedger(const QString& path);
    // At launch: reopens the most recent ledger, if it's still there.
    void openLast();
    // The account's Details window, read-only for now.
    void showAccountDetails(qint64 account);
    // Replaces the SimpleFIN services, for tests.
    void setFeedServices(FeedServices services) { feed_ = std::move(services); }
    static constexpr int kRecent = 9;

private:
    struct AccountRow {
        qint64 id;
        QString name;
        int group; // Banking, investing, retirement, property and debt, closed.
        std::int64_t balance; // Cents, including holdings at market value.
    };
    void fillAccounts();
    // Every account, grouped and ordered as the list shows them, with balances.
    static std::vector<AccountRow> accountRowsOf(core::Database& db);
    // Edit → Undo and Redo: one recorded change at a time (decision 7).
    void undoOrRedo(bool undo);
    void updateHistory();
    void find(int direction, bool fromCurrent);
    void goToDate();
    void followTransfer();
    void showSplit(int row, int part, bool choosing = false);
    QAction* split_;
    QAction* undo_ = nullptr;
    QAction* redo_ = nullptr;
    QAction* remove_;
    QWidget* findBar_;
    QLineEdit* findText_;
    QLabel* findStatus_;
    std::vector<AccountRow> accountRows_;
    QAction* showClosed_;

    struct Visit {
        qint64 account = 0;
        qint64 split = 0;
        int scroll = -1;
        bool inList = false; // Focus was in the account list.
    };
    Visit current() const;
    bool showVisit(Visit visit);
    void navigate(qint64 account, qint64 split = 0);
    void travel(std::vector<Visit>& from, std::vector<Visit>& to);
    void updateActions();
    int currentLine() const; // The current transaction's row, or -1 on the blank row.
    void refreshBalances();
    void refreshDownloads();
    void reconcile(qint64 account);
    void refreshStatementWarnings();
    QPointer<ReconcileDialog> reconcile_;
    QLabel* statementWarning_;
    QLabel* bankCheck_;
    QPushButton* bankDetails_;
    QAction* reconcileAction_;
    void handleDownload(DownloadPanel::Action action, qint64 item);
    DownloadPanel* downloads_;
    QAction* unmatch_;
    void showAbout();
    // Feeds (phase 4, step 3). Downloading is fetch, then store, then the
    // notice about new accounts; the notice is a label in the status bar, never a box.
    void connectSimpleFin();
    void openConnections(const std::string& provider = {}, bool newAccountsOnly = false,
                         const std::string& externalAccountId = {});
    bool blockedByFeed();
    void downloadNow(bool thenReview, bool older = false, const std::vector<std::string>& only = {},
                     std::optional<core::Date> from = {});
    void reviewNewAccounts(const std::string& only = {});
    void showDownloads(feedclient::Summary& summary, bool startup);
    void backgroundPreference();
    void disconnectFeed(const std::string& provider = {});
    void replaceFeedToken(const std::string& provider);
    std::map<std::string, feedclient::Delivery> cached_;
    void updateFeed();
    FeedServices feed_;
    QAction *downloadFeed_ = nullptr, *connectionsAction_ = nullptr;
    QPointer<ConnectionsDialog> connectionsWindow_;
    QWidget* feedNotice_ = nullptr;
    QLabel* feedNoticeText_ = nullptr;
    QPushButton* feedReview_ = nullptr;
    bool feedBusy_ = false;
    void closeEvent(QCloseEvent* event) override;

    // Recently opened ledgers, newest first, kept in the settings.
    static QString canonical(const QString& path);
    static QStringList recentFiles();
    static void addRecent(const QString& path);
    void fillRecent();
    void openRecent(const QString& path);
    QMenu* file_;
    QAction *recentStart_, *recentEnd_;
    std::vector<QAction*> recent_;
    QString path_; // The open ledger; empty for the sample accounts.
    std::unique_ptr<QLockFile> lock_; // Held while the ledger is open.

    std::unique_ptr<core::Database> db_;
    std::unique_ptr<core::Ledger> ledger_; // Writes to db_.
    QDockWidget* dock_;
    QTreeWidget* accounts_;
    RegisterView* table_;
    RegisterModel* model_;
    QLabel* title_;
    QAction *back_, *forward_, *transfer_;
    qint64 active_ = 0;
    std::map<qint64, QTreeWidgetItem*> items_;
    std::map<qint64, Visit> positions_;
    std::vector<Visit> past_, future_;
};

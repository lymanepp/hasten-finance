// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMainWindow>
#include <map>
#include <memory>
#include <vector>

class QDockWidget;
class QLabel;
class QLineEdit;
class QLockFile;
class QMenu;
class QTableView;
class QTreeWidget;
class QTreeWidgetItem;
class RegisterModel;
class RegisterView;
namespace core { class Database; class Ledger; }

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
    void showAbout();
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

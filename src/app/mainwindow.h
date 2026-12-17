// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMainWindow>
#include <map>
#include <memory>
#include <vector>

class QDockWidget;
class QLabel;
class QLineEdit;
class QTableView;
class QTreeWidget;
class QTreeWidgetItem;
class RegisterModel;
namespace core { class Database; }

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;
    bool openLedger(const QString& path);
    // Creates an empty ledger, refusing an existing file, and opens it.
    bool newLedger(const QString& path);

private:
    struct AccountRow {
        qint64 id;
        QString name;
        int group; // Banking, investing, retirement, property and debt, closed.
        std::int64_t balance; // Cents, including holdings at market value.
    };
    void fillAccounts();
    void find(int direction, bool fromCurrent);
    void goToDate();
    void followTransfer();
    void showSplit(int row, int part);
    QAction* split_;
    QWidget* findBar_;
    QLineEdit* findText_;
    QLabel* findStatus_;
    std::vector<AccountRow> accountRows_;
    QAction* showClosed_;

    struct Visit {
        qint64 account = 0;
        qint64 split = 0;
        int scroll = -1;
    };
    Visit current() const;
    bool showVisit(Visit visit);
    void navigate(qint64 account, qint64 split = 0);
    void travel(std::vector<Visit>& from, std::vector<Visit>& to);
    void updateActions();
    void showAbout();
    void closeEvent(QCloseEvent* event) override;

    std::unique_ptr<core::Database> db_;
    QDockWidget* dock_;
    QTreeWidget* accounts_;
    QTableView* table_;
    RegisterModel* model_;
    QLabel* title_;
    QAction *back_, *forward_, *transfer_;
    qint64 active_ = 0;
    std::map<qint64, QTreeWidgetItem*> items_;
    std::map<qint64, Visit> positions_;
    std::vector<Visit> past_, future_;
};

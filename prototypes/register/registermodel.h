// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractTableModel>
#include <QDate>
#include <QSqlDatabase>
#include <QStringList>

#include <cstdint>
#include <vector>

struct SplitLine {
    QString category;
    QString memo;
    std::int64_t cents = 0;
};

// One account's transactions in date order, with a running balance computed
// on load rather than stored. Edits are written to the database at once.
class RegisterModel : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column { Date, Num, Payee, Category, Memo, Cleared, Payment, Deposit, Balance, ColumnCount };
    enum Role { IdRole = Qt::UserRole + 1, CentsRole, SplitCountRole };

    explicit RegisterModel(QSqlDatabase db, QObject* parent = nullptr);

    bool load();

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role = Qt::EditRole) override;

    int rowForId(qint64 id) const;
    int addTransaction(); // Returns the new row, or -1.
    bool deleteTransaction(int row);
    bool toggleCleared(int row);
    std::vector<SplitLine> splits(int row) const;
    bool setSplits(int row, const std::vector<SplitLine>& lines);

    QStringList payees() const;
    QStringList categories() const;

    static QString dateFormat();
    static QString formatCents(std::int64_t cents);

signals:
    // A date change moved a transaction to a new row.
    void transactionMoved(qint64 id);

private:
    struct Row {
        qint64 id = 0;
        QDate date;
        QString num, payee, memo, category;
        int cleared = 0; // 0 not cleared, 1 cleared, 2 reconciled
        int splitCount = 0;
        std::int64_t amount = 0;
        std::int64_t balance = 0;
    };

    Row& at(int row) { return rows_[static_cast<std::size_t>(row)]; }
    const Row& at(int row) const { return rows_[static_cast<std::size_t>(row)]; }
    bool setAmount(int row, int column, const QString& text);
    bool autofill(int row);
    bool refreshRow(int row);
    void updateBalances(int fromRow);
    void rowChanged(int row);

    QSqlDatabase db_;
    std::vector<Row> rows_;
};

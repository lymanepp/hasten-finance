// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractTableModel>
#include <vector>

namespace core { class Database; }

// One account's register: a row per transaction, as in Quicken. A split
// transaction shows "--Split--" and its total; its lines are in the row's
// parts, shown in the Split window.
class RegisterModel final : public QAbstractTableModel {
public:
    struct Part {
        // A noncash investment has no split line, so its one part uses the
        // negated transaction ID.
        qint64 split = 0;
        qint64 partner = 0;     // The partner line of a transfer, or 0.
        qint64 destination = 0; // The account that partner line is in, or 0.
        QString category, memo, amount;
        bool unpaired = false; // A transfer whose other side isn't linked: on the review list.
    };
    struct Row {
        std::vector<Part> parts;
        QString date, payee, category, memo, amount, balance;
        qint64 id() const { return parts.front().split; } // Names the row in visits.
        bool isSplit() const { return parts.size() > 1; }
        int transfers() const;
        bool unpaired() const; // Any line is a transfer with no linked other side.
    };

    explicit RegisterModel(QObject* parent) : QAbstractTableModel(parent) {}
    void load(core::Database& db, qint64 account);
    int rowCount(const QModelIndex& = {}) const override { return static_cast<int>(rows_.size()); }
    int columnCount(const QModelIndex& = {}) const override { return 6; }
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    const Row& line(int row) const { return rows_.at(static_cast<size_t>(row)); }
    // The row holding a split line, or -1.
    int find(qint64 split) const;
    // The first row dated on or after `isoDate`, or the last row if none is.
    int firstOnOrAfter(const QString& isoDate) const;
    // Whether the row's date, payee, category, memo or amount, or any of its
    // split lines, contains the text, ignoring case and thousands separators.
    bool matches(int row, const QString& text) const;

private:
    std::vector<Row> rows_;
};

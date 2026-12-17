// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractTableModel>
#include <vector>

namespace core { class Database; }

class RegisterModel final : public QAbstractTableModel {
public:
    struct Line {
        // A noncash investment has no split, so use its negated transaction ID.
        qint64 id, partner, destination;
        QString date, payee, category, memo, amount, balance;
    };
    explicit RegisterModel(QObject* parent) : QAbstractTableModel(parent) {}
    void load(core::Database& db, qint64 account);
    int rowCount(const QModelIndex& = {}) const override { return static_cast<int>(lines_.size()); }
    int columnCount(const QModelIndex& = {}) const override { return 6; }
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    const Line& line(int row) const { return lines_.at(static_cast<size_t>(row)); }
    int find(qint64 id) const;
    // The first line dated on or after `isoDate`, or the last line if none is.
    int firstOnOrAfter(const QString& isoDate) const;
    // Whether the line's date, payee, category, memo or amount contains the
    // text, ignoring case and thousands separators.
    bool matches(int row, const QString& text) const;
private:
    std::vector<Line> lines_;
};

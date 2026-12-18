// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "registermodel.h"

#include <QDialog>

#include <functional>
#include <vector>

class QLabel;
class QPushButton;
class QTableWidget;

// Quicken's Split window: a transaction's lines, each with its category or
// transfer account, memo and amount, and the total. Amounts are shown as
// Quicken shows them, by the way the transaction goes: in a payment's split
// an expense is positive and a refund negative; in a deposit's, income is.
//
// Opened to edit a row's lines (the register's Split command), the lines
// can be changed, added in the blank line at the bottom, and deleted with
// Ctrl+D. As in Quicken, the window shows the lines' total, the
// transaction's amount and the remainder between them; Adjust makes the
// transaction's amount the lines' total, and a remainder left at OK becomes
// a line with no category. Enter or OK puts them in the row's draft, recorded with the rest
// of the transaction by Enter in the register; Escape or Cancel leaves the
// row as it was. Opened to choose a transfer to follow (Go to Matching
// Transfer on a split with several), it's read-only.
//
// Either way, on an unchanged transfer line, Go to Transfer (Ctrl+Shift+X,
// Ctrl+X with Quicken's keys, Enter when choosing, or a double-click when
// choosing) closes the window with that line chosen.
class SplitDialog final : public QDialog {
    Q_OBJECT

public:
    // Read-only, to choose a transfer line.
    SplitDialog(const RegisterModel::Row& row, int selected, QWidget* parent);
    // To edit a row's lines, with any unrecorded changes.
    SplitDialog(const RegisterModel& model, int row, int selected, QWidget* parent);

    // The transfer line chosen to follow, or -1.
    int chosen() const { return chosen_; }
    // When editing, the lines as accepted.
    const std::vector<RegisterModel::SplitLine>& lines() const { return result_; }

protected:
    bool eventFilter(QObject* object, QEvent* event) override;

private:
    void build(const QString& title, bool deposit);
    void fill(int index, const RegisterModel::SplitLine& line);
    void addBlank();
    void choose();
    void update();
    void deleteLine();
    void tryAccept();
    // A line's amount as shown: by the way the transaction goes.
    QString shown(qint64 cents) const;
    // The amount typed in a row, in cents as stored, or nothing if it
    // isn't one. Empty is zero.
    std::optional<qint64> typed(int index) const;
    bool changed() const;
    // The lines' total, in cents as stored, or nothing if an amount isn't
    // one or they add up to more than can be stored.
    std::optional<qint64> splitTotal() const;

    const RegisterModel* model_ = nullptr;
    std::vector<RegisterModel::SplitLine> original_; // The lines as opened, by row.
    std::vector<qint64> destinations_;               // Each original line's transfer account, or 0.
    std::vector<RegisterModel::SplitLine> result_;
    bool editing_ = false;
    bool deposit_ = false;
    // The transaction's amount, in cents as stored: the register's when the
    // window opened, until Adjust makes it the split total. With no amount
    // typed yet, it follows the split total.
    qint64 amount_ = 0;
    bool follows_ = false;
    bool filling_ = false;
    QTableWidget* table_ = nullptr;
    QLabel* total_ = nullptr;
    QLabel* remainder_ = nullptr;
    QLabel* transaction_ = nullptr;
    QPushButton* adjust_ = nullptr;
    QLabel* problem_ = nullptr;
    QPushButton* go_ = nullptr;
    int chosen_ = -1;
};

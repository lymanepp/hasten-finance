// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractTableModel>
#include <QDate>
#include <QHash>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace core { class Database; class Ledger; struct EntryLine; }

// One account's register: a row per transaction, as in Quicken, and a blank
// row at the bottom for a new one. A split transaction shows "--Split--" and
// its total; its lines are in the row's parts, shown in the Split window.
//
// Edits collect in a draft of one row and are saved together by record(),
// as Enter does in the register, or dropped by discard().
class RegisterModel final : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column { Date, Num, Payee, Category, Memo, Cleared, Payment, Deposit, Amount, Balance, ColumnCount };

    struct Part {
        // A noncash investment has no split line, so its one part uses the
        // negated transaction ID.
        qint64 split = 0;
        qint64 partner = 0;     // The partner line of a transfer, or 0.
        qint64 destination = 0; // The account that partner line is in, or 0.
        QString category, memo, amount;
        bool unpaired = false;  // A transfer whose other side isn't linked: on the review list.
        qint64 categoryId = 0;  // 0 when uncategorized or a transfer.
        bool transfer = false;
        // The other side is a line of a split, or an investment action,
        // so it can't follow a change of amount or date from here.
        bool partnerFixed = false;
        qint64 cents = 0;
    };
    // A line as the Split window edits it: its category or "[Account]"
    // transfer, as typed or listed, memo and amount (negative for money out).
    struct SplitLine {
        qint64 split = 0; // The existing line, or 0 for a new one.
        QString category, memo;
        qint64 cents = 0;
        // Its other side is a split's line or an investment action, so its
        // category and amount change there.
        bool fixed = false;
        // A transfer whose other side isn't linked: its amount is checked
        // against the review list.
        bool unpaired = false;
        bool operator==(const SplitLine&) const = default;
    };
    struct Row {
        std::vector<Part> parts;
        QString date, payee, category, memo, amount, balance, num;
        qint64 txn = 0;
        qint64 cents = 0;       // The total.
        bool hasAmount = false; // A noncash investment action has none.
        int cleared = 0;        // Not cleared, cleared, reconciled.
        bool invest = false;
        bool matched = false;
        QString txnMemo;        // The transaction's own memo, when a line's memo is shown instead.
        bool memoOnLine = false;
        qint64 id() const { return parts.front().split; } // Names the row in visits.
        bool isSplit() const { return parts.size() > 1; }
        int transfers() const;
        bool unpaired() const; // Any line is a transfer with no linked other side.
        bool anyTransfer() const;
    };

    // Recording a split whose lines, filled in by a payee without amounts,
    // don't add up to the amount typed: they're divided in the Split window.
    struct Undivided : std::runtime_error {
        Undivided();
    };

    // A category typed that isn't in the list yet: it can be created.
    struct UnknownCategory : std::runtime_error {
        explicit UnknownCategory(const QString& path);
        QString path;
    };

    explicit RegisterModel(QObject* parent) : QAbstractTableModel(parent) {}
    void load(core::Ledger& ledger, qint64 account);

    int rowCount(const QModelIndex& = {}) const override;
    int columnCount(const QModelIndex& = {}) const override { return ColumnCount; }
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role = Qt::EditRole) override;

    // Transactions, not counting the blank row for a new one.
    int transactions() const { return static_cast<int>(rows_.size()); }
    bool isBlank(int row) const { return row == transactions(); }
    const Row& line(int row) const { return rows_.at(static_cast<size_t>(row)); }
    // The row holding a split line, or -1.
    int find(qint64 split) const;
    // The row holding a transaction, or -1.
    int findTransaction(qint64 txn) const;
    // The first row dated on or after `isoDate`, or the last row if none is.
    int firstOnOrAfter(const QString& isoDate) const;
    // Whether the row's date, payee, category, memo or amount, or any of its
    // split lines, contains the text, ignoring case and thousands separators.
    bool matches(int row, const QString& text) const;

    // The row with unsaved changes, or -1.
    int draftRow() const { return draft_ ? draft_->row : -1; }
    // Saves the draft and reloads; returns the transaction's ID, or 0 when a
    // blank row was left empty. Throws with nothing saved, keeping the draft.
    qint64 record();
    // What to warn about before recording the draft, one sentence each: a
    // date more than a year back or more than three months ahead, a check
    // number already used in the account, or a change to a reconciled
    // transaction. Only what the draft changes is checked.
    QStringList warnings() const;
    // The account a category field's text names as a transfer, or 0.
    qint64 transferTarget(const QString& text) const;
    // A stored date (ISO) as dates are shown, in the preferred format.
    static QString shownDate(const QString& iso);
    // Shows every row again, after the date format changes.
    void refreshShown();
    void discard();
    // Deletes a transaction and reloads. Throws with nothing changed.
    void remove(int row);
    // Category paths, such as "Auto:Fuel", for completing what's typed.
    const QStringList& categories() const { return categoryNames_; }
    // Payees used in the last 12 months, in any account, for completing
    // what's typed, spelled as most recently used.
    const QStringList& payees() const { return payees_; }
    // The accounts a transfer can go to: open ones, other than this one.
    const QStringList& transferAccounts() const { return transferNames_; }
    // Adds a category and reloads, keeping the draft. Throws if it can't.
    void createCategory(const QString& path, bool income);
    // Whether the draft's line with that category is money coming in, for a
    // new category's kind: its own line in a split, else the transaction.
    bool draftIsIncome(const QString& category) const;
    // A category as the lists spell it: "groceries" becomes "Groceries", and
    // an account, typed with or without its brackets, "[Card]". Anything
    // else stays as typed.
    QString canonicalCategory(const QString& text) const;
    // Whether the row's lines can be changed in the Split window: not an
    // investment action.
    bool splitEditable(int row) const;
    // The row's lines, with any unrecorded changes: those from the Split
    // window, or the register's category, memo and amount.
    std::vector<SplitLine> splitLines(int row) const;
    // The amount the row's lines divide up: the register's, with any
    // unrecorded changes.
    qint64 splitAmount(int row) const;
    // Puts lines from the Split window into the row's draft, recorded with
    // the rest of it by record(). While they're there, the register's
    // category and amount are locked.
    void setSplitLines(int row, const std::vector<SplitLine>& lines);
    // The date a new transaction starts with: the last one entered, or today.
    QDate newDate() const { return lastDate_.isValid() ? lastDate_ : QDate::currentDate(); }

private:
    struct Draft {
        int row = -1;
        QString date, num, payee, category, memo; // date is ISO.
        qint64 cents = 0;
        // From the Split window: every line. memo is then the transaction's.
        std::optional<std::vector<SplitLine>> lines = std::nullopt;
        // The lines were filled in by a payee, without amounts: the amount
        // is typed in the register and divided in the Split window.
        bool divide = false;
        // What the payee filled in, while it's untouched: a different payee
        // replaces it, while what was typed stays.
        std::optional<QString> filledCategory = std::nullopt, filledMemo = std::nullopt;
        bool filledLines = false;
    };
    // What a write of `draft` does to the other sides of `item`'s transfers
    // that needs a warning.
    QStringList partnerWarnings(const Draft& draft, const Row& item) const;
    // Fills a new transaction's empty category and memo, or its lines, from
    // what the payee filled in last, first taking back what the previous
    // payee filled in that hasn't been changed since. Never the amount.
    void autofill(Draft& draft);
    // Sets a line's category or transfer from what's typed. Throws
    // UnknownCategory, or for an account that isn't there.
    void resolve(const QString& text, core::EntryLine& line) const;
    Draft& draftFor(int row);
    void reload();

    core::Ledger* ledger_ = nullptr;
    qint64 account_ = 0;
    std::vector<Row> rows_;
    std::optional<Draft> draft_;
    static std::pair<QStringList, QHash<QString, qint64>> categoriesOf(core::Database& db);

    QStringList categoryNames_;
    QHash<QString, qint64> categoryIds_; // Case-folded path to ID.
    QHash<QString, qint64> accountIds_;  // Case-folded name to ID.
    QHash<QString, QString> accountNames_; // Case-folded name to its spelling.
    QStringList transferNames_;
    QStringList payees_;
    QDate lastDate_;
};

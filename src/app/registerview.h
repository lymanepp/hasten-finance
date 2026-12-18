// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QPointer>
#include <QStyledItemDelegate>
#include <QTableView>
#include <optional>

class QMenu;
class RegisterDelegate;
class RegisterModel;

// The register's table, edited in place as in Quicken: typing or F2 edits a
// field, Tab moves to the next field of the same transaction, Enter records
// the transaction and Escape abandons its changes. Moving to another row
// with changes unrecorded asks to save or discard them.
class RegisterView final : public QTableView {
    Q_OBJECT

public:
    RegisterView(RegisterModel* model, QWidget* parent);

    // Asks to record or discard an edited transaction before something else
    // happens, such as opening another account. False if the user cancels,
    // or recording fails: then the edited row stays current.
    bool settle();
    // Records the edited transaction. False, after saying why, if it can't be.
    bool record();
    // Keeps what's typed in the open field, and closes it: before a window
    // such as the Split window works on the same transaction.
    void commitField();
    // Abandons the row's unrecorded changes, as Escape does.
    void discardDraft();
    // Ctrl+N: starts a new transaction in the blank row.
    void newTransaction();
    // Deletes the current transaction, after asking.
    void deleteCurrent();
    // Shows the columns chosen on this computer.
    void applyColumns();
    // The header's right-click menu: columns to show, and one Amount column
    // or Payment and Deposit. The caller owns it.
    QMenu* columnMenu();

signals:
    void recorded();                // A change was saved, so balances changed.
    void splitsRequested(int row);  // Open the Split window.

protected:
    void keyPressEvent(QKeyEvent* event) override;
    bool edit(const QModelIndex& index, EditTrigger trigger, QEvent* event) override;
    void closeEditor(QWidget* editor, QAbstractItemDelegate::EndEditHint hint) override;
    void commitData(QWidget* editor) override;
    // Whether `editor` is the field open in the register now: Qt handles a
    // field's Enter on the next turn of the event loop, by which time the
    // field may have been closed, as by Redo asking about the row.
    bool isOpen(QWidget* editor) const;
    void currentChanged(const QModelIndex& current, const QModelIndex& previous) override;
    void focusInEvent(QFocusEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    bool opensSplits(const QModelIndex& index) const;
    void leaveRow(qint64 target, int column);
    int nextField(int row, int column, int step) const;
    void chooseColumns(const QPoint& at);
    // Column widths: the fixed columns as wide as what they show, in the
    // font in use, or as the user set them; Payee and Memo share the rest,
    // in the proportion the user last set.
    void layoutColumns();
    int naturalWidth(int column) const;
    void rememberWidth(int column, int width);
    bool laying_ = false;

    RegisterModel* model_;
    RegisterDelegate* delegate_;
    bool settling_ = false;
    // Text a field refused, such as an amount that isn't one, on the
    // changed row: until it's corrected or the changes are discarded, the
    // transaction can't be recorded.
    struct Rejected {
        int column;
        QString text;
    };
    std::optional<Rejected> rejected_;
    void reopenRejected();
};

// The register's editors: Quicken's date keys in the date, completion over
// categories, and amounts aligned right.
class RegisterDelegate final : public QStyledItemDelegate {
    Q_OBJECT

public:
    RegisterDelegate(RegisterModel* model, QObject* parent);
    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    void setEditorData(QWidget* editor, const QModelIndex& index) const override;
    void setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const override;
    // The field most recently opened, while it's open.
    QWidget* editor() const { return editor_; }

protected:
    bool eventFilter(QObject* object, QEvent* event) override;

private:
    QWidget* makeEditor(QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const;

    RegisterModel* model_;
    mutable QPointer<QWidget> editor_;
};

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QTableView>

// The register table: fixed-height rows, so only the visible ones are drawn,
// and keyboard handling for entering transactions.
class RegisterView : public QTableView {
    Q_OBJECT

public:
    explicit RegisterView(QWidget* parent = nullptr);
    void setModel(QAbstractItemModel* model) override;
    using QTableView::edit;

signals:
    void splitsRequested();
    void clearedToggleRequested();

protected:
    void keyPressEvent(QKeyEvent* event) override;
    bool edit(const QModelIndex& index, EditTrigger trigger, QEvent* event) override;
    void closeEditor(QWidget* editor, QAbstractItemDelegate::EndEditHint hint) override;
    void changeEvent(QEvent* event) override;

private:
    bool opensSplits(const QModelIndex& index) const;
    void updateSizes();
    void styleHeader();
};

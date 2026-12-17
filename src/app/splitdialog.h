// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "registermodel.h"

#include <QDialog>

class QPushButton;
class QTableWidget;

// Quicken's Split window: a transaction's lines, each with its category or
// transfer account, memo and amount, and the total. Read-only for now. On a
// transfer line, Go to Transfer (Enter, Ctrl+X or a double-click) closes the
// window with that line chosen.
class SplitDialog final : public QDialog {
    Q_OBJECT

public:
    SplitDialog(const RegisterModel::Row& row, int selected, QWidget* parent);
    // The transfer line chosen to follow, or -1.
    int chosen() const { return chosen_; }

private:
    void choose();
    void update();

    const RegisterModel::Row& row_;
    QTableWidget* table_;
    QPushButton* go_;
    int chosen_ = -1;
};

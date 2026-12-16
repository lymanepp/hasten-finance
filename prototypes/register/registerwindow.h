// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMainWindow>

class QLabel;
class QLineEdit;
class QSortFilterProxyModel;
class RegisterModel;
class RegisterView;

class RegisterWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit RegisterWindow(RegisterModel* model, QWidget* parent = nullptr);

    void setStatus(const QString& text);
    void showNewest();
    RegisterView* view() const { return view_; }

private:
    int currentRow() const; // In the model, not the filtered view; -1 if none.
    void select(int row, int column);
    void openSplits();
    void toggleCleared();
    void addTransaction();
    void deleteTransaction();

    RegisterModel* model_;
    QSortFilterProxyModel* proxy_;
    RegisterView* view_;
    QLineEdit* search_;
    QLabel* status_;
};

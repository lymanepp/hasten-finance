// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDialog>

class QFormLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QRadioButton;
class ImportWorker;

// File → New: names a ledger and its folder, and starts it empty or from a
// Quicken QIF export. A Quicken start is built, checked and reviewed before
// anything is saved. An existing file is never replaced.
class NewLedgerDialog final : public QDialog {
    Q_OBJECT
public:
    explicit NewLedgerDialog(QWidget* parent);
    ~NewLedgerDialog() override;
    // The ledger's full path: the folder, the name and ".hasten".
    QString destination() const;
    void reject() override;
    // Documents/Hasten.
    static QString defaultFolder();

private:
    QLineEdit* field(QFormLayout* form, const QString& title, const QString& name, const QString& filter);
    void start();
    void showResults();
    void reset();
    void save();

    QWidget *inputs_, *quickenInputs_;
    QLineEdit *name_, *folder_, *source_, *balances_, *portfolio_;
    QRadioButton *empty_, *quicken_;
    QLabel* status_;
    QProgressBar* progress_;
    QPlainTextEdit* details_;
    QPushButton *run_, *back_, *save_, *cancel_;
    ImportWorker* worker_ = nullptr;
    bool stopping_ = false;
};

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDialog>

class QFormLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class ImportWorker;

class ImportDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ImportDialog(QWidget* parent);
    ~ImportDialog() override;
    QString destination() const;
    void reject() override;

private:
    QLineEdit* field(QFormLayout* form, const QString& title, const QString& name,
                     const QString& filter, bool save = false);
    void start();
    void showResults();
    void reset();
    void save();

    QWidget* inputs_;
    QLineEdit *source_, *output_, *balances_, *portfolio_;
    QLabel* status_;
    QProgressBar* progress_;
    QPlainTextEdit* details_;
    QPushButton *run_, *back_, *save_, *cancel_;
    ImportWorker* worker_ = nullptr;
    bool stopping_ = false;
};

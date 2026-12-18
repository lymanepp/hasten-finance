// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/reconcile.h"
#include <QDialog>
#include <functional>

class DateEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

class ReconcileDialog final : public QDialog {
public:
    ReconcileDialog(core::Ledger& ledger, qint64 account, QWidget* parent,
                    std::function<bool()> settle, std::function<void(qint64)> edit,
                    std::function<void()> recorded);
    ~ReconcileDialog() override;
    void refresh();
protected:
    bool event(QEvent* event) override;
private:
    void populate();
    void totals();
    void updateOffer();
    void complete(bool later, bool adjust);
    core::Ledger& ledger_;
    qint64 account_;
    std::function<bool()> settle_;
    std::function<void(qint64)> edit_;
    std::function<void()> recorded_;
    core::ReconcileStatement statement_;
    std::set<std::int64_t> checked_;
    DateEdit* date_;
    QLineEdit* ending_;
    QLabel *opening_, *total_, *difference_;
    QPushButton *offer_, *finish_, *adjust_, *later_, *editButton_;
    QTreeWidget* list_;
    std::optional<std::int64_t> offered_;
    std::string displayedDate_;
    bool ready_ = false;
};

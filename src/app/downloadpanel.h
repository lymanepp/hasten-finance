// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/matcher.h"
#include <QWidget>

class QTableWidget;
class QPushButton;
class QCheckBox;
namespace core { class Ledger; }

class DownloadPanel final : public QWidget {
    Q_OBJECT
public:
    enum class Action { Accept, Match, Ignore, Restore, All, Unmatch, Rules };
    explicit DownloadPanel(QWidget* parent);
    void reload(core::Database& db, qint64 account);
    void focusList();
    bool chooseMatch(core::Ledger& ledger, qint64 item);
    bool editRules(core::Ledger& ledger);
signals:
    void requested(Action action, qint64 item);
    void filterChanged();
    void available(bool any);
private:
    void updateButtons();
    QTableWidget* list_;
    QPushButton *accept_, *match_, *ignore_, *all_;
    QCheckBox* ignored_;
    std::vector<core::ItemSuggestion> suggestions_;
    qint64 account_ = 0;
};

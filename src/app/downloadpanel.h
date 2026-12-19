// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/download.h"
#include "core/matcher.h"
#include <QWidget>

class QTableWidget;
class QPushButton;
class QCheckBox;
class QLabel;
class QLineEdit;
namespace core { class Ledger; }

class DownloadPanel final : public QWidget {
    Q_OBJECT
public:
    enum class Action { Accept, RejectTransfer, Match, Ignore, Restore, All, Unmatch, Rules, ReviewConflict, FinishLater };
    explicit DownloadPanel(QWidget* parent);
    void reload(core::Database& db, qint64 account);
    void focusList();
    std::optional<std::int64_t> partner(qint64 item) const;
    bool chooseMatch(core::Ledger& ledger, qint64 item);
    bool editRules(core::Ledger& ledger);
    bool reviewConflict(core::Ledger& ledger, qint64 item);
    std::optional<core::AcceptanceDetails> editAcceptance(core::Ledger& ledger, qint64 item);
signals:
    void requested(Action action, qint64 item);
    void filterChanged();
    void available(bool any);
private:
    void updateButtons();
    void updateFilter();
    QLabel* title_;
    QLineEdit* filter_;
    QTableWidget* list_;
    QPushButton *reject_, *accept_, *match_, *ignore_, *all_, *review_, *finish_;
    QCheckBox* ignored_;
    std::vector<core::ItemSuggestion> suggestions_;
    qint64 account_ = 0;
};

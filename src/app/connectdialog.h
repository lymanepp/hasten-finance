// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/feed.h"

#include <QDialog>
#include <map>
#include <optional>
#include <string>

class QCheckBox;
class QLabel;
class QWidget;
namespace core { class Ledger; }

// The account-association pane shared by the Connections window and its
// narrow standalone test wrapper. Saving choices is one undoable change.
class ConnectionAccountsPane final : public QWidget {
    Q_OBJECT
public:
    ConnectionAccountsPane(core::Ledger& ledger, core::FeedBatch batch, QWidget* parent = nullptr,
                           bool showIgnoredByDefault = true);

    bool linkedAccounts() const { return linked_; }
    std::optional<core::Date> recoveryStartDate() const { return recoveryStart_; }
    bool saveChoices();
    void setBatch(core::FeedBatch batch);
    void setAccountFilter(std::set<std::string> ids);

    // Whether the provider has accounts the person hasn't decided about.
    static std::size_t newCount(core::Ledger& ledger, const core::FeedBatch& batch);

public slots:
    void refresh() { fill(); }

signals:
    void changed();
    void recoveryIncluded();

private:
    struct Choice {
        int kind = 0; // 0 later, 1 ignore, 2 new, 3 existing
        std::int64_t account = 0;
        std::string replacementExternalId;
        std::string newName;
        std::string newKind;
        std::string newTaxTreatment;
    };
    void fill();
    void remember();

    bool linked_ = false;
    std::optional<core::Date> recoveryStart_;
    core::Ledger& ledger_;
    core::FeedBatch batch_;
    QCheckBox* showIgnored_;
    QWidget* rows_;
    QLabel* empty_;
    std::map<std::string, Choice> choices_; // By feed account ID, kept across a refill
    std::set<std::string> accountFilter_;
    std::set<std::string> observedFeedIds_; // IDs in the latest provider response, excluding synthetic maintenance rows
};

// Kept as a small wrapper for existing standalone callers; the product flow
// embeds ConnectionAccountsPane in ConnectionsDialog.
class ConnectAccountsDialog final : public QDialog {
    Q_OBJECT
public:
    ConnectAccountsDialog(core::Ledger& ledger, core::FeedBatch batch, QWidget* parent);
    bool linkedAccounts() const { return pane_->linkedAccounts(); }
    std::optional<core::Date> recoveryStartDate() const { return pane_->recoveryStartDate(); }
    static std::size_t newCount(core::Ledger& ledger, const core::FeedBatch& batch)
    { return ConnectionAccountsPane::newCount(ledger, batch); }

public slots:
    void accept() override;

private:
    ConnectionAccountsPane* pane_;
};

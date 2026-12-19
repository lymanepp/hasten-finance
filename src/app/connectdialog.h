// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/feed.h"

#include <QDialog>
#include <map>
#include <optional>
#include <string>

class QCheckBox;
class QGridLayout;
class QLabel;
class QWidget;
namespace core { class Ledger; }

// Connect Accounts (decision 9): the provider's accounts that are new, each
// to be linked to an existing account, linked to a new account, or ignored;
// or left for later. Nothing is linked or ignored without the person's
// choice, however strong the evidence. "Show ignored" lists the accounts
// ignored before, to link one after all. Saving is one undoable change.
class ConnectAccountsDialog final : public QDialog {
    Q_OBJECT
public:
    // `batch` is what the provider reported; its items serve the suggestions.
    ConnectAccountsDialog(core::Ledger& ledger, core::FeedBatch batch, QWidget* parent);

    bool linkedAccounts() const { return linked_; }
    std::optional<core::Date> recoveryStartDate() const { return recoveryStart_; }

    // Whether the provider has accounts the person hasn't decided about.
    static std::size_t newCount(core::Ledger& ledger, const core::FeedBatch& batch);

public slots:
    void accept() override;

private:
    struct Choice {
        int kind = 0; // 0 later, 1 ignore, 2 new, 3 existing
        std::int64_t account = 0;
    };
    void fill();
    void remember();

    bool linked_ = false;
    std::optional<core::Date> recoveryStart_;
    core::Ledger& ledger_;
    core::FeedBatch batch_;
    QCheckBox* showIgnored_;
    QWidget* rows_;
    QGridLayout* grid_ = nullptr;
    QLabel* empty_;
    std::map<std::string, Choice> choices_; // By feed account ID, kept across a refill
};

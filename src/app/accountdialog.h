// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDialog>
#include <cstdint>

namespace core { class Database; }

// An account's details: what it is and a summary of its activity.
// Read-only until account editing arrives.
class AccountDialog final : public QDialog {
    Q_OBJECT
public:
    // `balance` is the account bar's total, in cents, holdings included.
    AccountDialog(core::Database& db, std::int64_t account, std::int64_t balance, QWidget* parent);
};

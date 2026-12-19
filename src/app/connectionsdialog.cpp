// SPDX-License-Identifier: GPL-3.0-or-later
#include "connectionsdialog.h"

#include "core/database.h"
#include "core/balances.h"
#include "core/ledger.h"
#include "core/simplefin.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QVBoxLayout>

#include <algorithm>

namespace {
QString text(const std::string& value) { return QString::fromStdString(value); }
}

ConnectionsDialog::ConnectionsDialog(core::Database& db, core::Ledger& ledger, DownloadCache& cached,
                                     CredentialCheck credentialCheck, QWidget* parent)
    : QDialog(parent), db_(db), ledger_(ledger), cached_(cached), credentialCheck_(std::move(credentialCheck))
{
    setWindowTitle(tr("Connections"));
    setObjectName(QStringLiteral("connectionsWindow"));
    resize(1120, 680);
    setMinimumSize(720, 480);

    auto* root = new QVBoxLayout(this);
    auto* splitter = new QSplitter(Qt::Horizontal, this);
    auto* left = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(left);
    connections_ = new QListWidget(left);
    connections_->setObjectName(QStringLiteral("connectionsList"));
    connections_->setAccessibleName(tr("Feed connections"));
    leftLayout->addWidget(connections_, 1);
    auto* add = new QPushButton(tr("Add…"), left);
    add->setObjectName(QStringLiteral("addConnection"));
    leftLayout->addWidget(add);

    auto* right = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(right);
    auto* summary = new QGroupBox(tr("Selected connection"), right);
    auto* form = new QFormLayout(summary);
    selectedName_ = new QLabel(summary);
    selectedName_->setObjectName(QStringLiteral("connectionName"));
    status_ = new QLabel(summary);
    status_->setObjectName(QStringLiteral("connectionStatus"));
    lastDownload_ = new QLabel(summary);
    lastDownload_->setObjectName(QStringLiteral("connectionLastDownload"));
    lastError_ = new QLabel(summary);
    lastError_->setObjectName(QStringLiteral("connectionLastError"));
    lastError_->setWordWrap(true);
    counts_ = new QLabel(summary);
    counts_->setObjectName(QStringLiteral("connectionAccountCounts"));
    form->addRow(tr("Name"), selectedName_);
    form->addRow(tr("Status"), status_);
    form->addRow(tr("Last successful download"), lastDownload_);
    form->addRow(tr("Last error"), lastError_);
    form->addRow(tr("Accounts"), counts_);
    rightLayout->addWidget(summary);

    auto* actions = new QHBoxLayout;
    download_ = new QPushButton(tr("Download"), right);
    download_->setObjectName(QStringLiteral("downloadConnection"));
    rename_ = new QPushButton(tr("Rename…"), right);
    rename_->setObjectName(QStringLiteral("renameConnection"));
    replace_ = new QPushButton(tr("Replace token…"), right);
    replace_->setObjectName(QStringLiteral("replaceConnectionToken"));
    disconnect_ = new QPushButton(tr("Disconnect…"), right);
    disconnect_->setObjectName(QStringLiteral("disconnectConnection"));
    for (auto* button : {download_, rename_, replace_, disconnect_})
        actions->addWidget(button);
    rightLayout->addLayout(actions);

    accounts_ = new ConnectionAccountsPane(ledger_, {}, right, true);
    accounts_->setMinimumWidth(320);
    if (auto* scroll = accounts_->findChild<QScrollArea*>()) {
        scroll->setObjectName(QStringLiteral("connectionAccountsScroll"));
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    rightLayout->addWidget(accounts_, 1);
    auto* footer = new QHBoxLayout;
    saveChoices_ = new QPushButton(tr("Save account choices"), right);
    saveChoices_->setObjectName(QStringLiteral("saveConnectionAccounts"));
    background_ = new QPushButton(tr("Background downloads…"), right);
    background_->setObjectName(QStringLiteral("connectionBackgroundDownloads"));
    footer->addWidget(saveChoices_);
    footer->addStretch(1);
    footer->addWidget(background_);
    rightLayout->addLayout(footer);

    left->setMinimumWidth(230);
    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    root->addWidget(splitter, 1);
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close, this);
    close->button(QDialogButtonBox::Close)->setObjectName(QStringLiteral("closeConnections"));
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(close);

    connect(connections_, &QListWidget::currentRowChanged, this, [this] { selectionChanged(); });
    connect(add, &QPushButton::clicked, this, &ConnectionsDialog::addRequested);
    connect(download_, &QPushButton::clicked, this, [this] { emit downloadRequested(text(selectedProvider_)); });
    connect(replace_, &QPushButton::clicked, this, [this] { emit replaceTokenRequested(text(selectedProvider_)); });
    connect(disconnect_, &QPushButton::clicked, this, [this] { emit disconnectRequested(text(selectedProvider_)); });
    connect(background_, &QPushButton::clicked, this, &ConnectionsDialog::backgroundPreferenceRequested);
    connect(rename_, &QPushButton::clicked, this, [this] {
        if (selectedProvider_.empty()) return;
        bool accepted = false;
        const auto name = QInputDialog::getText(this, tr("Rename connection"), tr("Connection name"),
            QLineEdit::Normal, selectedName_->text(), &accepted).trimmed();
        if (!accepted) return;
        try {
            core::renameFeedConnection(ledger_, selectedProvider_, name.toStdString());
            emit historyChanged();
            refresh();
        } catch (const std::exception& error) {
            QMessageBox::warning(this, tr("Can't rename connection"), QString::fromUtf8(error.what()));
        }
    });
    connect(saveChoices_, &QPushButton::clicked, this, [this] {
        if (accounts_->saveChoices()) {
            const auto start = accounts_->recoveryStartDate();
            emit accountChoicesSaved(text(selectedProvider_), accounts_->linkedAccounts(),
                                     start ? text(core::isoDate(*start)) : QString());
            refresh();
            emit historyChanged();
        }
    });
    connect(accounts_, &ConnectionAccountsPane::changed, this, [this] {
        refresh();
        emit historyChanged();
    });
    connect(accounts_, &ConnectionAccountsPane::recoveryIncluded, this, [this] {
        if (const auto start = accounts_->recoveryStartDate())
            emit recoveryIncluded(text(selectedProvider_), text(core::isoDate(*start)));
    });
    refresh();
}

QString ConnectionsDialog::statusText(const core::FeedConnectionInfo& info) const
{
    return formatStatus(info.connection, info.lastFailure, credentialCheck_);
}

QString ConnectionsDialog::formatStatus(const core::FeedConnection& connection, core::FeedFailure failure,
                                        const CredentialCheck& credentialCheck)
{
    if (!connection.active) return tr("Disconnected");
    if (credentialCheck) {
        try {
            const auto credential = credentialCheck(connection);
            if (credential == FeedCredentialState::Missing) return tr("Credential missing");
            if (credential == FeedCredentialState::Unavailable) return tr("Credential unavailable");
        } catch (...) {
            return tr("Credential unavailable");
        }
    }
    if (failure == core::FeedFailure::NeedsSignIn) return tr("Needs sign-in");
    if (failure == core::FeedFailure::DownloadFailed) return tr("Download failed");
    return tr("Working");
}

core::FeedBatch ConnectionsDialog::batchFor(const std::string& provider) const
{
    const auto found = cached_.find(provider);
    if (found != cached_.end()) return found->second.batch;
    return {provider, core::savedFeedAccounts(db_, provider), {}};
}

void ConnectionsDialog::refresh()
{
    const auto previous = selectedProvider_;
    const QSignalBlocker blocker(connections_);
    connections_->clear();
    const auto entries = core::feedConnections(db_);
    int selected = -1;
    for (const auto& info : entries) {
        const auto undecided = info.accountsKnown
            ? QString::number(static_cast<qulonglong>(info.undecided)) : tr("not downloaded yet");
        auto* item = new QListWidgetItem(QStringLiteral("%1\n%2 · %3 linked · %4 ignored · %5 undecided")
            .arg(text(info.connection.name), statusText(info))
            .arg(static_cast<qulonglong>(info.linked)).arg(static_cast<qulonglong>(info.ignored))
            .arg(undecided), connections_);
        item->setData(Qt::UserRole, text(info.connection.id));
        item->setToolTip(QStringLiteral("%1\n%2").arg(text(info.connection.name), statusText(info)));
        if (info.connection.id == previous) selected = connections_->row(item);
    }
    if (selected < 0 && connections_->count() > 0) selected = 0;
    connections_->setCurrentRow(selected);
    if (selected < 0) {
        selectedProvider_.clear();
        selectedName_->clear(); status_->clear(); lastDownload_->clear(); lastError_->clear(); counts_->clear();
        accounts_->setBatch({});
        refreshSelected();
    } else {
        selectionChanged();
    }
}

void ConnectionsDialog::selectionChanged()
{
    const auto* item = connections_->currentItem();
    const auto provider = item ? item->data(Qt::UserRole).toString().toStdString() : std::string{};
    if (provider != selectedProvider_) clearFilter();
    selectedProvider_ = provider;
    refreshSelected();
}

void ConnectionsDialog::refreshSelected()
{
    const auto items = core::feedConnections(db_);
    const auto found = std::find_if(items.begin(), items.end(), [&](const auto& item) {
        return item.connection.id == selectedProvider_;
    });
    if (found == items.end()) {
        download_->setEnabled(false); rename_->setEnabled(false); replace_->setEnabled(false); disconnect_->setEnabled(false);
        saveChoices_->setEnabled(false); background_->setEnabled(false);
        return;
    }
    selectedName_->setText(text(found->connection.name));
    status_->setText(statusText(*found));
    lastDownload_->setText(found->lastDownload.empty() ? tr("Never") : text(found->lastDownload));
    if (found->lastFailure == core::FeedFailure::NeedsSignIn)
        lastError_->setText(tr("SimpleFIN needs a new setup token."));
    else if (found->lastFailure == core::FeedFailure::DownloadFailed)
        lastError_->setText(tr("The last download failed. Try again."));
    else
        lastError_->setText(tr("None"));
    const auto undecided = found->accountsKnown
        ? QString::number(static_cast<qulonglong>(found->undecided)) : tr("not downloaded yet");
    counts_->setText(tr("%1 linked · %2 ignored · %3 undecided")
        .arg(static_cast<qulonglong>(found->linked)).arg(static_cast<qulonglong>(found->ignored))
        .arg(undecided));
    auto batch = batchFor(selectedProvider_);
    if (!filteredProvider_.empty() && filteredProvider_ == selectedProvider_)
        accounts_->setAccountFilter(filter_);
    else
        accounts_->setAccountFilter({});
    accounts_->setBatch(std::move(batch));
    download_->setEnabled(!busy_ && found->connection.active);
    rename_->setEnabled(!busy_);
    replace_->setEnabled(!busy_ && found->connection.active);
    disconnect_->setEnabled(!busy_ && found->connection.active);
    saveChoices_->setEnabled(!busy_);
    background_->setEnabled(!busy_);
}

void ConnectionsDialog::setBusy(bool busy)
{
    busy_ = busy;
    refreshSelected();
}

void ConnectionsDialog::showNewAccounts(const std::string& provider)
{
    filteredProvider_ = provider;
    const auto batch = batchFor(provider);
    std::vector<std::string> ids;
    for (const auto& account : batch.accounts) ids.push_back(account.externalId);
    filter_.clear();
    for (const auto& id : core::newFeedAccounts(db_, provider, ids)) filter_.insert(id);
    for (int row = 0; row < connections_->count(); ++row) {
        if (connections_->item(row)->data(Qt::UserRole).toString().toStdString() == provider) {
            connections_->setCurrentRow(row);
            break;
        }
    }
    refreshSelected();
}

void ConnectionsDialog::showFeedAccount(const std::string& provider, const std::string& externalAccountId)
{
    for (int row = 0; row < connections_->count(); ++row) {
        if (connections_->item(row)->data(Qt::UserRole).toString().toStdString() == provider) {
            connections_->setCurrentRow(row);
            break;
        }
    }
    filteredProvider_ = provider;
    filter_ = {externalAccountId};
    refreshSelected();
}

void ConnectionsDialog::clearFilter()
{
    filteredProvider_.clear();
    filter_.clear();
}

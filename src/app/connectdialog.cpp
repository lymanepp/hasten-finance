// SPDX-License-Identifier: GPL-3.0-or-later
#include "connectdialog.h"

#include "core/database.h"
#include "core/ledger.h"
#include "core/money.h"
#include "core/simplefin.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDialogButtonBox>
#include <QDateEdit>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QStandardItemModel>
#include <QHBoxLayout>
#include <QVBoxLayout>

#include <algorithm>

namespace {
QString text(const std::string& value) { return QString::fromStdString(value); }

class ElidingLabel final : public QLabel {
public:
    explicit ElidingLabel(QString value, QWidget* parent = nullptr) : QLabel(parent), full_(std::move(value))
    {
        setToolTip(full_);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        updateText();
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        updateText();
    }

private:
    void updateText() { QLabel::setText(fontMetrics().elidedText(full_, Qt::ElideRight, std::max(1, width()))); }
    QString full_;
};

core::Date todayDate()
{
    const auto day = QDate::currentDate();
    return std::chrono::year{day.year()} / day.month() / day.day();
}

core::Date reachDate()
{
    const auto day = QDate::currentDate().addDays(1 - core::kSimpleFinReachDays);
    return std::chrono::year{day.year()} / day.month() / day.day();
}
} // namespace

std::size_t ConnectionAccountsPane::newCount(core::Ledger& ledger, const core::FeedBatch& batch)
{
    std::vector<std::string> ids;
    for (const auto& account : batch.accounts)
        ids.push_back(account.externalId);
    return core::newFeedAccounts(ledger.database(), batch.provider, ids).size();
}

ConnectionAccountsPane::ConnectionAccountsPane(core::Ledger& ledger, core::FeedBatch batch, QWidget* parent,
                                               bool showIgnoredByDefault)
    : QWidget(parent), ledger_(ledger), batch_(std::move(batch))
{
    setObjectName(QStringLiteral("connectionAccountsPane"));
    for (const auto& account : batch_.accounts) observedFeedIds_.insert(account.externalId);
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Choose what each account the bank reports should do. Nothing is downloaded for an "
                                "account until you choose, and suggestions are only suggestions."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    rows_ = new QWidget;
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setWidget(rows_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(scroll, 1);
    empty_ = new QLabel(tr("No new accounts."));
    empty_->setObjectName(QStringLiteral("noNewAccounts"));
    layout->addWidget(empty_);
    showIgnored_ = new QCheckBox(tr("Show &ignored accounts"));
    showIgnored_->setObjectName(QStringLiteral("showIgnored"));
    showIgnored_->setChecked(showIgnoredByDefault);
    connect(showIgnored_, &QCheckBox::toggled, this, [this] {
        remember();
        fill();
    });
    layout->addWidget(showIgnored_);
    fill();
}

void ConnectionAccountsPane::setBatch(core::FeedBatch batch)
{
    remember();
    if (batch_.provider != batch.provider)
        choices_.clear();
    observedFeedIds_.clear();
    for (const auto& account : batch.accounts) observedFeedIds_.insert(account.externalId);
    batch_ = std::move(batch);
    fill();
}

void ConnectionAccountsPane::setAccountFilter(std::set<std::string> ids)
{
    remember();
    accountFilter_ = std::move(ids);
    fill();
}

// The combo boxes' current choices, kept while the list is rebuilt.
void ConnectionAccountsPane::remember()
{
    for (auto* combo : rows_->findChildren<QComboBox*>()) {
        const auto id = combo->property("feedId").toString().toStdString();
        if (id.empty())
            continue; // The type and tax selectors are not account-action rows.
        Choice choice;
        choice.kind = combo->currentData().toList().value(0).toInt();
        choice.account = combo->currentData().toList().value(1).toLongLong();
        choice.replacementExternalId = combo->currentData(Qt::UserRole + 1).toString().toStdString();
        const auto suffix = QString::fromStdString(id);
        if (auto* name = rows_->findChild<QLineEdit*>(QStringLiteral("newName-%1").arg(suffix)))
            choice.newName = name->text().toStdString();
        if (auto* type = rows_->findChild<QComboBox*>(QStringLiteral("newType-%1").arg(suffix)))
            choice.newKind = type->currentData().toString().toStdString();
        if (auto* tax = rows_->findChild<QComboBox*>(QStringLiteral("newTax-%1").arg(suffix)))
            choice.newTaxTreatment = tax->currentData().toString().toStdString();
        choices_[id] = std::move(choice);
    }
}

void ConnectionAccountsPane::fill()
{
    auto& db = ledger_.database();
    const auto today = todayDate();
    const auto providerReach = reachDate();
    const auto reachParts = providerReach;
    const QDate reachQDate{int(reachParts.year()), int(unsigned(reachParts.month())), int(unsigned(reachParts.day()))};
    const auto recoveries = core::feedLinksNeedingRecovery(db, batch_.provider, today, providerReach);
    for (const auto& recovery : recoveries)
        if (std::none_of(batch_.accounts.begin(), batch_.accounts.end(), [&](const auto& account) {
                return account.externalId == recovery.externalId;
            }))
            batch_.accounts.push_back({recovery.externalId, recovery.accountName, {}, {}, std::nullopt, {}});
    const auto existingLinksForRows = core::feedAccountLinks(db, batch_.provider);
    const auto savedAccounts = core::savedFeedAccounts(db, batch_.provider);
    for (const auto& link : existingLinksForRows)
        if (std::none_of(batch_.accounts.begin(), batch_.accounts.end(), [&](const auto& account) {
                return account.externalId == link.externalId;
            })) {
            const auto snapshot = std::find_if(savedAccounts.begin(), savedAccounts.end(), [&](const auto& account) {
                return account.externalId == link.externalId;
            });
            batch_.accounts.push_back(snapshot == savedAccounts.end()
                ? core::FeedAccount{link.externalId, link.accountName, {}, {}, std::nullopt, {}}
                : *snapshot);
        }
    std::vector<core::FeedAccount> observedAccounts;
    for (const auto& account : batch_.accounts)
        if (observedFeedIds_.count(account.externalId)) observedAccounts.push_back(account);
    std::map<std::string, core::FeedLinkReplacement> replacementsByOldId;
    for (const auto& replacement : core::suggestFeedLinkReplacements(db, batch_.provider, observedAccounts))
        replacementsByOldId.emplace(replacement.oldExternalId, replacement);
    const auto linked = core::linkedExternalIds(db, batch_.provider);
    const auto ignored = core::ignoredExternalIds(db, batch_.provider);
    const auto taken = core::linkedAccountIds(db, batch_.provider);
    std::map<std::string, core::FeedAccountLink> linksByExternalId;
    for (const auto& link : core::feedAccountLinks(db, batch_.provider))
        linksByExternalId.emplace(link.externalId, link);

    delete rows_->layout();
    qDeleteAll(rows_->children());
    auto* groups = new QVBoxLayout(rows_);
    groups->setContentsMargins(0, 0, 0, 0);
    auto accounts = db.prepare("SELECT id, name, closed FROM account ORDER BY name COLLATE NOCASE");
    struct AccountOption { std::int64_t id; QString name; bool closed; bool usedHere; };
    std::vector<AccountOption> allAccounts;
    std::vector<std::pair<std::int64_t, QString>> open;
    while (accounts.step())
    {
        const auto id = accounts.integer(0);
        const bool closed = accounts.integer(2) != 0;
        const bool used = taken.count(id) > 0;
        allAccounts.push_back({id, text(accounts.text(1)), closed, used});
        if (!closed && !used) open.emplace_back(id, text(accounts.text(1)));
    }
    std::vector<core::FeedAccount> suggestible;
    for (const auto& feed : batch_.accounts)
        if (!linked.count(feed.externalId) && (!ignored.count(feed.externalId) || showIgnored_->isChecked()))
            suggestible.push_back(feed);
    const auto suggestionRows = core::suggestLinks(db, batch_.provider, suggestible, today);
    std::map<std::string, core::LinkSuggestion> suggestionsById;
    for (const auto& suggestion : suggestionRows)
        suggestionsById.emplace(suggestion.externalId, suggestion);

    std::map<QString, QVBoxLayout*> institutionGroups;
    int shown = 0;
    for (const auto& feed : batch_.accounts) {
        if (!accountFilter_.empty() && !accountFilter_.count(feed.externalId))
            continue;
        const QString institution = text(feed.institution).trimmed().isEmpty()
            ? tr("Other accounts") : text(feed.institution).trimmed();
        auto group = institutionGroups.find(institution);
        if (group == institutionGroups.end()) {
            auto* box = new QGroupBox(institution, rows_);
            auto* layout = new QVBoxLayout(box);
            groups->addWidget(box);
            group = institutionGroups.emplace(institution, layout).first;
        }
        auto* row = new QWidget(rows_);
        auto* rowLayout = new QVBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        auto* line = new QHBoxLayout;
        line->setContentsMargins(2, 2, 2, 2);
        rowLayout->addLayout(line);
        const auto staleLink = linksByExternalId.find(feed.externalId);
        const bool stale = staleLink != linksByExternalId.end() && staleLink->second.stale;
        const QString displayName = stale ? tr("%1 (no longer reported)").arg(text(feed.name)) : text(feed.name);
        auto* name = new ElidingLabel(displayName, row);
        name->setObjectName(QStringLiteral("feedAccountName-%1").arg(text(feed.externalId)));
        name->setAccessibleName(tr("Bank account: %1").arg(displayName));
        if (stale)
            name->setToolTip(tr("The latest complete SimpleFIN account list no longer includes this linked account."));
        line->addWidget(name, 2);
        auto* balance = new QLabel(feed.balance ? text(feed.balance->toString()) : QString(), row);
        balance->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        balance->setMinimumWidth(64);
        line->addWidget(balance);

        if (linked.count(feed.externalId)) {
            const auto linkedRow = linksByExternalId.find(feed.externalId);
            auto* combo = new QComboBox(row);
            combo->setObjectName(QStringLiteral("choice-%1").arg(text(feed.externalId)));
            combo->setProperty("feedId", text(feed.externalId));
            combo->setAccessibleName(tr("Change link for %1").arg(text(feed.name)));
            const auto currentId = linkedRow == linksByExternalId.end() ? std::int64_t{0} : linkedRow->second.accountId;
            const auto currentName = linkedRow == linksByExternalId.end() ? tr("Unknown account") : text(linkedRow->second.accountName);
            combo->addItem(tr("Currently linked to %1%2").arg(currentName, stale ? tr(" (no longer reported)") : QString()),
                           QVariantList{0, static_cast<qint64>(currentId)});
            combo->addItem(tr("Remove this link"), QVariantList{4, -1});
            for (const auto& option : allAccounts) {
                if (option.id == currentId) continue;
                QString label = tr("Move link to %1").arg(option.name);
                if (option.closed) label += tr(" (closed)");
                const QString reason = option.usedHere ? tr("This connection already uses this account.") : QString();
                combo->addItem(label + (reason.isEmpty() ? QString() : tr(" — unavailable: %1").arg(reason)),
                               QVariantList{reason.isEmpty() ? 6 : 5, static_cast<qint64>(option.id)});
                if (!reason.isEmpty()) {
                    auto* model = qobject_cast<QStandardItemModel*>(combo->model());
                    if (model && model->item(combo->count() - 1)) {
                        model->item(combo->count() - 1)->setEnabled(false);
                        model->item(combo->count() - 1)->setToolTip(reason);
                    }
                }
            }
            if (const auto replacement = replacementsByOldId.find(feed.externalId); replacement != replacementsByOldId.end()) {
                QString evidence;
                for (const auto& reason : replacement->second.reasons)
                    evidence += (evidence.isEmpty() ? QString() : QStringLiteral(", ")) + text(reason);
                const auto newFeed = std::find_if(observedAccounts.begin(), observedAccounts.end(), [&](const auto& item) {
                    return item.externalId == replacement->second.newExternalId;
                });
                const QString replacementName = newFeed == observedAccounts.end()
                    ? text(replacement->second.newExternalId) : text(newFeed->name);
                combo->addItem(tr("Replace bank ID with %1 (ID %2; %3)")
                                   .arg(replacementName, text(replacement->second.newExternalId), evidence),
                               QVariantList{7, static_cast<qint64>(currentId)});
                combo->setItemData(combo->count() - 1, text(replacement->second.newExternalId), Qt::UserRole + 1);
                combo->setItemData(combo->count() - 1, tr("Suggested replacement: %1").arg(evidence), Qt::ToolTipRole);
            }
            if (const auto chosen = choices_.find(feed.externalId); chosen != choices_.end())
                for (int i = 0; i < combo->count(); ++i) {
                    const auto entry = combo->itemData(i).toList();
                    if (entry[0].toInt() == chosen->second.kind && entry[1].toLongLong() == chosen->second.account &&
                        combo->itemData(i, Qt::UserRole + 1).toString().toStdString() == chosen->second.replacementExternalId)
                        combo->setCurrentIndex(i);
                }
            line->addWidget(combo, 3);
            const auto recovery = std::find_if(recoveries.begin(), recoveries.end(), [&](const auto& item) {
                return item.externalId == feed.externalId;
            });
            if (recovery != recoveries.end()) {
                const auto defaultDate = QDate::fromString(text(recovery->defaultStartDate), Qt::ISODate);
                const auto currentDate = QDate::fromString(text(recovery->startDate), Qt::ISODate);
                auto* date = new QDateEdit(defaultDate, row);
                date->setCalendarPopup(true);
                date->setDateRange(reachQDate, currentDate.addDays(-1));
                date->setAccessibleName(tr("Start date for earlier downloads from %1").arg(text(feed.name)));
                line->addWidget(date);
                auto* include = new QPushButton(tr("Include earlier"), row);
                include->setObjectName(QStringLiteral("includeEarlier-%1").arg(text(feed.externalId)));
                line->addWidget(include);
                connect(include, &QPushButton::clicked, this, [this, feed, date, providerReach] {
                    try {
                        const auto picked = date->date();
                        core::includeEarlierFeedItems(ledger_, batch_.provider, feed.externalId,
                                                      std::chrono::year{picked.year()} / picked.month() / picked.day(),
                                                      providerReach);
                        recoveryStart_ = std::chrono::year{picked.year()} / picked.month() / picked.day();
                        linked_ = true;
                        emit changed();
                        emit recoveryIncluded();
                    } catch (const std::exception& error) {
                        QMessageBox::warning(this, tr("Can't include earlier downloads"), QString::fromUtf8(error.what()));
                    }
                });
            }
            group->second->addWidget(row);
            ++shown;
            continue;
        }
        const bool wasIgnored = ignored.count(feed.externalId) > 0;
        if (wasIgnored && !showIgnored_->isChecked())
            continue;
        ++shown;
        const auto foundSuggestion = suggestionsById.find(feed.externalId);
        const auto suggestion = wasIgnored || foundSuggestion == suggestionsById.end()
            ? std::optional<core::LinkSuggestion>{} : foundSuggestion->second;
        QString why;
        QString suggestedName;
        if (suggestion) {
            for (const auto& reason : suggestion->reasons)
                why += (why.isEmpty() ? QString() : QStringLiteral(", ")) + text(reason);
            if (suggestion->accountId)
                for (const auto& [id, accountName] : open)
                    if (id == *suggestion->accountId)
                        suggestedName = accountName;
        }
        auto* combo = new QComboBox(row);
        combo->setObjectName(QStringLiteral("choice-%1").arg(text(feed.externalId)));
        combo->setProperty("feedId", text(feed.externalId));
        combo->setAccessibleName(tr("What to do with %1").arg(text(feed.name)));
        const auto add = [combo](const QString& label, int kind, qint64 account) {
            combo->addItem(label, QVariantList{kind, account});
        };
        add(wasIgnored ? tr("Keep ignored") : tr("Decide later"), 0, 0);
        if (!wasIgnored)
            add(tr("Ignore this account"), 1, 0);
        add(tr("Create new account “%1”").arg(text(core::suggestedFeedAccountName(feed.name))), 2, 0);
        if (suggestion && suggestion->accountId) {
            QString evidence;
            for (const auto& reason : suggestion->reasons)
                evidence += (evidence.isEmpty() ? QString() : QStringLiteral(", ")) + text(reason);
            combo->addItem(tr("Suggested: %1 (%2)").arg(suggestedName, evidence),
                           QVariantList{3, static_cast<qint64>(*suggestion->accountId)});
            combo->setItemData(combo->count() - 1, tr("Evidence: %1").arg(evidence), Qt::ToolTipRole);
        } else if (suggestion) {
            QString evidence;
            for (const auto& reason : suggestion->reasons)
                evidence += (evidence.isEmpty() ? QString() : QStringLiteral(", ")) + text(reason);
            combo->setItemText(0, tr("Decide later (%1)").arg(evidence));
        }
        for (const auto& [id, accountName] : open)
            if (!suggestion || !suggestion->accountId || id != *suggestion->accountId)
                add(tr("Link to %1").arg(accountName), 3, id);

        auto* createOptions = new QWidget(row);
        createOptions->setObjectName(QStringLiteral("createOptions-%1").arg(text(feed.externalId)));
        auto* details = new QHBoxLayout(createOptions);
        details->setContentsMargins(30, 0, 2, 2);
        auto* nameLabel = new QLabel(tr("Name:"), createOptions);
        auto* newName = new QLineEdit(createOptions);
        nameLabel->setBuddy(newName);
        newName->setObjectName(QStringLiteral("newName-%1").arg(text(feed.externalId)));
        newName->setAccessibleName(tr("New account name for %1").arg(text(feed.name)));
        newName->setText(text(core::suggestedFeedAccountName(feed.name)));
        auto* typeLabel = new QLabel(tr("Type:"), createOptions);
        auto* newType = new QComboBox(createOptions);
        typeLabel->setBuddy(newType);
        newType->setObjectName(QStringLiteral("newType-%1").arg(text(feed.externalId)));
        newType->setAccessibleName(tr("New account type for %1").arg(text(feed.name)));
        newType->addItem(tr("Bank"), QStringLiteral("bank"));
        newType->addItem(tr("Cash"), QStringLiteral("cash"));
        newType->addItem(tr("Credit card"), QStringLiteral("credit_card"));
        newType->addItem(tr("Asset"), QStringLiteral("asset"));
        newType->addItem(tr("Liability"), QStringLiteral("liability"));
        newType->addItem(tr("Investment"), QStringLiteral("investment"));
        const auto rememberedChoice = choices_.find(feed.externalId);
        const auto initialKind = rememberedChoice != choices_.end() && !rememberedChoice->second.newKind.empty()
            ? rememberedChoice->second.newKind : core::suggestedFeedAccountKind(feed.name);
        newType->setCurrentIndex(std::max(0, newType->findData(text(initialKind))));
        auto* taxLabel = new QLabel(tr("Tax treatment:"), createOptions);
        auto* newTax = new QComboBox(createOptions);
        taxLabel->setBuddy(newTax);
        newTax->setObjectName(QStringLiteral("newTax-%1").arg(text(feed.externalId)));
        newTax->setAccessibleName(tr("Investment tax treatment for %1").arg(text(feed.name)));
        newTax->addItem(tr("Taxable"), QStringLiteral("taxable"));
        newTax->addItem(tr("Tax-deferred"), QStringLiteral("tax_deferred"));
        newTax->addItem(tr("Tax-free"), QStringLiteral("tax_free"));
        const auto initialTax = rememberedChoice != choices_.end() && !rememberedChoice->second.newTaxTreatment.empty()
            ? rememberedChoice->second.newTaxTreatment : core::suggestedFeedAccountTaxTreatment(feed.name);
        newTax->setCurrentIndex(std::max(0, newTax->findData(text(initialTax))));
        if (rememberedChoice != choices_.end() && !rememberedChoice->second.newName.empty())
            newName->setText(text(rememberedChoice->second.newName));
        details->addWidget(nameLabel);
        details->addWidget(newName, 2);
        details->addWidget(typeLabel);
        details->addWidget(newType);
        details->addWidget(taxLabel);
        details->addWidget(newTax);
        const auto updateTaxVisibility = [newType, newTax, taxLabel] {
            const bool investment = newType->currentData().toString() == QStringLiteral("investment");
            newTax->setVisible(investment);
            taxLabel->setVisible(investment);
        };
        connect(newType, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [updateTaxVisibility] { updateTaxVisibility(); });
        updateTaxVisibility();
        const auto updateDetailsVisibility = [combo, createOptions] {
            createOptions->setVisible(combo->currentData().toList().value(0).toInt() == 2);
        };
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [updateDetailsVisibility] { updateDetailsVisibility(); });
        updateDetailsVisibility();
        rowLayout->addWidget(createOptions);
        // Back to what was chosen before a refill. A suggestion is never chosen for the person.
        if (const auto chosen = choices_.find(feed.externalId); chosen != choices_.end()) {
            for (int i = 0; i < combo->count(); ++i) {
                const auto entry = combo->itemData(i).toList();
                if (entry[0].toInt() == chosen->second.kind && entry[1].toLongLong() == chosen->second.account)
                    combo->setCurrentIndex(i);
            }
        }
        combo->setMinimumContentsLength(16);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        line->addWidget(combo, 2);
        group->second->addWidget(row);
    }
    groups->addStretch(1);
    empty_->setVisible(shown == 0);
    rows_->show();
    if (auto* first = rows_->findChild<QComboBox*>())
        first->setFocus();
}

bool ConnectionAccountsPane::saveChoices()
{
    remember();
    std::vector<core::LinkChoice> choices;
    struct Edit {
        std::string id;
        std::optional<std::int64_t> destination;
        std::optional<std::string> replacementId;
        core::FeedLinkPreview preview;
    };
    std::vector<Edit> edits;
    const auto currentlyLinked = core::linkedExternalIds(ledger_.database(), batch_.provider);
    const auto existingLinks = core::feedAccountLinks(ledger_.database(), batch_.provider);
    QStringList previewLines;
    for (const auto& feed : batch_.accounts) {
        const auto chosen = choices_.find(feed.externalId);
        if (currentlyLinked.count(feed.externalId)) {
            // Keep the current target if this row has not been changed.
            if (chosen == choices_.end() || chosen->second.kind == 0 || chosen->second.kind == 5 ||
                std::none_of(existingLinks.begin(), existingLinks.end(), [&](const auto& item) { return item.externalId == feed.externalId; }))
                continue;
            const auto destination = chosen->second.kind == 4
                ? std::optional<std::int64_t>{}
                : std::optional<std::int64_t>{chosen->second.account};
            try {
                const auto replacementId = chosen->second.kind == 7
                    ? std::optional<std::string>{chosen->second.replacementExternalId} : std::nullopt;
                auto preview = core::previewFeedLinkChange(ledger_.database(), batch_.provider, feed.externalId, destination, replacementId);
                QString line = replacementId
                    ? tr("Replace %1 with the bank's new ID %2; future downloads keep going to %3. Existing downloads, matches and reconciliations stay with their transactions.")
                          .arg(text(feed.name), text(*replacementId), text(preview.toAccount))
                    : preview.unlink
                    ? tr("Remove %1 → %2. Future downloads stop; existing downloaded rows remain with %2.")
                          .arg(text(feed.name), text(preview.fromAccount))
                    : tr("Move %1 from %2 to %3. Future downloads use %3; %4 pending downloads move. Stored downloads, matches and reconciliations stay with their transactions.")
                          .arg(text(feed.name), text(preview.fromAccount), text(preview.toAccount)).arg(preview.pending);
                if (!preview.otherConnections.empty()) {
                    QString names;
                    for (const auto& name : preview.otherConnections)
                        names += (names.isEmpty() ? QString() : QStringLiteral(", ")) + text(name);
                    line += tr(" This account also receives downloads through %1.").arg(names);
                }
                previewLines.push_back(line);
                edits.push_back({feed.externalId, destination, replacementId, std::move(preview)});
            } catch (const std::exception& error) {
                QMessageBox::warning(this, tr("Can't change this link"), QString::fromUtf8(error.what()));
                return false;
            }
            continue;
        }
        if (chosen == choices_.end() || chosen->second.kind == 0)
            continue;
        core::LinkChoice choice;
        choice.externalId = feed.externalId;
        choice.externalName = feed.name;
        choice.kind = chosen->second.kind == 1 ? core::LinkChoice::Kind::Ignore
                      : chosen->second.kind == 2 ? core::LinkChoice::Kind::New
                                                 : core::LinkChoice::Kind::Existing;
        choice.accountId = chosen->second.account;
        choice.newName = chosen->second.newName;
        choice.newNameProvided = choice.kind == core::LinkChoice::Kind::New;
        choice.newKind = chosen->second.newKind;
        choice.newTaxTreatment = chosen->second.newTaxTreatment;
        choices.push_back(std::move(choice));
    }
    if (!edits.empty()) {
        QMessageBox confirm(this);
        confirm.setWindowTitle(tr("Review link changes"));
        confirm.setIcon(QMessageBox::Question);
        confirm.setText(tr("Save these link changes?") );
        confirm.setInformativeText(previewLines.join(QLatin1Char('\n')));
        confirm.setStandardButtons(QMessageBox::Save | QMessageBox::Cancel);
        if (confirm.exec() != QMessageBox::Save)
            return false;
    }
    std::set<std::int64_t> destinations;
    const auto refuseDuplicateDestination = [&](std::int64_t id) {
        auto account = ledger_.database().prepare("SELECT name FROM account WHERE id=?1");
        account.bind(1, id);
        const auto name = account.step() ? text(account.text(0)) : tr("that account");
        QMessageBox box(QMessageBox::Warning, tr("Can't change these links"),
                        tr("Two feed accounts can't use %1; an account takes only one feed account.").arg(name),
                        QMessageBox::Ok, this);
        box.setObjectName(QStringLiteral("linkRefused"));
        box.exec();
    };
    for (const auto& edit : edits)
        if (edit.destination && !destinations.insert(*edit.destination).second) {
            refuseDuplicateDestination(*edit.destination);
            return false;
        }
    for (const auto& choice : choices)
        if (choice.kind == core::LinkChoice::Kind::Existing && !destinations.insert(choice.accountId).second) {
            refuseDuplicateDestination(choice.accountId);
            return false;
        }
    try {
        const auto linked = core::linkFeedAccounts(ledger_, batch_.provider, choices, todayDate(), reachDate(), &batch_) != 0;
        for (const auto& edit : edits)
            core::changeFeedLink(ledger_, batch_.provider, edit.id, edit.destination, edit.replacementId);
        if (!edits.empty()) core::storeFeed(ledger_.database(), batch_);
        linked_ = linked_ || linked || !edits.empty();
    } catch (const std::exception& error) {
        QMessageBox box(QMessageBox::Warning, tr("Can't link these accounts"), QString::fromUtf8(error.what()), QMessageBox::Ok, this);
        box.setObjectName(QStringLiteral("linkRefused"));
        box.exec();
        return false; // Nothing was changed; the pane stays for another choice.
    }
    batch_.accounts.erase(std::remove_if(batch_.accounts.begin(), batch_.accounts.end(), [&](const auto& account) {
        return !observedFeedIds_.count(account.externalId);
    }), batch_.accounts.end());
    choices_.clear();
    fill();
    emit changed();
    return true;
}

ConnectAccountsDialog::ConnectAccountsDialog(core::Ledger& ledger, core::FeedBatch batch, QWidget* parent)
    : QDialog(parent), pane_(new ConnectionAccountsPane(ledger, std::move(batch), this, false))
{
    setWindowTitle(tr("Connect Accounts"));
    setObjectName(QStringLiteral("connectAccounts"));
    resize(900, 420);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(pane_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)->setObjectName(QStringLiteral("saveLinks"));
    buttons->button(QDialogButtonBox::Cancel)->setObjectName(QStringLiteral("cancelLinks"));
    connect(buttons, &QDialogButtonBox::accepted, this, &ConnectAccountsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    connect(pane_, &ConnectionAccountsPane::changed, this, [this] {
        if (pane_->recoveryStartDate())
            QDialog::accept();
    });
}

void ConnectAccountsDialog::accept()
{
    if (pane_->saveChoices())
        QDialog::accept();
}

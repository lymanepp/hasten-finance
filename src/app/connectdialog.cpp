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
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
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
        choices_[id] = {combo->currentData().toList().value(0).toInt(), combo->currentData().toList().value(1).toLongLong()};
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
    auto accounts = db.prepare("SELECT id, name FROM account WHERE closed = 0 ORDER BY name COLLATE NOCASE");
    std::vector<std::pair<std::int64_t, QString>> open;
    while (accounts.step())
        if (!taken.count(accounts.integer(0)))
            open.emplace_back(accounts.integer(0), text(accounts.text(1)));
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
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(2, 2, 2, 2);
        auto* name = new ElidingLabel(text(feed.name), row);
        name->setObjectName(QStringLiteral("feedAccountName-%1").arg(text(feed.externalId)));
        name->setAccessibleName(tr("Bank account: %1").arg(text(feed.name)));
        line->addWidget(name, 2);
        auto* balance = new QLabel(feed.balance ? text(feed.balance->toString()) : QString(), row);
        balance->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        balance->setMinimumWidth(64);
        line->addWidget(balance);

        if (linked.count(feed.externalId)) {
            const auto linkedRow = linksByExternalId.find(feed.externalId);
            auto* association = new QLabel(linkedRow == linksByExternalId.end()
                ? tr("Linked") : tr("Linked to %1").arg(text(linkedRow->second.accountName)), row);
            association->setAccessibleName(association->text());
            association->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            line->addWidget(association, 2);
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
        const QString evidence = !suggestion ? QString() : suggestion->accountId
            ? tr("%1 (%2)").arg(suggestedName, why) : tr("Decide later (%1)").arg(why);
        auto* suggestionLabel = new QLabel(evidence);
        suggestionLabel->setObjectName(QStringLiteral("suggestion-%1").arg(text(feed.externalId)));
        suggestionLabel->setToolTip(evidence);
        suggestionLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        line->addWidget(suggestionLabel, 2);

        auto* combo = new QComboBox;
        combo->setObjectName(QStringLiteral("choice-%1").arg(text(feed.externalId)));
        combo->setProperty("feedId", text(feed.externalId));
        combo->setAccessibleName(tr("What to do with %1").arg(text(feed.name)));
        const auto add = [combo](const QString& label, int kind, qint64 account) {
            combo->addItem(label, QVariantList{kind, account});
        };
        add(wasIgnored ? tr("Keep ignored") : tr("Decide later"), 0, 0);
        if (!wasIgnored)
            add(tr("Ignore this account"), 1, 0);
        add(tr("Create new account “%1”").arg(text(feed.name)), 2, 0);
        if (suggestion && suggestion->accountId)
            add(tr("Link to %1 (suggested)").arg(suggestedName), 3, *suggestion->accountId);
        for (const auto& [id, accountName] : open)
            if (!suggestion || !suggestion->accountId || id != *suggestion->accountId)
                add(tr("Link to %1").arg(accountName), 3, id);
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
    for (const auto& feed : batch_.accounts) {
        const auto chosen = choices_.find(feed.externalId);
        if (chosen == choices_.end() || chosen->second.kind == 0)
            continue;
        core::LinkChoice choice;
        choice.externalId = feed.externalId;
        choice.externalName = feed.name;
        choice.kind = chosen->second.kind == 1 ? core::LinkChoice::Kind::Ignore
                      : chosen->second.kind == 2 ? core::LinkChoice::Kind::New
                                                 : core::LinkChoice::Kind::Existing;
        choice.accountId = chosen->second.account;
        choices.push_back(std::move(choice));
    }
    try {
        const auto linked = core::linkFeedAccounts(ledger_, batch_.provider, choices, todayDate(), reachDate(), &batch_) != 0;
        linked_ = linked_ || linked;
    } catch (const std::exception& error) {
        QMessageBox box(QMessageBox::Warning, tr("Can't link these accounts"), QString::fromUtf8(error.what()), QMessageBox::Ok, this);
        box.setObjectName(QStringLiteral("linkRefused"));
        box.exec();
        return false; // Nothing was changed; the pane stays for another choice.
    }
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

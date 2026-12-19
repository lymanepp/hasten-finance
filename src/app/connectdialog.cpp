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
#include <QGridLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

#include <algorithm>

namespace {
QString text(const std::string& value) { return QString::fromStdString(value); }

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

std::size_t ConnectAccountsDialog::newCount(core::Ledger& ledger, const core::FeedBatch& batch)
{
    std::vector<std::string> ids;
    for (const auto& account : batch.accounts)
        ids.push_back(account.externalId);
    return core::newFeedAccounts(ledger.database(), batch.provider, ids).size();
}

ConnectAccountsDialog::ConnectAccountsDialog(core::Ledger& ledger, core::FeedBatch batch, QWidget* parent)
    : QDialog(parent), ledger_(ledger), batch_(std::move(batch))
{
    setWindowTitle(tr("Connect Accounts"));
    setObjectName(QStringLiteral("connectAccounts"));
    resize(900, 420);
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
    connect(showIgnored_, &QCheckBox::toggled, this, [this] {
        remember();
        fill();
    });
    layout->addWidget(showIgnored_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)->setObjectName(QStringLiteral("saveLinks"));
    buttons->button(QDialogButtonBox::Cancel)->setObjectName(QStringLiteral("cancelLinks"));
    connect(buttons, &QDialogButtonBox::accepted, this, &ConnectAccountsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    fill();
}

// The combo boxes' current choices, kept while the list is rebuilt.
void ConnectAccountsDialog::remember()
{
    if (!grid_)
        return;
    for (auto* combo : rows_->findChildren<QComboBox*>()) {
        const auto id = combo->property("feedId").toString().toStdString();
        choices_[id] = {combo->currentData().toList().value(0).toInt(), combo->currentData().toList().value(1).toLongLong()};
    }
}

void ConnectAccountsDialog::fill()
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

    delete rows_->layout();
    qDeleteAll(rows_->children());
    grid_ = new QGridLayout(rows_);
    int row = 0;
    const QStringList headings{tr("Bank"), tr("Account"), tr("Last four"), tr("Balance"), tr("Suggestion"), tr("What to do"), tr("Recovery")};
    for (int column = 0; column < headings.size(); ++column) {
        auto* heading = new QLabel(QStringLiteral("<b>%1</b>").arg(headings[column].toHtmlEscaped()));
        heading->setTextFormat(Qt::RichText);
        grid_->addWidget(heading, row, column);
    }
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

    int shown = 0;
    for (const auto& feed : batch_.accounts) {
        if (linked.count(feed.externalId)) {
            const auto recovery = std::find_if(recoveries.begin(), recoveries.end(), [&](const auto& item) {
                return item.externalId == feed.externalId;
            });
            if (recovery == recoveries.end())
                continue;
            ++row;
            ++shown;
            grid_->addWidget(new QLabel(text(feed.institution)), row, 0);
            grid_->addWidget(new QLabel(text(feed.name)), row, 1);
            grid_->addWidget(new QLabel(text(core::lastFourDigits(feed.name))), row, 2);
            grid_->addWidget(new QLabel(feed.balance ? text(feed.balance->toString()) : QString()), row, 3);
            grid_->addWidget(new QLabel(tr("Earlier items are available")), row, 4);
            const auto defaultDate = QDate::fromString(text(recovery->defaultStartDate), Qt::ISODate);
            const auto currentDate = QDate::fromString(text(recovery->startDate), Qt::ISODate);
            auto* date = new QDateEdit(defaultDate);
            date->setCalendarPopup(true);
            date->setDateRange(reachQDate, currentDate.addDays(-1));
            grid_->addWidget(date, row, 5);
            auto* include = new QPushButton(tr("Include earlier downloads"));
            include->setObjectName(QStringLiteral("includeEarlier-%1").arg(text(feed.externalId)));
            grid_->addWidget(include, row, 6);
            connect(include, &QPushButton::clicked, this, [this, feed, date, providerReach] {
                try {
                    const auto picked = date->date();
                    core::includeEarlierFeedItems(ledger_, batch_.provider, feed.externalId,
                                                  std::chrono::year{picked.year()} / picked.month() / picked.day(),
                                                  providerReach);
                    recoveryStart_ = std::chrono::year{picked.year()} / picked.month() / picked.day();
                    linked_ = true;
                    QDialog::accept();
                } catch (const std::exception& error) {
                    QMessageBox::warning(this, tr("Can't include earlier downloads"), QString::fromUtf8(error.what()));
                }
            });
            continue;
        }
        const bool wasIgnored = ignored.count(feed.externalId) > 0;
        if (wasIgnored && !showIgnored_->isChecked())
            continue;
        ++row;
        ++shown;
        const auto foundSuggestion = suggestionsById.find(feed.externalId);
        const auto suggestion = wasIgnored || foundSuggestion == suggestionsById.end()
            ? std::optional<core::LinkSuggestion>{} : foundSuggestion->second;
        grid_->addWidget(new QLabel(text(feed.institution)), row, 0);
        grid_->addWidget(new QLabel(text(feed.name)), row, 1);
        grid_->addWidget(new QLabel(text(core::lastFourDigits(feed.name))), row, 2);
        auto* balance = new QLabel(feed.balance ? text(feed.balance->toString()) : QString());
        balance->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid_->addWidget(balance, row, 3);
        QString why;
        QString suggestedName;
        if (suggestion) {
            for (const auto& reason : suggestion->reasons)
                why += (why.isEmpty() ? QString() : QStringLiteral(", ")) + text(reason);
            if (suggestion->accountId)
                for (const auto& [id, name] : open)
                    if (id == *suggestion->accountId)
                        suggestedName = name;
        }
        const QString evidence = !suggestion ? QString() : suggestion->accountId
            ? tr("%1 (%2)").arg(suggestedName, why) : tr("Decide later (%1)").arg(why);
        auto* suggestionLabel = new QLabel(evidence);
        suggestionLabel->setObjectName(QStringLiteral("suggestion-%1").arg(text(feed.externalId)));
        grid_->addWidget(suggestionLabel, row, 4);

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
        for (const auto& [id, name] : open)
            if (!suggestion || !suggestion->accountId || id != *suggestion->accountId)
                add(tr("Link to %1").arg(name), 3, id);
        // Back to what was chosen before a refill. A suggestion is never chosen for the person.
        if (const auto chosen = choices_.find(feed.externalId); chosen != choices_.end()) {
            for (int i = 0; i < combo->count(); ++i) {
                const auto entry = combo->itemData(i).toList();
                if (entry[0].toInt() == chosen->second.kind && entry[1].toLongLong() == chosen->second.account)
                    combo->setCurrentIndex(i);
            }
        }
        grid_->addWidget(combo, row, 5);
    }
    grid_->setColumnStretch(1, 1);
    grid_->setRowStretch(row + 1, 1);
    empty_->setVisible(shown == 0);
    rows_->show();
    if (auto* first = rows_->findChild<QComboBox*>())
        first->setFocus();
}

void ConnectAccountsDialog::accept()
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
        linked_ = core::linkFeedAccounts(ledger_, batch_.provider, choices, todayDate(), reachDate(), &batch_) != 0;
    } catch (const std::exception& error) {
        QMessageBox box(QMessageBox::Warning, tr("Can't link these accounts"), QString::fromUtf8(error.what()), QMessageBox::Ok, this);
        box.setObjectName(QStringLiteral("linkRefused"));
        box.exec();
        return; // Nothing was changed; the window stays for another choice.
    }
    QDialog::accept();
}

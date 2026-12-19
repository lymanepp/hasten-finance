// SPDX-License-Identifier: GPL-3.0-or-later
#include "accountdialog.h"
#include "dateedit.h"

#include "core/database.h"
#include "core/reconcile.h"
#include "core/money.h"

#include <QDate>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QThreadPool>
#include <QVBoxLayout>

namespace {
QString kindName(const std::string& kind, const std::string& tax)
{
    if (kind == "investment") {
        if (tax == "tax_deferred")
            return AccountDialog::tr("Investment, tax-deferred");
        if (tax == "tax_free")
            return AccountDialog::tr("Investment, tax-free");
        return AccountDialog::tr("Investment, taxable");
    }
    if (kind == "bank")
        return AccountDialog::tr("Bank");
    if (kind == "cash")
        return AccountDialog::tr("Cash");
    if (kind == "credit_card")
        return AccountDialog::tr("Credit card");
    if (kind == "asset")
        return AccountDialog::tr("Asset");
    if (kind == "liability")
        return AccountDialog::tr("Liability");
    return QString::fromStdString(kind);
}

QString money(std::int64_t cents) { return QString::fromStdString(core::Money::fromCents(cents).toString()); }

QString date(const std::string& iso)
{
    const auto day = QDate::fromString(QString::fromStdString(iso), Qt::ISODate);
    return day.isValid() ? day.toString(DateEdit::format()) : QString::fromStdString(iso);
}

QLabel* value(const QString& text, const QString& name)
{
    auto* label = new QLabel(text);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

QString privacySafeAccountName(QString name)
{
    QList<int> digits;
    for (int i = 0; i < name.size(); ++i)
        if (name.at(i) >= QLatin1Char('0') && name.at(i) <= QLatin1Char('9')) digits.push_back(i);
    for (int i = 0; i < digits.size() - 4; ++i) name[digits.at(i)] = QChar(0x2022);
    return name.isEmpty() ? AccountDialog::tr("Provider account (not yet downloaded)") : name;
}

QString downloadTime(const std::string& iso)
{
    if (iso.empty()) return AccountDialog::tr("Never");
    const auto parsed = QDateTime::fromString(QString::fromStdString(iso), Qt::ISODate);
    return parsed.isValid() ? parsed.toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm 'UTC'"))
                            : QString::fromStdString(iso);
}
} // namespace

AccountDialog::AccountDialog(core::Database& db, std::int64_t account, std::int64_t balance,
                             std::vector<core::FeedAccountDownloadInfo> downloads,
                             DownloadStatus downloadStatus, QWidget* parent)
    : QDialog(parent)
{
    auto about = db.prepare("SELECT name, kind, tax_treatment, description, closed FROM account WHERE id = ?1");
    about.bind(1, account);
    if (!about.step())
        throw std::runtime_error("That account isn't in this ledger.");
    const auto name = QString::fromStdString(about.text(0));
    setWindowTitle(tr("%1 — Details").arg(name));
    resize(460, 0);

    auto* layout = new QVBoxLayout(this);
    auto* general = new QGroupBox(tr("Account"));
    auto* form = new QFormLayout(general);
    form->addRow(tr("Name:"), value(name, QStringLiteral("detailName")));
    form->addRow(tr("Type:"), value(kindName(about.text(1), about.text(2)), QStringLiteral("detailType")));
    const auto description = QString::fromStdString(about.text(3));
    form->addRow(tr("Description:"), value(description.isEmpty() ? tr("None") : description,
                                          QStringLiteral("detailDescription")));
    form->addRow(tr("Status:"), value(about.integer(4) ? tr("Closed") : tr("Open"), QStringLiteral("detailStatus")));
    layout->addWidget(general);

    auto* activity = new QGroupBox(tr("Activity"));
    auto* facts = new QFormLayout(activity);
    facts->addRow(tr("Balance today:"), value(money(balance), QStringLiteral("detailBalance")));
    auto counts = db.prepare("SELECT count(*), min(date), max(date) FROM txn WHERE account_id = ?1");
    counts.bind(1, account);
    counts.step();
    const auto count = counts.integer(0);
    facts->addRow(tr("Transactions:"), value(QLocale().toString(static_cast<qlonglong>(count)),
                                            QStringLiteral("detailCount")));
    if (count > 0)
        facts->addRow(tr("Dates:"), value(tr("%1 to %2").arg(date(counts.text(1)), date(counts.text(2))),
                                         QStringLiteral("detailDates")));
    auto reconciled = db.prepare("SELECT statement_date, ending_balance FROM reconciliation "
                                 "WHERE account_id = ?1 ORDER BY completed_at DESC, id DESC LIMIT 1");
    reconciled.bind(1, account);
    facts->addRow(tr("Last reconciled:"),
                  value(reconciled.step() ? tr("%1, ending balance %2").arg(date(reconciled.text(0)),
                                                                            money(reconciled.integer(1)))
                                          : tr("Never"),
                        QStringLiteral("detailReconciled")));
    if (auto warning=core::unbalancedStatement(db,account)) {
        QString changes=tr("Statement no longer balances. Difference %1").arg(money(warning->difference));
        for (const auto& change:warning->changes)
            changes+=QStringLiteral("\n")+QString::fromStdString(change);
        facts->addRow(value(changes,QStringLiteral("detailStatementWarning")));
    }
    layout->addWidget(activity);

    auto* downloadGroup = new QGroupBox(tr("Downloads"));
    auto* downloadForm = new QFormLayout(downloadGroup);
    if (downloads.empty()) {
        downloadForm->addRow(tr("Status:"), value(tr("Not linked"), QStringLiteral("detailDownloadStatus")));
    } else {
        for (std::size_t i = 0; i < downloads.size(); ++i) {
            const auto& info = downloads[i];
            const auto suffix = i == 0 ? QString{} : QString::number(static_cast<qulonglong>(i));
            downloadForm->addRow(tr("Connection:"), value(QString::fromStdString(info.connection.name),
                                      QStringLiteral("detailConnectionName") + suffix));
            const QString status = downloadStatus ? tr("Checking credential…") : tr("Status unavailable");
            downloadForm->addRow(tr("Status:"), value(status, QStringLiteral("detailDownloadStatus") + suffix));
            downloadForm->addRow(tr("Bank account:"), value(privacySafeAccountName(QString::fromStdString(info.externalAccountName)),
                                      QStringLiteral("detailFeedAccount") + suffix));
            if (info.stale)
                downloadForm->addRow(tr("Feed account status:"), value(tr("No longer reported"),
                                          QStringLiteral("detailFeedAccountStatus") + suffix));
            downloadForm->addRow(tr("Link starts:"), value(date(info.startDate), QStringLiteral("detailLinkStart") + suffix));
            downloadForm->addRow(tr("Account last reported:"), value(info.lastSeen.empty() ? tr("Unknown") : date(info.lastSeen.substr(0, 10)),
                                      QStringLiteral("detailAccountLastSeen") + suffix));
            downloadForm->addRow(tr("Connection's last successful download:"), value(downloadTime(info.lastDownload),
                                      QStringLiteral("detailLastDownload") + suffix));
            auto* openConnection = new QPushButton(tr("Open in Connections…"), downloadGroup);
            openConnection->setObjectName(QStringLiteral("openFeedConnection") + suffix);
            connect(openConnection, &QPushButton::clicked, this, [this, provider = QString::fromStdString(info.connection.id),
                                                                  externalId = QString::fromStdString(info.externalAccountId)] {
                emit connectionsRequested(provider, externalId);
            });
            downloadForm->addRow(openConnection);
        }
    }
    layout->addWidget(downloadGroup);

    auto* note = new QLabel(tr("Read-only for now. Editing details arrives with account editing."));
    note->setWordWrap(true);
    note->setEnabled(false);
    layout->addWidget(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    if (downloadStatus) {
        const QPointer<AccountDialog> guard(this);
        for (std::size_t i = 0; i < downloads.size(); ++i) {
            const auto info = downloads[i];
            QThreadPool::globalInstance()->start([guard, info, downloadStatus, i] {
                QString status;
                try {
                    status = downloadStatus(info);
                } catch (...) {
                    status = AccountDialog::tr("Credential unavailable");
                }
                if (!guard) return;
                QMetaObject::invokeMethod(guard.data(), [guard, i, status] {
                    if (guard) guard->setDownloadStatus(i, status);
                }, Qt::QueuedConnection);
            });
        }
    }
}

void AccountDialog::setDownloadStatus(std::size_t index, const QString& status)
{
    const auto suffix = index == 0 ? QString{} : QString::number(static_cast<qulonglong>(index));
    if (auto* label = findChild<QLabel*>(QStringLiteral("detailDownloadStatus") + suffix))
        label->setText(status);
}

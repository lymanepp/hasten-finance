// SPDX-License-Identifier: GPL-3.0-or-later
#include "downloadpanel.h"
#include "core/description.h"
#include <stdexcept>
#include "dateedit.h"
#include "core/download.h"
#include "core/ledger.h"
#include "core/money.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace {
QString text(const std::string& s) { return QString::fromStdString(s); }
QString date(const std::string& s) { return QDate::fromString(text(s), Qt::ISODate).toString(DateEdit::format()); }

QString candidate(const core::Candidate& c)
{
    return QObject::tr("%1  %2  (#%3)").arg(date(c.date), text(c.payee)).arg(c.txnId);
}
} // namespace

DownloadPanel::DownloadPanel(QWidget* parent) : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* bar = new QHBoxLayout;
    layout->addLayout(bar);
    bar->addWidget(new QLabel(tr("<b>Downloaded</b>")));
    bar->addStretch();
    list_ = new QTableWidget(0, 4);
    list_->setObjectName(QStringLiteral("downloads"));
    list_->setHorizontalHeaderLabels({tr("Date"), tr("Downloaded name"), tr("Amount"), tr("Suggestion")});
    list_->setSelectionBehavior(QAbstractItemView::SelectRows);
    list_->setTabKeyNavigation(false);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list_->verticalHeader()->hide();
    list_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    list_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    list_->setColumnWidth(0, fontMetrics().horizontalAdvance(QStringLiteral("8888-88-88    ")));
    list_->setColumnWidth(2, fontMetrics().horizontalAdvance(QStringLiteral("-8,888,888.88    ")));
    list_->setMaximumHeight(fontMetrics().height() * 10);
    layout->addWidget(list_);
    auto button = [&](const QString& label, const QString& name, Action action) {
        auto* b = new QPushButton(label);
        b->setObjectName(name);
        bar->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, action] {
            auto* row = list_->item(list_->currentRow(), 0);
            if (row)
                emit requested(action == Action::Ignore && ignored_->isChecked() ? Action::Restore : action,
                               row->data(Qt::UserRole).toLongLong());
        });
        return b;
    };
    accept_ = button(tr("Accept"), QStringLiteral("acceptDownload"), Action::Accept);
    reject_ = button(tr("Not a transfer"), QStringLiteral("rejectTransfer"), Action::RejectTransfer);
    match_ = button(tr("Match…"), QStringLiteral("matchDownload"), Action::Match);
    ignore_ = button(tr("Ignore"), QStringLiteral("ignoreDownload"), Action::Ignore);
    all_ = button(tr("Accept All"), QStringLiteral("acceptAllDownloads"), Action::All);
    ignored_ = new QCheckBox(tr("Show Ignored"));
    ignored_->setObjectName(QStringLiteral("ignoredDownloads"));
    bar->addWidget(ignored_);
    connect(ignored_, &QCheckBox::toggled, this, &DownloadPanel::filterChanged);
    connect(list_, &QTableWidget::currentCellChanged, this, &DownloadPanel::updateButtons);
    hide();
}

void DownloadPanel::focusList()
{
    if (list_->rowCount())
        list_->setFocus();
    else
        ignored_->setFocus();
}

std::optional<std::int64_t> DownloadPanel::partner(qint64 item) const
{
    for (const auto& s : suggestions_)
        if (s.feedItemId == item && s.transfer)
            return s.transfer->item;
    return std::nullopt;
}

void DownloadPanel::updateButtons()
{
    const int i = list_->currentRow();
    const bool open = !ignored_->isChecked() && i >= 0 && i < static_cast<int>(suggestions_.size());
    accept_->setEnabled(open);
    reject_->setVisible(open && suggestions_[i].transfer.has_value());
    match_->setEnabled(open && !suggestions_[i].candidates.empty());
    ignore_->setEnabled(open || (ignored_->isChecked() && i >= 0));
    ignore_->setText(ignored_->isChecked() ? tr("Restore") : tr("Ignore"));
    all_->setEnabled(!ignored_->isChecked() && std::any_of(suggestions_.begin(), suggestions_.end(),
        [](const auto& s) { return s.transfer || s.outcome == core::MatchOutcome::Suggested; }));
}

void DownloadPanel::reload(core::Database& db, qint64 account)
{
    const QSignalBlocker block(list_);
    const QSignalBlocker toggle(ignored_);
    const int previous = account == account_ ? list_->currentRow() : 0;
    const auto* selected = list_->item(previous, 0);
    const auto selectedId = account == account_ && selected ? selected->data(Qt::UserRole) : QVariant();
    int keep = -1;
    if (account != account_)
        ignored_->setChecked(false);
    account_ = account;
    auto query = db.prepare("SELECT f.id,posted,description,amount,g.feed_item_id FROM feed_item f "
                            "LEFT JOIN feed_ignore g ON g.feed_item_id=f.id LEFT JOIN feed_match m ON m.feed_item_id=f.id "
                            "WHERE f.account_id=?1 AND m.feed_item_id IS NULL "
                            "AND NOT EXISTS (SELECT 1 FROM feed_conflict c WHERE c.feed_item_id=f.id) ORDER BY posted,f.id");
    query.bind(1, static_cast<std::int64_t>(account));
    struct Row { qint64 id; QString day, raw, amount; bool ignored; };
    std::vector<Row> rows;
    int hidden = 0;
    while (query.step()) {
        rows.push_back({query.integer(0), date(query.text(1)), text(query.text(2)),
                        text(core::Money::fromCents(query.integer(3)).toString()), !query.isNull(4)});
        if (rows.back().ignored)
            ++hidden;
    }
    if (!hidden)
        ignored_->setChecked(false);
    ignored_->setEnabled(hidden > 0);
    const bool ignored = ignored_->isChecked();
    suggestions_.clear();
    if (!ignored && rows.size() > static_cast<size_t>(hidden))
        suggestions_ = core::suggestMatches(db, account);
    list_->clearContents();
    list_->setRowCount(ignored ? hidden : static_cast<int>(suggestions_.size()));
    int i = 0;
    for (const auto& row : rows) {
        if (row.ignored != ignored)
            continue;
        if (selectedId.isValid() && row.id == selectedId.toLongLong())
            keep = i;
        auto* day = new QTableWidgetItem(row.day);
        day->setData(Qt::UserRole, row.id);
        list_->setItem(i, 0, day);
        QString name, suggestion;
        if (ignored) {
            name = text(core::downloadedName(row.raw.toStdString()));
            suggestion = tr("Ignored");
        } else {
            const auto& s = suggestions_.at(i);
            name = text(s.name);
            if (s.transfer) {
                const auto& t = *s.transfer;
                suggestion = (t.outgoing ? tr("Transfer to %1 · %2 · %3") : tr("Transfer from %1 · %2 · %3"))
                    .arg(text(t.account), date(t.posted), text(t.description));
            } else if (s.candidates.empty() && s.outcome == core::MatchOutcome::Review) {
                suggestion = tr("Review · Multiple possible transfers");
            } else
                suggestion = s.duplicate ? tr("Possible duplicate · %1").arg(candidate(*s.duplicate))
                : s.candidates.empty() ? tr("New · %1").arg(text(s.payee))
                : tr("%1% · %2").arg(qRound(s.confidence * 100)).arg(candidate(s.candidates.front()));
        }
        auto* payee = new QTableWidgetItem(name);
        payee->setToolTip(row.raw.toHtmlEscaped().prepend(QStringLiteral("<qt>")).append(QStringLiteral("</qt>")));
        list_->setItem(i, 1, payee);
        auto* amount = new QTableWidgetItem(row.amount);
        amount->setTextAlignment(Qt::AlignVCenter | Qt::AlignRight);
        list_->setItem(i, 2, amount);
        auto* detail = new QTableWidgetItem(suggestion);
        detail->setToolTip(suggestion.toHtmlEscaped().prepend(QStringLiteral("<qt>")).append(QStringLiteral("</qt>")));
        list_->setItem(i++, 3, detail);
    }
    if (!ignored) {
        auto versions = db.prepare(
            "SELECT c.posted,c.description,c.amount,f.posted,f.description,f.amount,c.external_account_id,f.external_account_id "
            "FROM feed_conflict c JOIN feed_item f ON f.id=c.feed_item_id WHERE f.account_id=?1 ORDER BY c.id");
        versions.bind(1, static_cast<std::int64_t>(account));
        while (versions.step()) {
            list_->insertRow(i);
            list_->setItem(i, 0, new QTableWidgetItem(date(versions.text(0))));
            list_->setItem(i, 1, new QTableWidgetItem(text(versions.text(1))));
            list_->setItem(i, 2, new QTableWidgetItem(text(core::Money::fromCents(versions.integer(2)).toString())));
            const auto detail = tr("Needs review · Original %1 %2 %3 · Account %4 → %5")
                .arg(date(versions.text(3)), text(versions.text(4)), text(core::Money::fromCents(versions.integer(5)).toString()),
                     text(versions.text(7)), text(versions.text(6)));
            auto* review = new QTableWidgetItem(detail);
            review->setToolTip(detail.toHtmlEscaped().prepend(QStringLiteral("<qt>")).append(QStringLiteral("</qt>")));
            list_->setItem(i++, 3, review);
        }
    }
    if (i)
        list_->setCurrentCell(keep >= 0 ? keep : std::clamp(previous, 0, i - 1), 0);
    updateButtons();
    setVisible(i > 0 || hidden > 0);
    emit available(i > 0 || hidden > 0);
}

bool DownloadPanel::chooseMatch(core::Ledger& ledger, qint64 item)
{
    // Copy IDs before entering the modal loop. A download can finish while it is open.
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Match Download"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QListWidget;
    list->setObjectName(QStringLiteral("matchCandidates"));
    layout->addWidget(list);
    for (const auto& s : suggestions_) {
        if (s.feedItemId != item)
            continue;
        for (const auto& c : s.candidates) {
            auto* choice = new QListWidgetItem(candidate(c) + (c.noAmount ? tr(" — fill amount") : QString()), list);
            choice->setData(Qt::UserRole, qint64(c.txnId));
        }
    }
    if (!list->count())
        return false;
    list->setCurrentRow(0);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(list, &QListWidget::itemActivated, &dialog, &QDialog::accept);
    dialog.resize(460, 300);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    core::match(ledger, item, list->currentItem()->data(Qt::UserRole).toLongLong());
    return true;
}

bool DownloadPanel::editRules(core::Ledger& ledger)
{
    QDialog dialog(window());
    dialog.setWindowTitle(tr("Renaming Rules"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QListWidget;
    list->setObjectName(QStringLiteral("renameRules"));
    layout->addWidget(list);
    auto& db = ledger.database();
    auto rules = core::loadRenameRules(db);
    auto ids = db.prepare("SELECT id FROM rename_rule ORDER BY id");
    for (const auto& rule : rules) {
        if (!ids.step())
            throw std::runtime_error("The list of rules changed.");
        auto* choice = new QListWidgetItem(text(rule.pattern) + (rule.exact ? QString() : QStringLiteral("…"))
                                           + QStringLiteral(" → ") + text(rule.payee), list);
        choice->setData(Qt::UserRole, qint64(ids.integer(0)));
    }
    ids.reset();
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto* pattern = new QLineEdit;
    auto* kind = new QComboBox;
    kind->addItems({tr("Starts with"), tr("Exactly")});
    auto* payee = new QLineEdit;
    payee->setObjectName(QStringLiteral("rulePayee"));
    auto* category = new QComboBox;
    category->addItem(tr("Use memorized category"));
    auto categories = db.prepare("WITH RECURSIVE path(id,name) AS (SELECT id,name FROM category WHERE parent_id IS NULL "
                                 "UNION ALL SELECT c.id,p.name||':'||c.name FROM category c JOIN path p ON p.id=c.parent_id) "
                                 "SELECT id,name FROM path ORDER BY name COLLATE NOCASE");
    while (categories.step())
        category->addItem(text(categories.text(1)), qint64(categories.integer(0)));
    form->addRow(tr("Match"), kind);
    form->addRow(tr("Downloaded name"), pattern);
    form->addRow(tr("Payee"), payee);
    form->addRow(tr("Category"), category);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto* remove = buttons->addButton(tr("Remove"), QDialogButtonBox::DestructiveRole);
    layout->addWidget(buttons);
    connect(list, &QListWidget::currentRowChanged, &dialog, [&](int index) {
        if (index < 0)
            return;
        const auto& rule = rules.at(index);
        pattern->setText(text(rule.pattern));
        kind->setCurrentIndex(rule.exact ? 1 : 0);
        payee->setText(text(rule.payee));
        category->setCurrentIndex(rule.categoryId ? category->findData(qint64(*rule.categoryId)) : 0);
    });
    list->setCurrentRow(0);
    if (rules.empty()) {
        layout->insertWidget(0, new QLabel(tr("Rename an accepted transaction to create your first rule.")));
        buttons->button(QDialogButtonBox::Save)->setEnabled(false);
        remove->setEnabled(false);
    }
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(remove, &QPushButton::clicked, &dialog, [&] { dialog.done(2); });
    dialog.resize(480, 360);
    const int result = dialog.exec();
    if (!result || !list->currentItem())
        return false;
    const auto id = list->currentItem()->data(Qt::UserRole).toLongLong();
    if (result == 2) {
        core::removeRule(ledger, id);
    } else {
        core::RenameRule rule{pattern->text().trimmed().toStdString(), kind->currentIndex() == 1,
                              payee->text().trimmed().toStdString(), std::nullopt};
        if (category->currentIndex() > 0)
            rule.categoryId = category->currentData().toLongLong();
        core::editRule(ledger, id, rule);
    }
    return true;
}

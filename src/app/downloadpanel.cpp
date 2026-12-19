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
#include <QShortcut>
#include <QTableWidget>
#include <QMessageBox>
#include <QVBoxLayout>

#include <algorithm>

namespace {
QString text(const std::string& s) { return QString::fromStdString(s); }
QString date(const std::string& s) { return QDate::fromString(text(s), Qt::ISODate).toString(DateEdit::format()); }

class DateItem final : public QTableWidgetItem {
public:
    explicit DateItem(const QString& label) : QTableWidgetItem(label) {}
    bool operator<(const QTableWidgetItem& other) const override
    {
        return data(Qt::UserRole + 2).toString() < other.data(Qt::UserRole + 2).toString();
    }
};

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
    title_ = new QLabel(tr("<b>Downloaded</b>"));
    title_->setObjectName(QStringLiteral("downloadTitle"));
    bar->addWidget(title_);
    filter_ = new QLineEdit;
    filter_->setObjectName(QStringLiteral("downloadFilter"));
    filter_->setPlaceholderText(tr("Filter downloads"));
    filter_->setMaximumWidth(220);
    bar->addWidget(filter_);
    bar->addStretch();
    list_ = new QTableWidget(0, 4);
    list_->setObjectName(QStringLiteral("downloads"));
    list_->setHorizontalHeaderLabels({tr("Date"), tr("Downloaded name"), tr("Amount"), tr("Suggestion")});
    list_->setSelectionBehavior(QAbstractItemView::SelectRows);
    list_->setTabKeyNavigation(false);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list_->setSortingEnabled(true);
    list_->sortItems(0, Qt::AscendingOrder);
    list_->verticalHeader()->hide();
    list_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    list_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    list_->setColumnWidth(0, fontMetrics().horizontalAdvance(QStringLiteral("8888-88-88    ")));
    list_->setColumnWidth(2, fontMetrics().horizontalAdvance(QStringLiteral("-8,888,888.88    ")));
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
    review_ = button(tr("Review versions…"), QStringLiteral("reviewDownloadConflict"), Action::ReviewConflict);
    finish_ = button(tr("Finish Later"), QStringLiteral("finishDownloadReview"), Action::FinishLater);
    auto shortcut = [this](const QKeySequence& key, Action action, const QString& name) {
        auto* keyAction = new QShortcut(key, this);
        keyAction->setObjectName(name);
        keyAction->setContext(Qt::WidgetWithChildrenShortcut);
        connect(keyAction, &QShortcut::activated, this, [this, action] {
            const auto* selected = list_->item(list_->currentRow(), 0);
            if (!selected) return;
            const bool conflict = selected->data(Qt::UserRole + 1).toBool();
            if (conflict && action != Action::ReviewConflict && action != Action::All) return;
            if (!conflict && action == Action::ReviewConflict) return;
            emit requested(action == Action::Ignore && ignored_->isChecked() ? Action::Restore : action,
                           selected->data(Qt::UserRole).toLongLong());
        });
    };
    shortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), Action::Accept, QStringLiteral("acceptDownloadShortcut"));
    shortcut(QKeySequence(Qt::CTRL | Qt::Key_M), Action::Match, QStringLiteral("matchDownloadShortcut"));
    shortcut(QKeySequence(Qt::CTRL | Qt::Key_I), Action::Ignore, QStringLiteral("ignoreDownloadShortcut"));
    shortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A), Action::All, QStringLiteral("acceptAllDownloadsShortcut"));
    shortcut(QKeySequence(Qt::ALT | Qt::Key_R), Action::ReviewConflict, QStringLiteral("reviewConflictShortcut"));
    ignored_ = new QCheckBox(tr("Show Ignored"));
    ignored_->setObjectName(QStringLiteral("ignoredDownloads"));
    bar->addWidget(ignored_);
    connect(ignored_, &QCheckBox::toggled, this, &DownloadPanel::filterChanged);
    connect(filter_, &QLineEdit::textChanged, this, [this] { updateFilter(); });
    connect(list_, &QTableWidget::currentCellChanged, this, &DownloadPanel::updateButtons);
    connect(list_, &QTableWidget::itemActivated, this, [this](QTableWidgetItem* cell) {
        if (!cell) return;
        const auto* first = list_->item(cell->row(), 0);
        if (!first) return;
        emit requested(first->data(Qt::UserRole + 1).toBool() ? Action::ReviewConflict : Action::Accept,
                       first->data(Qt::UserRole).toLongLong());
    });
    hide();
}

void DownloadPanel::focusList()
{
    if (list_->rowCount())
        list_->setFocus();
    else
        ignored_->setFocus();
}

bool DownloadPanel::reviewConflict(core::Ledger& ledger, qint64 item)
{
    const auto rows = core::downloadConflicts(ledger.database(), account_);
    const auto row = std::find_if(rows.begin(), rows.end(), [item](const auto& value) { return value.feedItemId == item; });
    if (row == rows.end())
        throw std::invalid_argument("This conflict has changed. Refresh the download list.");

    QDialog dialog(window());
    dialog.setWindowTitle(tr("Review downloaded versions"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* explanation = new QLabel(row->matchedTxn
        ? tr("Current values are shown first. This download is matched to transaction #%1. Use latest releases the match and leaves the ledger transaction in place. Accepting this download afterward can create a duplicate.%2")
            .arg(*row->matchedTxn).arg(row->matchedReconciled ? tr(" The transaction is reconciled, so Use latest is unavailable.") : QString())
        : tr("Current values are shown first. Choose whether to keep them or use the latest provider version."));
    explanation->setWordWrap(true);
    layout->addWidget(explanation);
    auto* versions = new QTableWidget(static_cast<int>(row->versions.size()) + 1, 5);
    versions->setObjectName(QStringLiteral("conflictVersions"));
    versions->setHorizontalHeaderLabels({tr("Received"), tr("Posted"), tr("Amount"), tr("Description"), tr("Source account")});
    versions->verticalHeader()->hide();
    versions->setEditTriggers(QAbstractItemView::NoEditTriggers);
    versions->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    auto set = [&](int at, const QString& received, const std::string& posted, std::int64_t amount,
                   const std::string& description, const std::string& sourceAccountId) {
        versions->setItem(at, 0, new QTableWidgetItem(received));
        versions->setItem(at, 1, new QTableWidgetItem(date(posted)));
        versions->setItem(at, 2, new QTableWidgetItem(text(core::Money::fromCents(amount).toString())));
        auto* name = new QTableWidgetItem(text(description));
        name->setToolTip(text(description).toHtmlEscaped());
        versions->setItem(at, 3, name);
        versions->setItem(at, 4, new QTableWidgetItem(text(sourceAccountId)));
    };
    set(0, tr("Current"), row->posted, row->amount, row->description, row->sourceAccountId);
    std::vector<std::int64_t> ids;
    for (int i = 0; i < static_cast<int>(row->versions.size()); ++i) {
        const auto& v = row->versions[static_cast<std::size_t>(i)];
        ids.push_back(v.id);
        set(i + 1, text(v.received), v.posted, v.amount, v.description, v.externalAccountId);
    }
    layout->addWidget(versions);
    auto* buttons = new QDialogButtonBox;
    auto* keep = buttons->addButton(tr("Keep current"), QDialogButtonBox::ActionRole);
    auto* latest = buttons->addButton(tr("Use latest"), QDialogButtonBox::AcceptRole);
    keep->setObjectName(QStringLiteral("keepCurrentConflict"));
    latest->setObjectName(QStringLiteral("useLatestConflict"));
    buttons->addButton(QDialogButtonBox::Cancel);
    latest->setEnabled(!row->matchedReconciled);
    connect(keep, &QPushButton::clicked, &dialog, [&] { dialog.done(1); });
    connect(latest, &QPushButton::clicked, &dialog, [&] { dialog.done(2); });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(940, 340);
    const int choice = dialog.exec();
    if (choice == 1)
        core::keepCurrentDownload(ledger, item, ids);
    else if (choice == 2)
        core::useLatestDownload(ledger, item, ids);
    else
        return false;
    return true;
}

std::optional<core::AcceptanceDetails> DownloadPanel::editAcceptance(core::Ledger& ledger, qint64 item)
{
    auto details = core::downloadAcceptanceDetails(ledger.database(), item);
    QDialog dialog(window());
    dialog.setWindowTitle(tr("Accept downloaded transaction"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    auto* day = new DateEdit;
    day->setDate(QDate::fromString(text(details.date), Qt::ISODate));
    auto* payee = new QLineEdit(text(details.payee));
    auto* amount = new QLineEdit(text(core::Money::fromCents(details.amount).toString()));
    const auto downloadedAmount = details.amount;
    auto* amountWarning = new QLabel(tr("Changing the amount from the bank download may cause a balance mismatch."));
    amountWarning->setObjectName(QStringLiteral("acceptDownloadAmountWarning"));
    amountWarning->setWordWrap(true);
    auto* memo = new QLineEdit;
    auto* destinationType = new QComboBox;
    destinationType->setObjectName(QStringLiteral("acceptDownloadDestinationType"));
    destinationType->addItem(tr("Category"), QStringLiteral("category"));
    destinationType->addItem(tr("Transfer"), QStringLiteral("transfer"));
    auto* category = new QComboBox;
    category->setObjectName(QStringLiteral("acceptDownloadCategory"));
    category->addItem(tr("No category"), QVariant());
    auto categories = ledger.database().prepare(
        "WITH RECURSIVE path(id,name) AS (SELECT id,name FROM category WHERE parent_id IS NULL "
        "UNION ALL SELECT c.id,p.name||':'||c.name FROM category c JOIN path p ON p.id=c.parent_id) "
        "SELECT id,name FROM path ORDER BY name COLLATE NOCASE");
    while (categories.step())
        category->addItem(text(categories.text(1)), qint64(categories.integer(0)));
    category->setCurrentIndex(details.category ? category->findData(qint64(*details.category)) : 0);
    auto* transfer = new QComboBox;
    transfer->setObjectName(QStringLiteral("acceptDownloadTransferAccount"));
    auto accounts = ledger.database().prepare("SELECT id,name FROM account WHERE id<>?1 AND closed=0 ORDER BY name COLLATE NOCASE,id");
    accounts.bind(1, static_cast<std::int64_t>(account_));
    while (accounts.step())
        transfer->addItem(text(accounts.text(1)), qint64(accounts.integer(0)));
    if (details.transfer) transfer->setCurrentIndex(transfer->findData(qint64(*details.transfer)));
    day->setObjectName(QStringLiteral("acceptDownloadDate"));
    payee->setObjectName(QStringLiteral("acceptDownloadPayee"));
    amount->setObjectName(QStringLiteral("acceptDownloadAmount"));
    memo->setObjectName(QStringLiteral("acceptDownloadMemo"));
    form->addRow(tr("Date"), day);
    form->addRow(tr("Payee"), payee);
    form->addRow(tr("Amount"), amount);
    form->addRow(QString(), amountWarning);
    form->addRow(tr("Memo"), memo);
    form->addRow(tr("Destination"), destinationType);
    form->addRow(tr("Category"), category);
    form->addRow(tr("Transfer to"), transfer);
    auto updateAmountWarning = [amount, amountWarning, downloadedAmount] {
        const auto parsed = core::Money::parse(amount->text().trimmed().toStdString());
        amountWarning->setVisible(parsed && parsed->cents() != downloadedAmount);
    };
    connect(amount, &QLineEdit::textChanged, &dialog, updateAmountWarning);
    updateAmountWarning();
    auto updateDestination = [=] {
        const bool isTransfer = destinationType->currentData().toString() == QStringLiteral("transfer");
        category->setVisible(!isTransfer);
        transfer->setVisible(isTransfer);
        form->labelForField(category)->setVisible(!isTransfer);
        form->labelForField(transfer)->setVisible(isTransfer);
    };
    connect(destinationType, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, updateDestination);
    updateDestination();
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Accept"));
    buttons->button(QDialogButtonBox::Ok)->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    const auto parsed = core::Money::parse(amount->text().trimmed().toStdString());
    if (!day->date().isValid() || payee->text().trimmed().isEmpty() || !parsed) {
        QMessageBox::warning(this, tr("Downloaded transaction"), tr("Enter a valid date, payee and amount."));
        return std::nullopt;
    }
    details.date = day->date().toString(Qt::ISODate).toStdString();
    details.payee = payee->text().trimmed().toStdString();
    details.amount = parsed->cents();
    details.memo = memo->text().trimmed().toStdString();
    if (destinationType->currentData().toString() == QStringLiteral("transfer")) {
        if (transfer->currentIndex() < 0) {
            QMessageBox::warning(this, tr("Downloaded transaction"), tr("Choose an account for the transfer."));
            return std::nullopt;
        }
        details.category.reset();
        details.transfer = transfer->currentData().toLongLong();
    } else {
        details.category = category->currentData().isValid()
            ? std::optional<std::int64_t>(category->currentData().toLongLong()) : std::nullopt;
        details.transfer.reset();
    }
    return details;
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
    const auto* selected = list_->item(i, 0);
    const bool conflict = selected && selected->data(Qt::UserRole + 1).toBool();
    const qint64 id = selected ? selected->data(Qt::UserRole).toLongLong() : 0;
    const auto suggestion = std::find_if(suggestions_.begin(), suggestions_.end(), [id](const auto& s) { return s.feedItemId == id; });
    const bool open = !ignored_->isChecked() && suggestion != suggestions_.end() && !conflict;
    accept_->setEnabled(open);
    reject_->setVisible(open && suggestion->transfer.has_value());
    match_->setEnabled(open && !suggestion->candidates.empty());
    ignore_->setEnabled(open || (ignored_->isChecked() && i >= 0));
    ignore_->setText(ignored_->isChecked() ? tr("Restore") : tr("Ignore"));
    all_->setEnabled(!ignored_->isChecked() && std::any_of(suggestions_.begin(), suggestions_.end(),
        [](const auto& s) { return s.transfer || s.outcome == core::MatchOutcome::Suggested; }));
    review_->setEnabled(conflict);
    finish_->setEnabled(list_->rowCount() > 0 || ignored_->isEnabled());
}

void DownloadPanel::updateFilter()
{
    const QString needle = filter_->text().trimmed();
    for (int row = 0; row < list_->rowCount(); ++row) {
        bool match = needle.isEmpty();
        for (int column = 0; !match && column < list_->columnCount(); ++column) {
            const auto* cell = list_->item(row, column);
            match = cell && cell->text().contains(needle, Qt::CaseInsensitive);
        }
        list_->setRowHidden(row, !match);
    }
    const int current = list_->currentRow();
    if (current >= 0 && list_->isRowHidden(current)) {
        int firstVisible = -1;
        for (int row = 0; row < list_->rowCount(); ++row)
            if (!list_->isRowHidden(row)) {
                firstVisible = row;
                break;
            }
        if (firstVisible >= 0)
            list_->setCurrentCell(firstVisible, 0);
        else
            list_->setCurrentCell(-1, 0);
    }
}

void DownloadPanel::reload(core::Database& db, qint64 account)
{
    const QSignalBlocker block(list_);
    const int sortColumn = list_->horizontalHeader()->sortIndicatorSection();
    const auto sortOrder = list_->horizontalHeader()->sortIndicatorOrder();
    list_->setSortingEnabled(false);
    const QSignalBlocker toggle(ignored_);
    const int previous = account == account_ ? list_->currentRow() : 0;
    const auto* selected = list_->item(previous, 0);
    const auto selectedId = account == account_ && selected ? selected->data(Qt::UserRole) : QVariant();
    if (account != account_)
        ignored_->setChecked(false);
    account_ = account;
    struct Row { qint64 id; QString day, iso, raw, amount; bool ignored; };
    std::vector<Row> rows;
    int hidden = 0;
    for (const auto& item : core::downloadedItems(db, account)) {
        rows.push_back({item.id, date(item.posted), text(item.posted), text(item.description),
                        text(core::Money::fromCents(item.amount).toString()), item.ignored});
        if (rows.back().ignored)
            ++hidden;
    }
    const auto conflicts = core::downloadConflicts(db, account);
    const std::size_t unresolvedCount = rows.size() - static_cast<std::size_t>(hidden) + conflicts.size();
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
        auto* day = new DateItem(row.day);
        day->setData(Qt::UserRole, row.id);
        day->setData(Qt::UserRole + 2, row.iso);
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
        for (const auto& conflict : conflicts) {
            list_->insertRow(i);
            const auto& latest = conflict.versions.back();
            auto* day = new DateItem(date(latest.posted));
            day->setData(Qt::UserRole, qint64(conflict.feedItemId));
            day->setData(Qt::UserRole + 1, true);
            day->setData(Qt::UserRole + 2, text(latest.posted));
            list_->setItem(i, 0, day);
            auto* name = new QTableWidgetItem(text(latest.description));
            name->setToolTip(tr("Latest: %1\nCurrent: %2")
                .arg(text(latest.description).toHtmlEscaped(), text(conflict.description).toHtmlEscaped()));
            list_->setItem(i, 1, name);
            list_->setItem(i, 2, new QTableWidgetItem(text(core::Money::fromCents(latest.amount).toString())));
            const auto detail = conflict.matchedTxn
                ? tr("Needs review · Matched to transaction #%1%2 · %3 version(s)")
                    .arg(*conflict.matchedTxn).arg(conflict.matchedReconciled ? tr(" · reconciled") : QString())
                    .arg(conflict.versions.size())
                : tr("Needs review · Current: %1 · %2 provider version(s)").arg(text(conflict.description), QString::number(conflict.versions.size()));
            auto* review = new QTableWidgetItem(detail);
            review->setToolTip(detail.toHtmlEscaped().prepend(QStringLiteral("<qt>")).append(QStringLiteral("</qt>")));
            list_->setItem(i++, 3, review);
        }
    }
    list_->setSortingEnabled(true);
    list_->sortItems(sortColumn, sortOrder);
    if (i) {
        int selectedRow = -1;
        if (selectedId.isValid())
            for (int row = 0; row < list_->rowCount(); ++row)
                if (list_->item(row, 0) && list_->item(row, 0)->data(Qt::UserRole) == selectedId) {
                    selectedRow = row;
                    break;
                }
        list_->setCurrentCell(selectedRow >= 0 ? selectedRow : std::clamp(previous, 0, i - 1), 0);
    }
    title_->setText(tr("<b>Downloaded (%1)</b>").arg(unresolvedCount));
    updateFilter();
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

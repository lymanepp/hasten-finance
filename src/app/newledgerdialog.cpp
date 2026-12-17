// SPDX-License-Identifier: GPL-3.0-or-later
#include "newledgerdialog.h"

#include "core/import_file.h"
#include "core/validate.h"

#include <QButtonGroup>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QStandardPaths>
#include <QThread>
#include <QVBoxLayout>

#include <memory>

namespace {
QString text(const std::string& value) { return QString::fromStdString(value); }

struct Paths {
    std::filesystem::path source, output, balances, portfolio;
};
} // namespace

// Only the worker touches the SQLite connection. The GUI reads the result
// after the thread finishes, and owns the decision to publish or discard it.
class ImportWorker final : public QThread {
    Q_OBJECT
public:
    explicit ImportWorker(Paths paths) : paths_(std::move(paths)) {}
    std::unique_ptr<core::StagedFile> staged;
    QString error;
    bool hasItems = false;
    QStringList lines;
    bool valid = true;
    bool differences = false;

signals:
    void progress(const QString& message);

private:
    Paths paths_;

    void check(const core::validate::Check& result, bool external = false)
    {
        if (!result.passed) {
            if (external)
                differences = true;
            else
                valid = false;
        }
        lines << QString{} << (result.passed ? tr("Passed — %1") : tr("Failed — %1")).arg(text(result.name));
        for (const auto& summary : result.summary)
            lines << text(summary);
        for (const auto& detail : result.details)
            lines << text(detail);
    }

    void run() override
    {
        try {
            namespace validate = core::validate;
            if (std::filesystem::exists(paths_.output))
                throw std::runtime_error("That file already exists. Choose a new ledger name.");
            emit progress(tr("Reading the Quicken export…"));
            const auto bytes = core::readBytes(paths_.source);
            const auto file = core::qif::parse(bytes);
            if (isInterruptionRequested())
                return;
            emit progress(tr("Building the new ledger and pairing transfers…"));
            staged = std::make_unique<core::StagedFile>(paths_.output);
            const auto result = core::writeImport(*staged, file, paths_.source, bytes);
            lines << tr("%1 accounts   •   %2 transactions   •   %3 transfer pairs")
                         .arg(result.accounts).arg(result.transactions).arg(result.transferPairs);
            if (isInterruptionRequested())
                return;
            emit progress(tr("Checking the source, transactions and ledger rules…"));
            core::Database db(core::utf8Path(staged->path()), core::Database::Mode::Inspect);
            core::Ledger ledger(db);
            check(validate::sourceIdentity(db, bytes));
            check(validate::everyRecord(db, file));
            check(validate::rulesHold(ledger));
            if (isInterruptionRequested())
                return;
            emit progress(tr("Comparing reports and collecting review items…"));
            if (!paths_.balances.empty())
                check(validate::balancesMatch(db, validate::readBalanceReport(core::readBytes(paths_.balances))), true);
            else
                lines << QString{} << tr("Account balances not compared — no CSV supplied.");
            if (!paths_.portfolio.empty())
                check(validate::holdingsMatch(db, validate::readPortfolioReport(core::readBytes(paths_.portfolio))), true);
            else
                lines << tr("Portfolio shares and cash not compared — no report supplied.");

            lines << QString{} << tr("Items for review");
            hasItems = !result.review.empty();
            if (!hasItems)
                lines << tr("None");
            for (const auto& [kind, count] : result.review)
                lines << tr("%1  ×  %2").arg(count).arg(text(kind).replace(u'_', u' '));
            auto items = db.prepare(
                "SELECT r.kind, a.name, t.date, t.payee, r.detail FROM review r "
                "LEFT JOIN txn t ON t.id=r.txn_id LEFT JOIN account a ON a.id=t.account_id "
                "WHERE r.resolved=0 ORDER BY r.kind, r.id");
            while (items.step()) {
                if (isInterruptionRequested())
                    return;
                QStringList columns;
                for (int i = 0; i < 5; ++i) {
                    const auto value = items.text(i);
                    if (!value.empty())
                        columns << text(value);
                }
                lines << columns.join(QStringLiteral("  •  "));
            }
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
    }
};

QString NewLedgerDialog::defaultFolder()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(QStringLiteral("Hasten"));
}

NewLedgerDialog::NewLedgerDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("New Ledger"));
    resize(680, 300);
    auto* layout = new QVBoxLayout(this);
    inputs_ = new QWidget(this);
    auto* inputs = new QVBoxLayout(inputs_);
    inputs->setContentsMargins(0, 0, 0, 0);

    auto* where = new QFormLayout;
    name_ = new QLineEdit;
    name_->setObjectName(QStringLiteral("ledgerName"));
    name_->setPlaceholderText(tr("For example, Personal"));
    auto* nameLabel = new QLabel(tr("&Name"));
    nameLabel->setBuddy(name_);
    where->addRow(nameLabel, name_);
    folder_ = new QLineEdit(QDir::toNativeSeparators(defaultFolder()));
    folder_->setObjectName(QStringLiteral("ledgerFolder"));
    auto* folderRow = new QHBoxLayout;
    auto* browseFolder = new QPushButton(tr("Browse…"));
    browseFolder->setAutoDefault(false);
    folderRow->addWidget(folder_);
    folderRow->addWidget(browseFolder);
    auto* folderLabel = new QLabel(tr("&Folder"));
    folderLabel->setBuddy(folder_);
    where->addRow(folderLabel, folderRow);
    connect(browseFolder, &QPushButton::clicked, this, [this] {
        const auto chosen = QFileDialog::getExistingDirectory(this, tr("Choose a folder"), folder_->text());
        if (!chosen.isEmpty())
            folder_->setText(QDir::toNativeSeparators(chosen));
    });
    inputs->addLayout(where);

    inputs->addWidget(new QLabel(tr("Start with")));
    empty_ = new QRadioButton(tr("An &empty ledger"));
    empty_->setObjectName(QStringLiteral("startEmpty"));
    quicken_ = new QRadioButton(tr("My &Quicken data, from a QIF export"));
    quicken_->setObjectName(QStringLiteral("startQuicken"));
    auto* start = new QButtonGroup(this);
    start->addButton(empty_);
    start->addButton(quicken_);
    empty_->setChecked(true);
    inputs->addWidget(empty_);
    inputs->addWidget(quicken_);

    quickenInputs_ = new QWidget;
    auto* form = new QFormLayout(quickenInputs_);
    form->setContentsMargins(24, 0, 0, 0);
    source_ = field(form, tr("&QIF export"), QStringLiteral("qifSource"), tr("Quicken files (*.qif *.QIF)"));
    auto* reports = new QLabel(tr("Optional: Quicken reports from the same day, to compare balances and holdings"));
    reports->setWordWrap(true);
    form->addRow(reports);
    balances_ = field(form, tr("&Account Balances"), QStringLiteral("balanceReport"), tr("CSV files (*.csv *.CSV)"));
    portfolio_ = field(form, tr("&Portfolio Value"), QStringLiteral("portfolioReport"),
                       tr("Tab-separated text (*.txt *.tsv *.TXT *.TSV)"));
    inputs->addWidget(quickenInputs_);
    inputs->addStretch();
    layout->addWidget(inputs_);

    status_ = new QLabel;
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setObjectName(QStringLiteral("importStatus"));
    layout->addWidget(status_);
    progress_ = new QProgressBar;
    progress_->setRange(0, 0);
    layout->addWidget(progress_);
    details_ = new QPlainTextEdit;
    details_->setReadOnly(true);
    details_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    layout->addWidget(details_, 1);
    auto* buttons = new QDialogButtonBox;
    run_ = buttons->addButton(tr("&Create"), QDialogButtonBox::ActionRole);
    run_->setObjectName(QStringLiteral("runImport"));
    back_ = buttons->addButton(tr("&Back"), QDialogButtonBox::ResetRole);
    back_->setObjectName(QStringLiteral("backImport"));
    save_ = buttons->addButton(tr("&Save and open"), QDialogButtonBox::AcceptRole);
    save_->setObjectName(QStringLiteral("saveImport"));
    cancel_ = buttons->addButton(QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(quicken_, &QRadioButton::toggled, this, [this](bool on) {
        quickenInputs_->setVisible(on);
        run_->setText(on ? tr("&Import") : tr("&Create"));
    });
    connect(run_, &QPushButton::clicked, this, &NewLedgerDialog::start);
    connect(back_, &QPushButton::clicked, this, &NewLedgerDialog::reset);
    connect(save_, &QPushButton::clicked, this, &NewLedgerDialog::save);
    connect(cancel_, &QPushButton::clicked, this, &NewLedgerDialog::reject);
    quickenInputs_->hide();
    reset();
    name_->setFocus();
}

QLineEdit* NewLedgerDialog::field(QFormLayout* form, const QString& title, const QString& name, const QString& filter)
{
    auto* row = new QHBoxLayout;
    auto* edit = new QLineEdit;
    edit->setObjectName(name);
    auto* browse = new QPushButton(tr("Browse…"));
    browse->setAutoDefault(false);
    row->addWidget(edit);
    row->addWidget(browse);
    auto* label = new QLabel(title);
    label->setBuddy(edit);
    form->addRow(label, row);
    connect(browse, &QPushButton::clicked, this, [this, edit, filter] {
        const auto path = QFileDialog::getOpenFileName(this, tr("Select a file"), edit->text(),
                                                       filter + tr(";;All files (*)"));
        if (path.isEmpty())
            return;
        edit->setText(QDir::toNativeSeparators(path));
        if (edit == source_ && name_->text().trimmed().isEmpty())
            name_->setText(QFileInfo(path).completeBaseName());
    });
    return edit;
}

NewLedgerDialog::~NewLedgerDialog()
{
    if (worker_) {
        worker_->requestInterruption();
        worker_->wait();
        delete worker_;
    }
}

QString NewLedgerDialog::destination() const
{
    auto name = name_->text().trimmed();
    if (name.endsWith(QStringLiteral(".hasten"), Qt::CaseInsensitive))
        name.chop(7);
    if (name.isEmpty())
        return {};
    return QDir(QDir::fromNativeSeparators(folder_->text().trimmed())).absoluteFilePath(name + QStringLiteral(".hasten"));
}

void NewLedgerDialog::reset()
{
    delete worker_;
    worker_ = nullptr;
    inputs_->show();
    status_->clear();
    status_->hide();
    details_->clear();
    details_->hide();
    progress_->hide();
    back_->hide();
    save_->hide();
    run_->show();
    run_->setDefault(true);
}

void NewLedgerDialog::start()
{
    if (worker_)
        return;
    status_->show();
    auto name = name_->text().trimmed();
    if (name.endsWith(QStringLiteral(".hasten"), Qt::CaseInsensitive))
        name.chop(7);
    if (name.isEmpty() || name.contains(u'/') || name.contains(u'\\') || name.startsWith(u'.')) {
        status_->setText(tr("Give the ledger a name, without slashes or a leading dot."));
        name_->setFocus();
        return;
    }
    const auto folder = QDir::fromNativeSeparators(folder_->text().trimmed());
    if (folder.isEmpty() || !QDir().mkpath(folder)) {
        status_->setText(tr("That folder can't be created. Choose another."));
        folder_->setFocus();
        return;
    }
    if (empty_->isChecked()) {
        try {
            core::createLedger(QFileInfo(destination()).filesystemAbsoluteFilePath());
            accept();
        } catch (const std::exception& e) {
            status_->setText(QString::fromUtf8(e.what()));
        }
        return;
    }
    if (source_->text().trimmed().isEmpty()) {
        status_->setText(tr("Choose the QIF export to import."));
        source_->setFocus();
        return;
    }
    const auto path = [](const QString& text) {
        const auto value = QDir::fromNativeSeparators(text.trimmed());
        return value.isEmpty() ? std::filesystem::path{} : QFileInfo(value).filesystemAbsoluteFilePath();
    };
    worker_ = new ImportWorker({path(source_->text()), path(destination()), path(balances_->text()),
                                path(portfolio_->text())});
    inputs_->hide();
    run_->hide();
    progress_->show();
    status_->setText(tr("Preparing the import…"));
    connect(worker_, &ImportWorker::progress, this, [this](const QString& message) {
        if (!stopping_)
            status_->setText(message);
    });
    connect(worker_, &QThread::finished, this, &NewLedgerDialog::showResults);
    worker_->start();
}

void NewLedgerDialog::reject()
{
    if (worker_ && !progress_->isHidden()) {
        stopping_ = true;
        worker_->requestInterruption();
        status_->setText(tr("Cancelling after the current step…"));
        cancel_->setEnabled(false);
        return;
    }
    QDialog::reject();
}

void NewLedgerDialog::showResults()
{
    worker_->wait();
    progress_->hide();
    if (stopping_) {
        QDialog::reject();
        return;
    }
    if (!worker_->error.isEmpty()) {
        const QString message = worker_->error;
        reset();
        status_->setText(message);
        status_->show();
        return;
    }
    resize(width(), qMax(height(), 500));
    back_->show();
    details_->setPlainText(worker_->lines.join(u'\n'));
    details_->show();
    if (!worker_->valid) {
        status_->setText(tr("The imported data failed verification. Nothing was saved."));
    } else {
        if (worker_->differences)
            status_->setText(tr("Quicken report differences found. Review them before saving."));
        else if (worker_->hasItems)
            status_->setText(tr("Ledger checks passed. Review the flagged items before saving."));
        else
            status_->setText(tr("Ledger checks passed. Review the results before saving."));
        save_->setText(worker_->differences ? tr("&Save despite differences and open") : tr("&Save and open"));
        save_->show();
    }
    details_->setFocus();
}

void NewLedgerDialog::save()
{
    if (!worker_ || save_->isHidden())
        return;
    try {
        worker_->staged->publishNewDatabase();
        accept();
    } catch (const std::exception& e) {
        status_->setText(QString::fromUtf8(e.what()));
    }
}

#include "newledgerdialog.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
#include "reconciledialog.h"
#include "dateedit.h"
#include "core/money.h"

#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
QString money(std::int64_t cents)
{
    return QString::fromStdString(core::Money::fromCents(cents).toString());
}
std::string iso(const DateEdit* date)
{
    return date->date().toString(Qt::ISODate).toStdString();
}
}

ReconcileDialog::ReconcileDialog(core::Ledger& ledger, qint64 account, QWidget* parent,
                                 std::function<bool()> settle, std::function<void(qint64)> edit,
                                 std::function<void()> recorded)
    : QDialog(parent), ledger_(ledger), account_(account), settle_(std::move(settle)),
      edit_(std::move(edit)), recorded_(std::move(recorded)),
      statement_(core::openReconcile(ledger.database(), account))
{
    setObjectName(QStringLiteral("reconcileDialog"));
    setWindowTitle(tr("Reconcile"));
    resize(680, 540);
    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    date_ = new DateEdit(this);
    date_->setObjectName(QStringLiteral("statementDate"));
    date_->setDate(QDate::fromString(QString::fromStdString(statement_.date), Qt::ISODate));
    ending_ = new QLineEdit(this);
    ending_->setObjectName(QStringLiteral("statementEnding"));
    opening_ = new QLabel;
    offer_ = new QPushButton;
    offer_->setObjectName(QStringLiteral("statementBankOffer"));
    offer_->setAutoDefault(false);
    form->addRow(tr("Statement &date"), date_);
    form->addRow(tr("&Ending balance"), ending_);
    form->addRow(QString(), offer_);
    form->addRow(tr("Opening balance"), opening_);
    layout->addLayout(form);
    list_ = new QTreeWidget;
    list_->setObjectName(QStringLiteral("reconcileCandidates"));
    list_->setHeaderLabels({tr("Date"),tr("Payee"),tr("Amount")});
    list_->header()->setSectionResizeMode(1,QHeaderView::Stretch);
    list_->setUniformRowHeights(true);
    layout->addWidget(list_,1);
    editButton_ = new QPushButton(tr("Edit in &register"));
    editButton_->setObjectName(QStringLiteral("reconcileEdit"));
    editButton_->setAutoDefault(false);
    layout->addWidget(editButton_);
    auto* totalsForm = new QFormLayout;
    total_ = new QLabel;
    difference_ = new QLabel;
    difference_->setObjectName(QStringLiteral("reconcileDifference"));
    totalsForm->addRow(tr("Cleared balance"),total_);
    totalsForm->addRow(tr("Difference"),difference_);
    layout->addLayout(totalsForm);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    finish_ = buttons->addButton(tr("&Finish"),QDialogButtonBox::AcceptRole);
    finish_->setObjectName(QStringLiteral("reconcileFinish"));
    later_ = buttons->addButton(tr("Finish &Later"),QDialogButtonBox::ActionRole);
    later_->setObjectName(QStringLiteral("reconcileLater"));
    adjust_ = buttons->addButton(tr("Finish with &adjustment"),QDialogButtonBox::ActionRole);
    finish_->setDefault(true);
    later_->setAutoDefault(false);
    adjust_->setAutoDefault(false);
    layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
    connect(finish_,&QPushButton::clicked,this,[this]{complete(false,false);});
    connect(later_,&QPushButton::clicked,this,[this]{complete(true,false);});
    connect(adjust_,&QPushButton::clicked,this,[this]{complete(false,true);});
    connect(date_,&QLineEdit::textChanged,this,[this]{
        if (iso(date_) != displayedDate_) populate();
        else totals();
    });
    connect(ending_,&QLineEdit::textChanged,this,[this]{totals();});
    connect(offer_,&QPushButton::clicked,this,[this]{
        if (offered_) ending_->setText(money(*offered_));
    });
    connect(list_,&QTreeWidget::itemChanged,this,[this](QTreeWidgetItem* item,int column){
        if (column != 0) return;
        const auto id = item->data(0,Qt::UserRole).toLongLong();
        if (!id) return;
        if (item->checkState(0)==Qt::Checked) checked_.insert(id);
        else checked_.erase(id);
        totals();
    });
    connect(list_,&QTreeWidget::currentItemChanged,this,[this](QTreeWidgetItem* item){
        editButton_->setEnabled(item && item->data(0,Qt::UserRole).toLongLong());
    });
    connect(editButton_,&QPushButton::clicked,this,[this]{
        if (auto* item=list_->currentItem()) {
            edit_(item->data(0,Qt::UserRole).toLongLong());
            parentWidget()->raise();
            parentWidget()->activateWindow();
        }
    });
    for (const auto& candidate:statement_.candidates)
        if (candidate.cleared) checked_.insert(candidate.id);
    populate();
    ready_=true;
    date_->setFocus();
}

ReconcileDialog::~ReconcileDialog()
{
    // Give the focused editor its focus-out event while the dialog's members
    // and children are still alive. QDialog's base destructor hides the window.
    ready_ = false;
    hide();
}

bool ReconcileDialog::event(QEvent* event)
{
    if (ready_ && event->type()==QEvent::WindowActivate) {
        try { refresh(); }
        catch (const std::exception& error) {
            QMessageBox::warning(this,tr("Reconcile"),QString::fromUtf8(error.what()));
        }
    }
    return QDialog::event(event);
}

void ReconcileDialog::refresh()
{
    auto updated = core::openReconcile(ledger_.database(),account_);
    if (updated.opening == statement_.opening && updated.candidates == statement_.candidates) {
        updateOffer();
        totals();
        return;
    }
    std::set<std::int64_t> previous, kept;
    for (const auto& row:statement_.candidates) previous.insert(row.id);
    for (const auto& row:updated.candidates)
        if (checked_.contains(row.id) || (!previous.contains(row.id) && row.cleared))
            kept.insert(row.id);
    checked_=std::move(kept);
    statement_=std::move(updated);
    populate();
}

void ReconcileDialog::populate()
{
    const QSignalBlocker block(list_);
    const auto selected = list_->currentItem() ? list_->currentItem()->data(0,Qt::UserRole).toLongLong() : 0;
    list_->clear();
    QTreeWidgetItem* after = nullptr;
    QTreeWidgetItem* selectedItem = nullptr;
    QList<QTreeWidgetItem*> items, laterItems;
    const auto day = iso(date_);
    displayedDate_ = day;
    const auto format = DateEdit::format();
    for (const auto& row : statement_.candidates) {
        if (!day.empty() && row.date > day && !after) {
            after = new QTreeWidgetItem({tr("After statement date")});
            after->setFlags(Qt::ItemIsEnabled);
            items.append(after);
        }
        auto* item = new QTreeWidgetItem;
        item->setText(0, QDate::fromString(QString::fromStdString(row.date), Qt::ISODate).toString(format));
        item->setText(1, QString::fromStdString(row.payee));
        item->setText(2, money(row.amount));
        item->setTextAlignment(2, Qt::AlignRight);
        item->setData(0, Qt::UserRole, QVariant::fromValue<qlonglong>(row.id));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(0, checked_.contains(row.id) ? Qt::Checked : Qt::Unchecked);
        (after ? laterItems : items).append(item);
        if (row.id == selected)
            selectedItem = item;
    }
    if (after)
        after->addChildren(laterItems);
    list_->addTopLevelItems(items);
    if (selectedItem)
        list_->setCurrentItem(selectedItem);
    list_->expandAll();
    if (!list_->currentItem() && !statement_.candidates.empty())
        list_->setCurrentItem(list_->topLevelItem(0)==after ? after->child(0):list_->topLevelItem(0));
    editButton_->setEnabled(list_->currentItem()!=nullptr);
    opening_->setText(money(statement_.opening));
    updateOffer();
    totals();
}

void ReconcileDialog::updateOffer()
{
    offered_=core::offeredBalance(ledger_.database(),account_,iso(date_));
    offer_->setVisible(offered_.has_value());
    if (offered_) offer_->setText(tr("Use bank balance %1").arg(money(*offered_)));
}

void ReconcileDialog::totals()
{
    finish_->setEnabled(false);
    adjust_->setEnabled(false);
    try {
        auto total=core::Money::fromCents(statement_.opening);
        for (const auto& row:statement_.candidates)
            if (checked_.contains(row.id)) total+=core::Money::fromCents(row.amount);
        total_->setText(QString::fromStdString(total.toString()));
        auto ending=core::Money::parse(ending_->text().toStdString());
        if (ending && date_->date().isValid()) {
            const auto difference=*ending-total;
            difference_->setText(QString::fromStdString(difference.toString()));
            finish_->setEnabled(difference.cents()==0);
            adjust_->setEnabled(difference.cents()!=0);
        } else difference_->clear();
    } catch (const std::overflow_error&) {
        difference_->setText(tr("Amount out of range"));
    }
}

void ReconcileDialog::complete(bool later,bool adjust)
{
    try {
        if (!settle_()) return;
        const auto priorDifference = difference_->text();
        const auto priorChecks = checked_;
        refresh();
        if (priorChecks != checked_ || (!later && priorDifference != difference_->text())) {
            QMessageBox::information(this,tr("Reconcile"),tr("The statement has changed. Review the updated checks and totals."));
            return;
        }
        if (!later) {
            if (!(adjust?adjust_:finish_)->isEnabled()) return;
            const auto confirmed = adjust ? core::Money::parse(difference_->text().toStdString()) : std::nullopt;
            if (adjust && QMessageBox::question(this,tr("Balance Adjustment"),
                    tr("Add a reconciled Balance Adjustment of %1?").arg(difference_->text()),
                    QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
            if (priorChecks != checked_ || priorDifference != difference_->text()) {
                QMessageBox::information(this,tr("Reconcile"),tr("The statement has changed. Review the updated checks and totals."));
                return;
            }
            core::finish(ledger_,account_,iso(date_),core::Money::parse(ending_->text().toStdString())->cents(),checked_,adjust,confirmed ? std::optional(confirmed->cents()) : std::nullopt);
        } else core::finishLater(ledger_,account_,checked_);
        try {
            recorded_();
        } catch (const std::exception& error) {
            QMessageBox::warning(this,tr("Reconcile"),
                tr("The reconciliation was saved, but the register could not refresh: %1").arg(QString::fromUtf8(error.what())));
        }
        accept();
    } catch (const std::exception& error) {
        QMessageBox::warning(this,tr("Reconcile"),QString::fromUtf8(error.what()));
    }
}

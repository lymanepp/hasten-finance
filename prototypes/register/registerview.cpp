// SPDX-License-Identifier: GPL-3.0-or-later
#include "registerview.h"

#include "registerdelegate.h"
#include "registermodel.h"

#include <QHeaderView>
#include <QKeyEvent>

using namespace Qt::StringLiterals;

RegisterView::RegisterView(QWidget* parent)
    : QTableView(parent)
{
    setShowGrid(false);
    setWordWrap(false);
    setSelectionBehavior(SelectRows);
    setSelectionMode(SingleSelection);
    setVerticalScrollMode(ScrollPerPixel);
    setHorizontalScrollMode(ScrollPerPixel);
    setEditTriggers(DoubleClicked | EditKeyPressed | AnyKeyPressed);
    setTabKeyNavigation(true);
    setFrameShape(QFrame::NoFrame);
    verticalHeader()->hide();
    verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    horizontalHeader()->setHighlightSections(false);
    horizontalHeader()->setSectionsMovable(false);
    styleHeader();
}

// Header text lines up with the cell text below it.
void RegisterView::styleHeader()
{
    horizontalHeader()->setStyleSheet(
        u"QHeaderView::section { background: palette(window); color: palette(window-text); font-weight: 600;"
        " border: none; border-bottom: 1px solid palette(mid); padding: 6px %1px; }"_s
            .arg(kCellPadding));
}

void RegisterView::setModel(QAbstractItemModel* model)
{
    QTableView::setModel(model);
    QHeaderView* header = horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setSectionResizeMode(RegisterModel::Payee, QHeaderView::Stretch);
    header->setSectionResizeMode(RegisterModel::Memo, QHeaderView::Stretch);
    header->setSectionResizeMode(RegisterModel::Cleared, QHeaderView::Fixed);
    updateSizes();
}

void RegisterView::updateSizes()
{
    const QFontMetrics fm = fontMetrics();
    verticalHeader()->setDefaultSectionSize(fm.height() + 14);
    if (!model())
        return;
    const int pad = 2 * kCellPadding + 8;
    const auto width = [&](const QString& sample) { return fm.horizontalAdvance(sample) + pad; };
    setColumnWidth(RegisterModel::Date, width(u"00/00/0000"_s) + 20);
    setColumnWidth(RegisterModel::Num, width(u"00000"_s));
    setColumnWidth(RegisterModel::Category, width(u"Utilities:Electric and more"_s));
    setColumnWidth(RegisterModel::Cleared, width(u"Clr"_s));
    for (int column : {RegisterModel::Payment, RegisterModel::Deposit, RegisterModel::Balance})
        setColumnWidth(column, width(u"-000,000.00"_s));
}

void RegisterView::changeEvent(QEvent* event)
{
    QTableView::changeEvent(event);
    if (event->type() == QEvent::FontChange)
        updateSizes();
    if (event->type() == QEvent::PaletteChange)
        styleHeader();
}

bool RegisterView::opensSplits(const QModelIndex& index) const
{
    const int column = index.column();
    return index.isValid() && index.data(RegisterModel::SplitCountRole).toInt() > 1
        && (column == RegisterModel::Category || column == RegisterModel::Payment
            || column == RegisterModel::Deposit);
}

void RegisterView::keyPressEvent(QKeyEvent* event)
{
    if (state() != EditingState) {
        const QModelIndex current = currentIndex();
        const int key = event->key();
        if ((key == Qt::Key_Return || key == Qt::Key_Enter) && event->modifiers() == Qt::NoModifier) {
            if (opensSplits(current))
                emit splitsRequested();
            else if (current.flags() & Qt::ItemIsEditable)
                QTableView::edit(current);
            return;
        }
        if (key == Qt::Key_Space && current.column() == RegisterModel::Cleared) {
            emit clearedToggleRequested();
            return;
        }
    }
    QTableView::keyPressEvent(event);
}

bool RegisterView::edit(const QModelIndex& index, EditTrigger trigger, QEvent* event)
{
    if (trigger == DoubleClicked) {
        if (opensSplits(index)) {
            emit splitsRequested();
            return false;
        }
        if (index.column() == RegisterModel::Cleared) {
            emit clearedToggleRequested();
            return false;
        }
    }
    return QTableView::edit(index, trigger, event);
}

void RegisterView::closeEditor(QWidget* editor, QAbstractItemDelegate::EndEditHint hint)
{
    QTableView::closeEditor(editor, hint);
    // Enter saves the cell and moves down, like a spreadsheet.
    if (hint == QAbstractItemDelegate::SubmitModelCache) {
        const QModelIndex next = currentIndex().siblingAtRow(currentIndex().row() + 1);
        if (next.isValid())
            setCurrentIndex(next);
    }
}

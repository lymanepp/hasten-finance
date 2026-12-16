// SPDX-License-Identifier: GPL-3.0-or-later
#include "registerdelegate.h"

#include "registermodel.h"
#include "theme.h"

#include <QCompleter>
#include <QDateEdit>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPainter>

RegisterDelegate::RegisterDelegate(RegisterModel* model, QObject* parent)
    : QStyledItemDelegate(parent), model_(model)
{
}

void RegisterDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                             const QModelIndex& index) const
{
    const theme::Colors& c = theme::colors();
    const int column = index.column();
    const QRect rect = option.rect;

    painter->save();
    const bool selected = option.state & QStyle::State_Selected;
    painter->fillRect(rect, selected ? c.selection : (index.row() % 2 ? c.band : c.base));
    painter->setPen(c.grid);
    painter->drawLine(rect.bottomLeft(), rect.bottomRight());

    QColor color = c.text;
    if (column == RegisterModel::Balance && index.data(RegisterModel::CentsRole).toLongLong() < 0)
        color = c.negative;
    else if (column == RegisterModel::Category && index.data(RegisterModel::SplitCountRole).toInt() > 1)
        color = c.accent;
    else if (column == RegisterModel::Cleared || column == RegisterModel::Num)
        color = c.dim;

    QFont font = option.font;
    if (column >= RegisterModel::Payment || column == RegisterModel::Date)
        font.setFeature(QFont::Tag("tnum"), 1); // Digits of equal width line up.
    painter->setFont(font);
    painter->setPen(color);

    const QRect textRect = rect.adjusted(kCellPadding, 0, -kCellPadding, 0);
    const auto alignment = index.data(Qt::TextAlignmentRole).value<Qt::Alignment>();
    const QString text = QFontMetrics(font).elidedText(index.data().toString(), Qt::ElideRight,
                                                       textRect.width());
    painter->drawText(textRect, static_cast<int>(alignment), text);

    if (option.state & QStyle::State_HasFocus) {
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(c.accent, 1.5));
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(QRectF(rect).adjusted(1, 1, -1.5, -1.5), 3, 3);
    }
    painter->restore();
}

QWidget* RegisterDelegate::createEditor(QWidget* parent, const QStyleOptionViewItem&,
                                        const QModelIndex& index) const
{
    switch (index.column()) {
    case RegisterModel::Date: {
        auto* edit = new QDateEdit(parent);
        edit->setDisplayFormat(RegisterModel::dateFormat());
        edit->setCalendarPopup(true);
        edit->setFrame(false);
        return edit;
    }
    case RegisterModel::Num:
    case RegisterModel::Memo:
    case RegisterModel::Payee:
    case RegisterModel::Category:
    case RegisterModel::Payment:
    case RegisterModel::Deposit: {
        auto* edit = new QLineEdit(parent);
        edit->setFrame(false);
        const int column = index.column();
        if (column == RegisterModel::Payment || column == RegisterModel::Deposit)
            edit->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (column == RegisterModel::Payee || column == RegisterModel::Category) {
            auto* completer = new QCompleter(
                column == RegisterModel::Payee ? model_->payees() : model_->categories(), edit);
            completer->setCaseSensitivity(Qt::CaseInsensitive);
            completer->setCompletionMode(QCompleter::InlineCompletion);
            edit->setCompleter(completer);
        }
        return edit;
    }
    }
    return nullptr;
}

void RegisterDelegate::setEditorData(QWidget* editor, const QModelIndex& index) const
{
    const QVariant value = index.data(Qt::EditRole);
    if (auto* dateEdit = qobject_cast<QDateEdit*>(editor))
        dateEdit->setDate(value.toDate());
    else if (auto* lineEdit = qobject_cast<QLineEdit*>(editor))
        lineEdit->setText(value.toString());
}

void RegisterDelegate::setModelData(QWidget* editor, QAbstractItemModel* model,
                                    const QModelIndex& index) const
{
    if (auto* dateEdit = qobject_cast<QDateEdit*>(editor))
        model->setData(index, dateEdit->date());
    else if (auto* lineEdit = qobject_cast<QLineEdit*>(editor))
        model->setData(index, lineEdit->text());
}

void RegisterDelegate::updateEditorGeometry(QWidget* editor, const QStyleOptionViewItem& option,
                                            const QModelIndex&) const
{
    editor->setGeometry(option.rect.adjusted(2, 2, -2, -2));
}

bool RegisterDelegate::eventFilter(QObject* object, QEvent* event)
{
    // + and - move a date one day, as in most finance programs.
    if (event->type() == QEvent::KeyPress) {
        if (auto* dateEdit = qobject_cast<QDateEdit*>(object)) {
            const int key = static_cast<QKeyEvent*>(event)->key();
            if (key == Qt::Key_Plus || key == Qt::Key_Equal || key == Qt::Key_Minus) {
                dateEdit->setDate(dateEdit->date().addDays(key == Qt::Key_Minus ? -1 : 1));
                return true;
            }
        }
    }
    return QStyledItemDelegate::eventFilter(object, event);
}

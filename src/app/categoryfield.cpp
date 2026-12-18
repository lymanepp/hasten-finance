// SPDX-License-Identifier: GPL-3.0-or-later
#include "categoryfield.h"

#include "registermodel.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QKeyEvent>
#include <QLineEdit>
#include <QStandardItemModel>

namespace {
// Shows what starts with the text typed, if anything does.
void showMatches(QCompleter* matches, const QString& typed)
{
    matches->setCompletionPrefix(typed);
    if (typed.isEmpty() || matches->completionCount() == 0)
        matches->popup()->hide();
    else
        matches->complete();
}
} // namespace

QLineEdit* makeCategoryField(QWidget* parent, const RegisterModel& model, QObject* keys)
{
    auto* edit = new QLineEdit(parent);
    edit->installEventFilter(keys);
    // Categories, then accounts for transfers, which match typed with or
    // without the bracket and are shown as "[Card]".
    auto* choices = new QStandardItemModel(edit);
    const auto add = [choices](const QString& shown, const QString& typed) {
        auto* item = new QStandardItem(shown);
        item->setData(typed, Qt::UserRole); // What's matched; an item's edit text is its display text.
        choices->appendRow(item);
    };
    for (const QString& path : model.categories())
        add(path, path);
    for (const QString& name : model.transferAccounts())
        add(QLatin1Char('[') + name + QLatin1Char(']'), name);
    for (const QString& name : model.transferAccounts())
        add(QLatin1Char('[') + name + QLatin1Char(']'), QLatin1Char('[') + name + QLatin1Char(']'));
    // The fill as you type, and a short list of what matches.
    auto* completer = new QCompleter(choices, edit);
    completer->setCompletionRole(Qt::UserRole);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setCompletionMode(QCompleter::InlineCompletion);
    edit->setCompleter(completer);
    auto* matches = new QCompleter(choices, edit);
    matches->setObjectName(QStringLiteral("matches"));
    matches->setCompletionRole(Qt::UserRole);
    matches->setCaseSensitivity(Qt::CaseInsensitive);
    matches->setCompletionMode(QCompleter::PopupCompletion);
    matches->setMaxVisibleItems(10);
    matches->setWidget(edit);
    matches->popup()->setProperty("categoryField", QVariant::fromValue<QObject*>(edit));
    matches->popup()->installEventFilter(keys);
    // Moving through the list puts the item in the field; it's spelled as
    // listed when the field closes.
    QObject::connect(matches, qOverload<const QString&>(&QCompleter::highlighted), edit, &QLineEdit::setText);
    QObject::connect(matches, qOverload<const QString&>(&QCompleter::activated), edit, &QLineEdit::setText);
    QObject::connect(edit, &QLineEdit::textEdited, matches, [matches](const QString& typed) { showMatches(matches, typed); });
    return edit;
}

bool categoryKey(QObject* object, QEvent* event)
{
    // While the list of matches is open it gets the keys first, and passes
    // them on past the field's filter, so it's watched too.
    if (event->type() != QEvent::KeyPress)
        return false;
    auto* key = static_cast<QKeyEvent*>(event);
    auto* edit = qobject_cast<QLineEdit*>(object);
    if (!edit)
        edit = qobject_cast<QLineEdit*>(object->property("categoryField").value<QObject*>());
    if (key->text() != QStringLiteral(":") || !edit || !edit->completer() || !edit->hasSelectedText()
        || edit->selectionEnd() != edit->text().size())
        return false;
    const QString full = edit->text();
    const qsizetype end = full.indexOf(QLatin1Char(':'), edit->selectionStart());
    edit->setText((end < 0 ? full : full.left(end)) + QLatin1Char(':'));
    if (auto* matches = edit->findChild<QCompleter*>(QStringLiteral("matches")))
        showMatches(matches, edit->text());
    return true;
}

bool isCategoryList(QObject* object)
{
    return object->property("categoryField").isValid();
}

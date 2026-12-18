// SPDX-License-Identifier: GPL-3.0-or-later
#include "categoryfield.h"

#include "registermodel.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QCoreApplication>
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

namespace {
// Payees and categories get a capital first letter as typed (and each
// subcategory's, after ":"): a lowercase letter typed where a name starts
// is typed as a capital instead. Watches the list of matches too, which
// passes keys to the field past its filters.
class Capitals : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* object, QEvent* event) override
    {
        if (event->type() != QEvent::KeyPress)
            return false;
        auto* key = static_cast<QKeyEvent*>(event);
        auto* edit = qobject_cast<QLineEdit*>(object);
        if (!edit)
            edit = qobject_cast<QLineEdit*>(object->property("categoryField").value<QObject*>());
        const QString typed = key->text();
        // A letter with no capital of its own, such as ĸ, is typed as it is.
        if (!edit || typed.size() != 1 || !typed.front().isLower() || typed.toUpper() == typed
            || (key->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier)) != Qt::NoModifier)
            return false;
        const int at = edit->hasSelectedText() ? edit->selectionStart() : edit->cursorPosition();
        const QString before = edit->text().left(at);
        if (!before.isEmpty() && !(edit->property("category").toBool() && before.endsWith(QLatin1Char(':'))))
            return false;
        QKeyEvent capital(QEvent::KeyPress, key->key(), key->modifiers(), typed.toUpper(), key->isAutoRepeat());
        QCoreApplication::sendEvent(edit, &capital);
        return true;
    }
};

// The fill as you type, and a short list of what matches, over `choices`:
// each item's UserRole is what's matched.
void complete(QLineEdit* edit, QStandardItemModel* choices, QObject* keys)
{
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
    // Installed last, so it sees a key first.
    auto* capitals = new Capitals(edit);
    edit->installEventFilter(capitals);
    matches->popup()->installEventFilter(capitals);
    // Moving through the list puts the item in the field; it's spelled as
    // listed when the field closes.
    QObject::connect(matches, qOverload<const QString&>(&QCompleter::highlighted), edit, &QLineEdit::setText);
    QObject::connect(matches, qOverload<const QString&>(&QCompleter::activated), edit, &QLineEdit::setText);
    QObject::connect(edit, &QLineEdit::textEdited, matches, [matches](const QString& typed) { showMatches(matches, typed); });
}
} // namespace

QLineEdit* makeCategoryField(QWidget* parent, const RegisterModel& model, QObject* keys)
{
    auto* edit = new QLineEdit(parent);
    edit->setProperty("category", true); // ":" accepts the completed name only here.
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
    complete(edit, choices, keys);
    return edit;
}

QLineEdit* makePayeeField(QWidget* parent, const RegisterModel& model, QObject* keys)
{
    auto* edit = new QLineEdit(parent);
    edit->installEventFilter(keys);
    auto* choices = new QStandardItemModel(edit);
    for (const QString& payee : model.payees()) {
        auto* item = new QStandardItem(payee);
        item->setData(payee, Qt::UserRole);
        choices->appendRow(item);
    }
    complete(edit, choices, keys);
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
    if (key->text() != QStringLiteral(":") || !edit || !edit->property("category").toBool() || !edit->completer()
        || !edit->hasSelectedText()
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

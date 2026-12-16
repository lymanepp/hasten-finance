// SPDX-License-Identifier: GPL-3.0-or-later
#include "dateedit.h"

#include "registermodel.h"

#include <QCalendarWidget>
#include <QKeyEvent>

using namespace std::chrono;

namespace {

core::Date toCore(QDate date)
{
    return year{date.year()} / month{static_cast<unsigned>(date.month())}
        / day{static_cast<unsigned>(date.day())};
}

QDate fromCore(core::Date date)
{
    return QDate(static_cast<int>(date.year()), static_cast<int>(static_cast<unsigned>(date.month())),
                 static_cast<int>(static_cast<unsigned>(date.day())));
}

core::DateOrder orderOf(const QString& format)
{
    const auto d = format.indexOf(u'd');
    const auto m = format.indexOf(u'M');
    const auto y = format.indexOf(u'y');
    if (y < d && y < m)
        return core::DateOrder::YearMonthDay;
    return d < m ? core::DateOrder::DayMonthYear : core::DateOrder::MonthDayYear;
}

} // namespace

DateEdit::DateEdit(QWidget* parent)
    : QLineEdit(parent),
      format_(RegisterModel::dateFormat()),
      order_(orderOf(format_)),
      context_(QDate::currentDate())
{
    setToolTip(tr("+/- day, T today, M/H start/end of month, Y/R start/end of year, "
                  "[ ] month, { } year, F4 calendar"));
}

void DateEdit::setDate(QDate date)
{
    if (date.isValid())
        showDate(date);
}

QDate DateEdit::date() const
{
    const auto parsed = core::parseDate(text().toStdString(), order_, toCore(context_),
                                        toCore(QDate::currentDate()));
    return parsed ? fromCore(*parsed) : QDate();
}

QDate DateEdit::currentOrContext() const
{
    const QDate typed = date();
    return typed.isValid() ? typed : context_;
}

void DateEdit::showDate(QDate date)
{
    context_ = date;
    setText(date.toString(format_));
    selectAll();
}

void DateEdit::keyPressEvent(QKeyEvent* event)
{
    if ((event->key() == Qt::Key_F4 && event->modifiers() == Qt::NoModifier)
        || (event->key() == Qt::Key_Down && event->modifiers() == Qt::AltModifier)) {
        showCalendar();
        return;
    }

    const QString typed = event->text();
    const bool plain = !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
    if (plain && typed.size() == 1) {
        const char key = typed.front().toLatin1();
        // A minus sign is also a separator in some formats, so it's a
        // shortcut only while the field shows a whole date.
        const bool separator = key == '-' && text() != currentOrContext().toString(format_);
        if (!separator) {
            if (const auto moved = core::applyDateKey(key, toCore(currentOrContext()),
                                                      toCore(QDate::currentDate()))) {
                showDate(fromCore(*moved));
                return;
            }
        }
        if (typed.front().isLetter())
            return; // Letters that aren't shortcuts would only make the date unreadable.
    }
    QLineEdit::keyPressEvent(event);
}

void DateEdit::showCalendar()
{
    // A child of this field, so the register doesn't close the editor when
    // the calendar takes the focus.
    auto* calendar = new QCalendarWidget(this);
    calendar->setWindowFlag(Qt::Popup);
    calendar->setAttribute(Qt::WA_DeleteOnClose);
    calendar->setGridVisible(false);
    calendar->setSelectedDate(currentOrContext());
    const auto choose = [this, calendar](QDate date) {
        showDate(date);
        calendar->close();
        setFocus();
    };
    connect(calendar, &QCalendarWidget::activated, this, choose);
    connect(calendar, &QCalendarWidget::clicked, this, choose);
    calendar->move(mapToGlobal(rect().bottomLeft()));
    calendar->show();
    calendar->setFocus();
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "dateedit.h"

#include <QSettings>

#include <QCalendarWidget>
#include <QKeyEvent>
#include <QLocale>
#include <QRegularExpression>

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
      format_(format()),
      order_(orderOf(format_)),
      context_(QDate::currentDate())
{
    setToolTip(tr("+/- day, T today, M/H start/end of month, Y/R start/end of year, "
                  "[ ] month, { } year, F4 calendar"));
}

namespace {
// The format in use, read from the preference once: it's asked for each
// date painted.
QString& current()
{
    static QString format;
    return format;
}
} // namespace

QString DateEdit::format()
{
    if (current().isEmpty())
        reload();
    return current();
}

bool DateEdit::isoChosen()
{
    return QSettings().value(QStringLiteral("dateFormat")).toString() == QStringLiteral("iso");
}

void DateEdit::chooseIso(bool iso)
{
    QSettings().setValue(QStringLiteral("dateFormat"), iso ? QStringLiteral("iso") : QStringLiteral("system"));
    reload();
}

void DateEdit::reload()
{
    current() = isoChosen() ? QStringLiteral("yyyy-MM-dd") : formatFor(QLocale());
}

QString DateEdit::formatFor(const QLocale& locale)
{
    if (locale.language() == QLocale::C)
        return QStringLiteral("yyyy-MM-dd"); // No real locale is set, so use ISO dates.
    QString f = locale.dateFormat(QLocale::ShortFormat);
    if (!f.contains(QStringLiteral("yyyy")))
        f.replace(QStringLiteral("yy"), QStringLiteral("yyyy"));
    // Use the locale's format only if every date it shows reads back as the
    // same date; some locales add text or marks the parser can't read.
    const auto readsBack = [&](QDate sample) {
        const auto parsed = core::parseDate(sample.toString(f).toStdString(), orderOf(f), toCore(sample),
                                            toCore(sample));
        return parsed && fromCore(*parsed) == sample;
    };
    for (const QDate sample : {QDate(2026, 1, 2), QDate(2026, 12, 31), QDate(1999, 7, 4)}) {
        if (!readsBack(sample))
            return QStringLiteral("yyyy-MM-dd");
    }
    return f;
}

QDate DateEdit::read(const QString& text, const QString& format)
{
    const auto parsed = core::parseDate(text.toStdString(), orderOf(format), toCore(QDate(2000, 1, 1)),
                                        toCore(QDate(2000, 1, 1)));
    return parsed ? fromCore(*parsed) : QDate();
}

void DateEdit::setDate(QDate date)
{
    if (date.isValid())
        showDate(date);
}

QDate DateEdit::date() const
{
    // A date written year first, such as 2026-01-07, is read that way in any locale.
    static const QRegularExpression yearFirst(QStringLiteral("^\\s*\\d{4}\\D"));
    const auto order = yearFirst.match(text()).hasMatch() ? core::DateOrder::YearMonthDay : order_;
    const auto parsed = core::parseDate(text().toStdString(), order, toCore(context_),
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

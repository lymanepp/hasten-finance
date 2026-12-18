// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/dates.h"

#include <QDate>
#include <QLineEdit>
#include <QLocale>

// A date field that works like Quicken's: one-key shortcuts (see
// core::applyDateKey), short typed dates such as "5" or "12/5", and a
// calendar on F4 or Alt+Down.
class DateEdit : public QLineEdit {
    Q_OBJECT

public:
    explicit DateEdit(QWidget* parent = nullptr);

    // The format dates are shown and typed in everywhere: the user's short
    // date format with a four-digit year (or ISO when no locale is set), or
    // ISO when that's chosen in the preferences.
    static QString format();
    // The preference, kept on this computer: ISO dates, or the system's.
    static bool isoChosen();
    static void chooseIso(bool iso);
    // Reads the preference again (a window opening).
    static void reload();
    // The format for a locale: its short format with a four-digit year, or
    // ISO when that wouldn't read back.
    static QString formatFor(const QLocale& locale);
    // The date a format's text means: what the field reads when it is typed.
    static QDate read(const QString& text, const QString& format);

    void setDate(QDate date);
    // The date as typed, or an invalid date if the text can't be read.
    QDate date() const;

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    QDate currentOrContext() const;
    void showDate(QDate date);
    void showCalendar();

    QString format_;
    core::DateOrder order_;
    QDate context_;
};

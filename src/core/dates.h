// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <chrono>
#include <optional>
#include <string_view>

namespace core {

using Date = std::chrono::year_month_day;

// The order of day, month and year in the user's date format.
enum class DateOrder { MonthDayYear, DayMonthYear, YearMonthDay };

// Moves by whole months, keeping the day where it exists: Jan 31 + 1 month
// is the last day of February.
Date addMonths(Date date, int months);

// The one-key date shortcuts that Quicken users expect. Returns nothing if
// the key is not a shortcut. Letters work in either case.
//   + or =   next day                 -   previous day
//   t        today
//   m        first day of the month   (again: first day of the month before)
//   h        last day of the month    (again: last day of the month after)
//   y        first day of the year    (again: first day of the year before)
//   r        last day of the year     (again: last day of the year after)
//   [ and ]  one month back, forward  { and }  one year back, forward
std::optional<Date> applyDateKey(char key, Date date, Date today);

// Reads a typed date, filling in what is left out from `context`, the date
// being edited: "5" is the 5th of that month, "12/5" is December 5 of that
// year (in month-first order). Two-digit years are taken as the nearest year
// from 80 years ago to 20 years ahead. Separators may be / - . or a space.
std::optional<Date> parseDate(std::string_view text, DateOrder order, Date context, Date today);
// Parses the canonical date representation used at core/storage boundaries.
// User-facing date preferences are applied by the UI before values reach core.
std::optional<Date> parseIsoDate(std::string_view text);

} // namespace core

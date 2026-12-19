// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/dates.h"

#include <array>

namespace core {
namespace {

using namespace std::chrono;

Date addDays(Date date, int count) { return Date{sys_days{date} + days{count}}; }
Date firstOfMonth(Date date) { return date.year() / date.month() / 1; }
Date lastOfMonth(Date date) { return date.year() / date.month() / last; }

int expandYear(int twoDigits, int todayYear)
{
    int result = todayYear / 100 * 100 + twoDigits;
    if (result > todayYear + 20)
        result -= 100;
    else if (result < todayYear - 80)
        result += 100;
    return result;
}

struct Token {
    int value = 0;
    int digits = 0;
};

} // namespace

Date addMonths(Date date, int count)
{
    const year_month target = year_month{date.year(), date.month()} + months{count};
    const Date candidate{target.year(), target.month(), date.day()};
    return candidate.ok() ? candidate : Date{target.year() / target.month() / last};
}

std::optional<Date> applyDateKey(char key, Date date, Date today)
{
    if (key >= 'A' && key <= 'Z')
        key = static_cast<char>(key - 'A' + 'a');
    switch (key) {
    case '+':
    case '=': return addDays(date, 1);
    case '-': return addDays(date, -1);
    case 't': return today;
    case 'm': return date == firstOfMonth(date) ? addMonths(date, -1) : firstOfMonth(date);
    case 'h':
        return date == lastOfMonth(date) ? lastOfMonth(addMonths(firstOfMonth(date), 1))
                                         : lastOfMonth(date);
    case 'y': {
        const Date first = date.year() / January / 1;
        return date == first ? (date.year() - years{1}) / January / 1 : first;
    }
    case 'r': {
        const Date lastDay = date.year() / December / 31;
        return date == lastDay ? (date.year() + years{1}) / December / 31 : lastDay;
    }
    case '[': return addMonths(date, -1);
    case ']': return addMonths(date, 1);
    case '{': return addMonths(date, -12);
    case '}': return addMonths(date, 12);
    }
    return std::nullopt;
}

std::optional<Date> parseDate(std::string_view text, DateOrder order, Date context, Date today)
{
    std::array<Token, 3> tokens{};
    int count = 0;
    bool inToken = false;
    for (const char c : text) {
        if (c >= '0' && c <= '9') {
            if (!inToken) {
                if (count == 3)
                    return std::nullopt;
                ++count;
                inToken = true;
            }
            Token& token = tokens[static_cast<std::size_t>(count - 1)];
            if (++token.digits > 4)
                return std::nullopt;
            token.value = token.value * 10 + (c - '0');
        } else if (c == '/' || c == '-' || c == '.' || c == ' ') {
            inToken = false;
        } else {
            return std::nullopt;
        }
    }

    int y = static_cast<int>(context.year());
    Token m{static_cast<int>(static_cast<unsigned>(context.month())), 1};
    Token d{};
    Token yearToken{};
    switch (count) {
    case 1:
        d = tokens[0];
        break;
    case 2:
        if (order == DateOrder::DayMonthYear) {
            d = tokens[0];
            m = tokens[1];
        } else {
            m = tokens[0];
            d = tokens[1];
        }
        break;
    case 3:
        switch (order) {
        case DateOrder::MonthDayYear: m = tokens[0]; d = tokens[1]; yearToken = tokens[2]; break;
        case DateOrder::DayMonthYear: d = tokens[0]; m = tokens[1]; yearToken = tokens[2]; break;
        case DateOrder::YearMonthDay: yearToken = tokens[0]; m = tokens[1]; d = tokens[2]; break;
        }
        if (yearToken.digits == 4)
            y = yearToken.value;
        else if (yearToken.digits <= 2)
            y = expandYear(yearToken.value, static_cast<int>(today.year()));
        else
            return std::nullopt;
        break;
    default:
        return std::nullopt;
    }

    if (m.digits > 2 || d.digits > 2 || y < 1900 || y > 2200)
        return std::nullopt;
    const Date result = year{y} / month{static_cast<unsigned>(m.value)} / day{static_cast<unsigned>(d.value)};
    return result.ok() ? std::optional(result) : std::nullopt;
}

std::optional<Date> parseIsoDate(std::string_view text)
{
    if (text.size() != 10 || text[4] != '-' || text[7] != '-')
        return std::nullopt;
    for (std::size_t i = 0; i < text.size(); ++i)
        if (i != 4 && i != 7 && (text[i] < '0' || text[i] > '9'))
            return std::nullopt;
    const auto number = [&](std::size_t from, std::size_t count) {
        int value = 0;
        for (std::size_t i = from; i < from + count; ++i)
            value = value * 10 + (text[i] - '0');
        return value;
    };
    const Date result{year{number(0, 4)}, month{static_cast<unsigned>(number(5, 2))},
                      day{static_cast<unsigned>(number(8, 2))}};
    return result.ok() ? std::optional(result) : std::nullopt;
}

} // namespace core

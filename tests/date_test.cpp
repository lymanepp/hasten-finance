// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/dates.h"

#include <iostream>
#include <string>

using namespace std::chrono;
using core::Date;
using core::DateOrder;

namespace {

int failures = 0;
const Date kToday = 2026y / December / 16;

std::string show(const std::optional<Date>& date)
{
    if (!date)
        return "nothing";
    return std::to_string(static_cast<int>(date->year())) + "-"
        + std::to_string(static_cast<unsigned>(date->month())) + "-"
        + std::to_string(static_cast<unsigned>(date->day()));
}

void expect(const std::optional<Date>& actual, const std::optional<Date>& expected, const std::string& what)
{
    if (actual != expected) {
        ++failures;
        std::cerr << "FAILED: " << what << ": got " << show(actual) << ", expected " << show(expected) << '\n';
    }
}

void key(char k, Date from, Date to)
{
    expect(core::applyDateKey(k, from, kToday), to, std::string("key '") + k + "' from " + show(from));
}

void parses(const char* text, DateOrder order, Date context, std::optional<Date> expected)
{
    expect(core::parseDate(text, order, context, kToday), expected, std::string("parse '") + text + "'");
}

} // namespace

int main()
{
    const Date mid = 2024y / March / 15;

    expect(core::parseIsoDate("2026-02-03"), 2026y / February / 3, "parse canonical ISO date");
    expect(core::parseIsoDate("2026-2-3"), std::nullopt, "reject unpadded ISO date");
    expect(core::parseIsoDate("5"), std::nullopt, "reject preference-format date at core boundary");
    expect(core::parseIsoDate("2026-02-31"), std::nullopt, "reject impossible ISO date");

    key('+', mid, 2024y / March / 16);
    key('=', 2024y / December / 31, 2025y / January / 1);
    key('-', 2024y / March / 1, 2024y / February / 29);
    key('t', mid, kToday);
    key('T', mid, kToday);

    key('m', mid, 2024y / March / 1);
    key('m', 2024y / March / 1, 2024y / February / 1);
    key('M', 2024y / January / 1, 2023y / December / 1);
    key('h', mid, 2024y / March / 31);
    key('h', 2024y / March / 31, 2024y / April / 30);
    key('h', 2024y / January / 31, 2024y / February / 29);
    key('y', mid, 2024y / January / 1);
    key('y', 2024y / January / 1, 2023y / January / 1);
    key('r', mid, 2024y / December / 31);
    key('r', 2024y / December / 31, 2025y / December / 31);

    key('[', 2024y / March / 31, 2024y / February / 29);
    key(']', 2024y / January / 31, 2024y / February / 29);
    key(']', 2024y / December / 5, 2025y / January / 5);
    key('{', 2024y / February / 29, 2023y / February / 28);
    key('}', mid, 2025y / March / 15);
    expect(core::applyDateKey('x', mid, kToday), std::nullopt, "other keys are not shortcuts");
    expect(core::applyDateKey('5', mid, kToday), std::nullopt, "digits are not shortcuts");

    const auto mdy = DateOrder::MonthDayYear;
    const auto dmy = DateOrder::DayMonthYear;
    const auto ymd = DateOrder::YearMonthDay;
    parses("5", mdy, mid, 2024y / March / 5);
    parses("31", mdy, 2024y / February / 10, std::nullopt);
    parses("12/5", mdy, mid, 2024y / December / 5);
    parses("12/5", dmy, mid, 2024y / May / 12);
    parses("12-5", ymd, mid, 2024y / December / 5);
    parses("12/5/1999", mdy, mid, 1999y / December / 5);
    parses("12/5/99", mdy, mid, 1999y / December / 5);
    parses("1/2/03", mdy, mid, 2003y / January / 2);
    parses("1/2/46", mdy, mid, 2046y / January / 2);
    parses("1/2/47", mdy, mid, 1947y / January / 2);
    parses("31.12.2025", dmy, mid, 2025y / December / 31);
    parses("2025-12-31", ymd, mid, 2025y / December / 31);
    parses(" 1/ 5/04", mdy, mid, 2004y / January / 5);
    parses("2/30/2024", mdy, mid, std::nullopt);
    parses("13/1/2024", mdy, mid, std::nullopt);
    parses("", mdy, mid, std::nullopt);
    parses("abc", mdy, mid, std::nullopt);
    parses("1/2/3/4", mdy, mid, std::nullopt);
    parses("123/4", mdy, mid, std::nullopt);
    parses("1/2/024", mdy, mid, std::nullopt);
    parses("1/2/1800", mdy, mid, std::nullopt);

    if (failures == 0)
        std::cout << "All date tests passed\n";
    return failures == 0 ? 0 : 1;
}

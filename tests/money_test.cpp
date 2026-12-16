// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/money.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using core::Money;

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    if (!ok) {
        ++failures;
        std::cerr << "FAILED: " << what << '\n';
    }
}

void parses(const char* text, std::int64_t cents)
{
    const auto money = Money::parse(text);
    check(money && money->cents() == cents, std::string("parse ") + text);
}

void rejects(const char* text)
{
    check(!Money::parse(text), std::string("reject '") + text + "'");
}

template <typename F>
void overflows(F operation, const std::string& what)
{
    try {
        (void)operation();
    } catch (const std::overflow_error&) {
        return;
    }
    check(false, what + " should overflow");
}

} // namespace

int main()
{
    constexpr auto max = std::numeric_limits<std::int64_t>::max();
    constexpr auto min = std::numeric_limits<std::int64_t>::min();

    parses("0", 0);
    parses("12", 1200);
    parses("12.", 1200);
    parses(".5", 50);
    parses("-0.07", -7);
    parses("+3.10", 310);
    parses("1,234.56", 123456);
    parses("-1,234,567.89", -123456789);
    parses("92233720368547758.07", max);
    parses("-92233720368547758.08", min);

    for (const char* bad : {"", "-", ".", "1.234", "1,23", ",123", "1,,234", "12,34.50", "1234,567",
                            "abc", "1 2", "--1", "1.-5", "$5", "92233720368547758.08",
                            "-92233720368547758.09", "99999999999999999999"})
        rejects(bad);

    check(Money::fromCents(0).toString() == "0.00", "format zero");
    check(Money::fromCents(-7).toString() == "-0.07", "format small negative");
    check(Money::fromCents(99999).toString() == "999.99", "format without separator");
    check(Money::fromCents(123456789).toString() == "1,234,567.89", "format separators");

    for (const std::int64_t cents : {min, min + 1, std::int64_t{-100000}, std::int64_t{0},
                                     std::int64_t{100000}, max}) {
        const Money money = Money::fromCents(cents);
        check(Money::parse(money.toString()) == money, "round trip " + money.toString());
    }

    // The classic floating-point failure: ten dimes must be exactly a dollar.
    Money total;
    for (int i = 0; i < 10; ++i)
        total += Money::fromCents(10);
    check(total == Money::fromCents(100), "ten dimes");

    const Money largest = Money::fromCents(max);
    const Money smallest = Money::fromCents(min);
    const Money cent = Money::fromCents(1);
    check(largest - largest == Money(), "subtract equal values");
    check((largest + smallest).cents() == -1, "extremes cancel");
    overflows([&] { return largest + cent; }, "max + 1");
    overflows([&] { return smallest - cent; }, "min - 1");
    overflows([&] { return -smallest; }, "-min");

    if (failures == 0)
        std::cout << "All money tests passed\n";
    return failures == 0 ? 0 : 1;
}

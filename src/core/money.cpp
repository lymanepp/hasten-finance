// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/money.h"

#include <limits>
#include <stdexcept>

namespace core {
namespace {

constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();

constexpr bool isDigit(char c) { return c >= '0' && c <= '9'; }

} // namespace

std::optional<Money> Money::parse(std::string_view text)
{
    bool negative = false;
    if (!text.empty() && (text.front() == '-' || text.front() == '+')) {
        negative = text.front() == '-';
        text.remove_prefix(1);
    }

    const auto point = text.find('.');
    const std::string_view whole = text.substr(0, point);
    const std::string_view fraction =
        point == std::string_view::npos ? std::string_view{} : text.substr(point + 1);

    if (fraction.size() > 2 || (whole.empty() && fraction.empty()))
        return std::nullopt;

    // Accumulate as a negative number, whose range is one larger.
    std::int64_t cents = 0;
    const auto append = [&cents](char c) {
        const std::int64_t digit = c - '0';
        if (cents < (kMin + digit) / 10)
            return false;
        cents = cents * 10 - digit;
        return true;
    };

    // Commas are optional, but if present they must group by thousands.
    const bool grouped = whole.find(',') != std::string_view::npos;
    for (std::size_t i = 0; i < whole.size(); ++i) {
        const bool separatorHere = grouped && (whole.size() - i) % 4 == 0;
        if (separatorHere) {
            if (whole[i] != ',' || i == 0)
                return std::nullopt;
        } else if (!isDigit(whole[i]) || !append(whole[i])) {
            return std::nullopt;
        }
    }

    for (std::size_t i = 0; i < 2; ++i) {
        const char c = i < fraction.size() ? fraction[i] : '0';
        if (!isDigit(c) || !append(c))
            return std::nullopt;
    }

    if (negative)
        return Money(cents);
    if (cents == kMin)
        return std::nullopt;
    return Money(-cents);
}

std::string Money::toString() const
{
    // Unsigned arithmetic keeps the most negative value well defined.
    const bool negative = cents_ < 0;
    std::uint64_t magnitude = static_cast<std::uint64_t>(cents_);
    if (negative)
        magnitude = 0 - magnitude;

    const std::uint64_t fraction = magnitude % 100;
    std::string result = std::to_string(magnitude / 100);
    for (std::size_t i = result.size(); i > 3; i -= 3)
        result.insert(i - 3, 1, ',');

    result += fraction < 10 ? ".0" : ".";
    result += std::to_string(fraction);
    return negative ? "-" + result : result;
}

Money Money::operator+(Money other) const
{
    if ((other.cents_ > 0 && cents_ > kMax - other.cents_)
        || (other.cents_ < 0 && cents_ < kMin - other.cents_))
        throw std::overflow_error("Money addition overflow");
    return Money(cents_ + other.cents_);
}

Money Money::operator-(Money other) const
{
    if ((other.cents_ < 0 && cents_ > kMax + other.cents_)
        || (other.cents_ > 0 && cents_ < kMin + other.cents_))
        throw std::overflow_error("Money subtraction overflow");
    return Money(cents_ - other.cents_);
}

Money Money::operator-() const
{
    return Money() - *this;
}

} // namespace core

// CI cache warm-run probe, second revision.

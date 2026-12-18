// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/description.h"

#include <algorithm>
#include <array>
#include <vector>

namespace core {
namespace {

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }
bool isLower(char c) { return c >= 'a' && c <= 'z'; }
bool isLetter(char c) { return isUpper(c) || isLower(c); }
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
char upper(char c) { return isLower(c) ? static_cast<char>(c - 'a' + 'A') : c; }
char lower(char c) { return isUpper(c) ? static_cast<char>(c - 'A' + 'a') : c; }

bool sameLetters(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [](char x, char y) { return upper(x) == upper(y); });
}

bool allDigits(std::string_view word)
{
    return !word.empty() && std::all_of(word.begin(), word.end(), isDigit);
}

std::vector<std::string_view> words(std::string_view text)
{
    std::vector<std::string_view> result;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && isSpace(text[i]))
            ++i;
        const auto start = i;
        while (i < text.size() && !isSpace(text[i]))
            ++i;
        if (i > start)
            result.push_back(text.substr(start, i - start));
    }
    return result;
}

std::string join(const std::vector<std::string_view>& list)
{
    std::string result;
    for (const auto word : list) {
        if (!result.empty())
            result += ' ';
        result += word;
    }
    return result;
}

// Bank wording that only says how the money moved. Matched whole words at the start.
constexpr std::array<std::string_view, 12> kBankWording{
    "DEBIT CARD PURCHASE -", "DEBIT CARD PURCHASE", "CHECK CARD PURCHASE", "CHECKCARD",
    "POS PURCHASE", "POS DEBIT", "DIRECT DEBIT", "DIRECT DEPOSIT", "BILL PAYMENT",
    "ACH DEBIT", "ACH CREDIT", "RECURRING PAYMENT"};

// Payment processors' codes, followed by "*" with or without a space between.
constexpr std::array<std::string_view, 9> kProcessors{
    "PAYPAL", "PP", "SQ", "TST", "SP", "CTLP", "FH", "SWR", "IN"};

// Shopify's prefix also comes with a space alone: "SP GOMULCH".
constexpr std::string_view kSpaceProcessor = "SP";

// Removes one prefix from the start of `text`, if one is there and something follows it.
bool removePrefix(std::string& text)
{
    for (const auto wording : kBankWording) {
        if (text.size() > wording.size() + 1 && sameLetters(std::string_view(text).substr(0, wording.size()), wording)
            && text[wording.size()] == ' ') {
            text.erase(0, wording.size() + 1);
            return true;
        }
    }
    for (const auto code : kProcessors) {
        if (text.size() <= code.size() || !sameLetters(std::string_view(text).substr(0, code.size()), code))
            continue;
        auto i = code.size();
        while (i < text.size() && text[i] == ' ')
            ++i;
        const bool star = i < text.size() && text[i] == '*';
        const bool space = !star && code == kSpaceProcessor && text[code.size()] == ' ';
        if (!star && !space)
            continue;
        if (star)
            ++i;
        while (i < text.size() && text[i] == ' ')
            ++i;
        if (i < text.size()) {
            text.erase(0, i);
            return true;
        }
    }
    return false;
}

// "*4K7Q2X9M3": letters and digits, at least one digit, ending the word.
void removeReferenceCodes(std::string& text)
{
    std::size_t star = 0;
    while ((star = text.find('*', star)) != std::string::npos) {
        // A run of masks, as in "****4321", is an account number, not a reference code.
        if ((star > 0 && text[star - 1] == '*') || (star + 1 < text.size() && text[star + 1] == '*')) {
            ++star;
            continue;
        }
        auto end = star + 1;
        bool digit = false;
        while (end < text.size() && (isLetter(text[end]) || isDigit(text[end]))) {
            digit = digit || isDigit(text[end]);
            ++end;
        }
        if (digit && star > 0 && (end == text.size() || text[end] == ' '))
            text.erase(star, end - star);
        else
            ++star;
    }
}

// 239-555-0123, 239-5550123, 1-800-555-0123, (239)555-0123 and 2395550123.
bool isPhone(std::string_view word)
{
    std::string digits;
    for (const char c : word) {
        if (isDigit(c))
            digits += c;
        else if (c != '-' && c != '(' && c != ')' && c != '.')
            return false;
    }
    if (digits.size() == 11 && digits[0] == '1')
        digits.erase(0, 1);
    if (digits.size() != 10 || digits[0] < '2')
        return false;
    // Bare digits only as a whole ten-digit number; otherwise in groups of three, three and four.
    if (allDigits(word))
        return word.size() == 10;
    const auto dash = word.find_first_of("-.)");
    return dash != std::string_view::npos;
}

// XXX-XXX493-1, ****1234, xxxx1234, and a brokerage's own form, 123-456789-1.
// Never an all-letter word.
bool isAccountNumber(std::string_view word)
{
    int masks = 0;
    int digits = 0;
    for (const char c : word) {
        if (c == 'X' || c == 'x' || c == '*')
            ++masks;
        else if (isDigit(c))
            ++digits;
        else if (c != '-')
            return false;
    }
    if (digits == 0)
        return false;
    if (masks >= 2)
        return true;
    // The brokerage form, whole or with some digits masked: 123-456789-1, X23-456789-1.
    if (word.size() != 12 || word[3] != '-' || word[10] != '-' || !isDigit(word[11]))
        return false;
    const auto digitOrMask = [](char c) { return isDigit(c) || c == 'X' || c == 'x' || c == '*'; };
    return std::all_of(word.begin(), word.begin() + 3, digitOrMask)
        && std::all_of(word.begin() + 4, word.begin() + 10, digitOrMask);
}

bool validMonthDay(std::string_view month, std::string_view day)
{
    const int m = (month[0] - '0') * 10 + (month[1] - '0');
    const int d = (day[0] - '0') * 10 + (day[1] - '0');
    return m >= 1 && m <= 12 && d >= 1 && d <= 31;
}

// 120726 (MMDDYY), 12/07, 12/07/26, 12/07/2026 and 12-07.
bool isDateStamp(std::string_view word)
{
    if (word.size() == 6 && allDigits(word))
        return validMonthDay(word.substr(0, 2), word.substr(2, 2));
    if (word.size() < 5 || (word[2] != '/' && word[2] != '-'))
        return false;
    const auto month = word.substr(0, 2);
    const auto day = word.substr(3, 2);
    if (!allDigits(month) || !allDigits(day) || !validMonthDay(month, day))
        return false;
    if (word.size() == 5)
        return true;
    const auto year = word.substr(6);
    return word[5] == word[2] && (year.size() == 2 || year.size() == 4) && allDigits(year);
}

// AUTHID:123456, AUTH#123456, AUTH 123456 is two words (handled by the caller).
bool isAuthorization(std::string_view word)
{
    if (word.size() < 5 || !sameLetters(word.substr(0, 4), "AUTH"))
        return false;
    auto i = std::size_t{4};
    while (i < word.size() && isLetter(word[i]))
        ++i;
    while (i < word.size() && (word[i] == ':' || word[i] == '#'))
        ++i;
    return i < word.size() && allDigits(word.substr(i));
}

constexpr std::array<std::string_view, 3> kMarkers{"(CASH)", "(MARGIN)", "(SHORT)"};

// Phrases that end a description with a card or account's digits.
constexpr std::array<std::string_view, 4> kNumberPhrases{
    "VIRTUAL ACCOUNT NUMBER", "ACCOUNT NUMBER", "CARD NUMBER", "CARD ENDING IN"};

// What a label's value may look like: digits, a mask then digits (****1234, XXXX1234, X1234),
// or a date stamp.
bool isLabelValue(std::string_view word)
{
    if (allDigits(word) || isDateStamp(word) || isAccountNumber(word))
        return true;
    std::size_t i = 0;
    while (i < word.size() && (word[i] == 'X' || word[i] == 'x' || word[i] == '*'))
        ++i;
    return i > 0 && allDigits(word.substr(i));
}

bool endsWithPhrase(const std::vector<std::string_view>& list, std::string_view phrase, std::size_t& start)
{
    const auto phraseWords = words(phrase);
    if (list.size() < phraseWords.size() + 2) // A word before it, and the digits after it.
        return false;
    start = list.size() - 1 - phraseWords.size();
    for (std::size_t i = 0; i < phraseWords.size(); ++i) {
        if (!sameLetters(list[start + i], phraseWords[i]))
            return false;
    }
    return true;
}

// "(800) 555-0123", "800 555 0123" and "1 800 555 0123": a phone number split over words, with
// the NANP shape (area code and exchange start with 2-9, then 3-3-4). Returns the number of
// words it covers at `at`, or 0. So "123 456 7890", more likely a street number, stays.
std::size_t spacedPhoneWords(const std::vector<std::string_view>& list, std::size_t at)
{
    for (std::size_t count = 4; count >= 2; --count) {
        if (at + count > list.size())
            continue;
        std::vector<std::string> groups;
        bool ok = true;
        for (std::size_t w = at; w < at + count && ok; ++w) {
            std::string group;
            for (const char c : list[w]) {
                if (isDigit(c)) {
                    group += c;
                } else if (c == '-' || c == '.') {
                    ok = ok && !group.empty();
                    groups.push_back(group);
                    group.clear();
                } else if (c != '(' && c != ')') {
                    ok = false;
                }
            }
            ok = ok && !group.empty();
            groups.push_back(group);
        }
        if (!ok)
            continue;
        if (groups.size() == 4 && groups[0] == "1")
            groups.erase(groups.begin());
        if (groups.size() == 3 && groups[0].size() == 3 && groups[1].size() == 3 && groups[2].size() == 4
            && groups[0][0] >= '2' && groups[1][0] >= '2')
            return count;
    }
    return 0;
}

// Removes noise from the end, one word or phrase at a time. Never removes the first word.
void removeTrailingNoise(std::vector<std::string_view>& list)
{
    for (;;) {
        if (list.size() < 2)
            return;
        const auto last = list.back();
        // A complete label and its value go together, whatever the value looks like by itself.
        if (isLabelValue(last)) {
            bool labelled = false;
            for (const auto phrase : kNumberPhrases) {
                std::size_t start = 0;
                if (endsWithPhrase(list, phrase, start)) {
                    list.resize(start);
                    labelled = true;
                    break;
                }
            }
            if (labelled)
                continue;
        }
        if (allDigits(last) && list.size() >= 3 && sameLetters(list[list.size() - 2], "AUTH")) {
            list.resize(list.size() - 2);
            continue;
        }
        if (isAuthorization(last) || isDateStamp(last) || last == "-" || last == "," ||
            std::any_of(kMarkers.begin(), kMarkers.end(), [&](auto m) { return sameLetters(last, m); })) {
            list.pop_back();
            continue;
        }
        return;
    }
}

// US states, DC and territories, as the last word of a description.
constexpr std::array<std::string_view, 56> kStates{
    "AL", "AK", "AZ", "AR", "CA", "CO", "CT", "DE", "FL", "GA", "HI", "ID", "IL", "IN", "IA",
    "KS", "KY", "LA", "ME", "MD", "MA", "MI", "MN", "MS", "MO", "MT", "NE", "NV", "NH", "NJ",
    "NM", "NY", "NC", "ND", "OH", "OK", "OR", "PA", "RI", "SC", "SD", "TN", "TX", "UT", "VT",
    "VA", "WA", "WV", "WI", "WY", "DC", "PR", "GU", "VI", "AS", "MP"};

} // namespace

std::string cleanDescription(std::string_view description)
{
    const auto original = join(words(description));
    std::string text = original;
    while (removePrefix(text)) {
    }
    removeReferenceCodes(text);

    auto list = words(text);
    // Complete labels first, while their values are still there.
    removeTrailingNoise(list);
    std::vector<std::string_view> kept;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (i > 0) {
            if (const auto count = spacedPhoneWords(list, i); count > 0) {
                i += count - 1;
                continue;
            }
        }
        if (i == 0 || !(isPhone(list[i]) || isAccountNumber(list[i])))
            kept.push_back(list[i]);
    }
    removeTrailingNoise(kept);
    auto result = join(kept);
    // A trailing separator left behind, as in "NAME -" or "NAME,".
    while (!result.empty() && (result.back() == '-' || result.back() == ',' || result.back() == ' '))
        result.pop_back();
    return result.empty() ? original : result;
}

std::string capitalizeDescription(std::string_view description)
{
    std::string text(description);
    // Only ASCII letters have a case here; anything else is left as the bank wrote it.
    if (std::any_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) >= 0x80; }))
        return text;
    const bool hasUpper = std::any_of(text.begin(), text.end(), isUpper);
    const bool hasLower = std::any_of(text.begin(), text.end(), isLower);
    if (!hasUpper || hasLower)
        return text;

    // A final state code keeps its capitals.
    auto keepFrom = text.size();
    const auto lastSpace = text.find_last_of(' ');
    if (lastSpace != std::string::npos) {
        const std::string_view last = std::string_view(text).substr(lastSpace + 1);
        if (std::find(kStates.begin(), kStates.end(), last) != kStates.end())
            keepFrom = lastSpace + 1;
    }

    bool wordStart = true;
    for (std::size_t i = 0; i < keepFrom; ++i) {
        const char c = text[i];
        if (isLetter(c)) {
            text[i] = wordStart ? upper(c) : lower(c);
            wordStart = false;
        } else {
            // Letters after a digit or an apostrophe continue the word: "7th", "Sam's".
            wordStart = c == ' ' || c == '-' || c == '/' || c == '(' || c == '&';
        }
    }
    return text;
}

std::string downloadedName(std::string_view description)
{
    return capitalizeDescription(cleanDescription(description));
}

} // namespace core

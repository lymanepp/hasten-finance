// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/dates.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Reads Quicken Interchange Format (QIF) files into plain records. This is
// only the reading: deciding what the records mean (pairing transfers,
// building accounts and categories) is the importer's job.
namespace core::qif {

// Where a record came from, for source_line and for messages.
struct Source {
    int line = 0;     // Line number of the record's first field, from 1.
    std::string text; // The record's lines, joined with '\n', without '^'.
};

// The target of an L or S field: "Auto:Fuel", "[Savings]", "Gifts/Tag".
struct Target {
    std::string category;        // "Auto:Fuel"; empty for a transfer.
    std::string transferAccount; // "Savings" for "[Savings]".
    std::string tag;             // The part after '/'.
    bool isTransfer() const { return !transferAccount.empty(); }
    bool empty() const { return category.empty() && transferAccount.empty() && tag.empty(); }
};

struct Split {
    Target target;
    std::string memo;
    std::optional<std::int64_t> cents;
};

struct Account {
    std::string name;
    // "Bank", "CCard", "Cash", "Oth A", "Oth L", or for investments "Invst",
    // "Port" or "401(k)/403(b)". The account list's more specific investment
    // type wins over the "Invst" of a register section.
    std::string type;
    std::string description;
    std::optional<std::int64_t> creditLimitCents;
    Source source;
};

struct Category {
    std::string name; // "Auto:Fuel"
    std::string description;
    bool income = false;
    bool taxRelated = false;
    std::string taxLine;
    Source source;
};

struct Tag {
    std::string name;
    std::string description;
    Source source;
};

struct Security {
    std::string name;
    std::string symbol;
    std::string type;
    std::string goal;
    Source source;
};

struct Price {
    std::string symbol;
    std::optional<std::int64_t> price; // Millionths; empty when blank in the file.
    Date date;
    bool exact = true; // False if a fraction such as 1/3 had to be rounded.
    Source source;
};

struct Transaction {
    std::string account;     // The account the section belongs to.
    std::string accountType; // The section: "Bank", "CCard", "Invst", ...
    Date date;
    std::string number;
    std::string payee;
    std::string memo;
    char cleared = ' '; // ' ', '*', 'c', 'X' or 'R', as in the file.
    std::optional<std::int64_t> cents; // T
    Target target;                     // L
    std::vector<Split> splits;         // S, E, $
    std::vector<std::string> address;  // A

    // Investment fields.
    std::string action;                           // N in an investment section
    std::string security;                         // Y
    std::optional<std::int64_t> price;            // I, millionths
    std::optional<std::int64_t> quantity;         // Q, millionths
    std::optional<std::int64_t> commissionCents;  // O
    std::optional<std::int64_t> transferCents;    // $ in an investment section

    Source source;
};

struct Memorized {
    char kind = ' '; // K: C check, D deposit, P payment, I investment, E electronic
    Transaction transaction;
};

struct Problem {
    int line = 0;
    std::string kind;   // Fixed text, such as "Unreadable date"; never file data.
    std::string detail; // The text involved, which can include file data.
};

struct File {
    std::vector<Account> accounts; // Each account once, in first-seen order.
    std::vector<Category> categories;
    std::vector<Tag> tags;
    std::vector<Security> securities;
    std::vector<Price> prices;
    std::vector<Transaction> transactions;
    std::vector<Memorized> memorized;
    std::vector<Problem> problems; // Anything that couldn't be read.
};

// Parses a whole file. Text is Windows-1252 unless it starts with a UTF-8
// byte-order mark; everything returned is UTF-8.
File parse(std::string_view bytes);
File parseFile(const std::string& path);

// The pieces, exposed for tests.
std::optional<Date> parseDate(std::string_view text);           // "1/ 5'04", "12/31/99"
std::optional<std::int64_t> parseCents(std::string_view text);  // "-1,234.56"
// Millionths: "12.345678", "1,234", "20 1/4", "5/64". `exact` is false when
// a fraction had to be rounded.
std::optional<std::int64_t> parseMillionths(std::string_view text, bool* exact = nullptr);
Target parseTarget(std::string_view text);
std::string fromWindows1252(std::string_view text);

} // namespace core::qif

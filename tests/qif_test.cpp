// SPDX-License-Identifier: GPL-3.0-or-later
// The QIF parser, on made-up data covering every format seen in a 30-year
// Quicken export.
#include "core/qif.h"

#include <iostream>
#include <string>

using namespace std::chrono;
namespace qif = core::qif;

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    if (!ok) {
        ++failures;
        std::cerr << "FAILED: " << what << '\n';
    }
}

// Lines joined with CRLF, as Quicken writes them.
std::string crlf(std::initializer_list<const char*> lines)
{
    std::string out;
    for (const char* line : lines)
        out += std::string(line) + "\r\n";
    return out;
}

void testPieces()
{
    check(qif::parseDate("1/ 5'04") == 2004y / January / 5, "date with apostrophe means 2000s");
    check(qif::parseDate(" 1/ 5/99") == 1999y / January / 5, "date with slash means 1900s");
    check(qif::parseDate("12/31'10") == 2010y / December / 31, "two-digit day and month");
    check(qif::parseDate("2/29/2024") == 2024y / February / 29, "four-digit year");
    check(!qif::parseDate("2/30'24"), "impossible date refused");
    check(!qif::parseDate("hello"), "text refused");

    check(qif::parseCents("-1,234.56") == -123456, "amount with comma");
    check(qif::parseCents("7") == 700, "whole amount");
    check(!qif::parseCents("1.234"), "amount with three decimals refused");
    check(qif::parseCents("10,000,000,000,000.00") == 1'000'000'000'000'000, "$10 trillion is the largest amount");
    check(!qif::parseCents("10000000000000.01") && !qif::parseCents("-92233720368547758.08"),
          "larger amounts, and the lowest 64-bit value, refused");

    bool exact = false;
    check(qif::parseMillionths("12.345678", &exact) == 12345678 && exact, "six decimals");
    check(qif::parseMillionths("1,234") == 1234000000, "whole number with comma");
    check(qif::parseMillionths("20 1/4", &exact) == 20250000 && exact, "mixed fraction");
    check(qif::parseMillionths("5/64", &exact) == 78125 && exact, "small fraction");
    check(qif::parseMillionths("1/3", &exact) == 333333 && !exact, "inexact fraction is rounded and flagged");
    check(qif::parseMillionths(".5") == 500000, "leading point");
    check(qif::parseMillionths("-2.5") == -2500000, "negative");
    check(qif::parseMillionths("1.2345675", &exact) == 1234568 && !exact, "seventh place rounds");
    check(!qif::parseMillionths("abc"), "text refused");

    const auto t1 = qif::parseTarget("Auto:Fuel/Vacation");
    check(t1.category == "Auto:Fuel" && t1.tag == "Vacation" && !t1.isTransfer(), "category with tag");
    const auto t2 = qif::parseTarget("[Savings]/Gift");
    check(t2.transferAccount == "Savings" && t2.tag == "Gift" && t2.category.empty(), "transfer with tag");
    check(qif::parseTarget("--Split--").empty(), "split marker is no target");
    check(qif::parseTarget("/OnlyTag").tag == "OnlyTag", "tag without category");

    check(qif::fromWindows1252("Caf\xE9 \x96 \x92s") == "Caf\xC3\xA9 \xE2\x80\x93 \xE2\x80\x99s",
          "Windows-1252 becomes UTF-8");
}

void testFile()
{
    const std::string text = crlf({
        "!Type:Tag", "NVacation", "DTrips away", "^",
        "!Type:Cat", "NAuto:Fuel", "DGas", "E", "^", "NSalary", "I", "T", "RW-2 Salary", "^",
        "!Option:AutoSwitch",
        "!Account", "NChecking", "TBank", "^", "NBrokerage", "TPort", "DTaxable", "^", "NCard", "TCCard", "L5,000.00", "^",
        "!Clear:AutoSwitch", "!Option:AutoSwitch",
        "!Account", "NChecking", "TBank", "^",
        "!Type:Bank ",
        "D1/ 5'04", "U-1,250.00", "T-1,250.00", "CX", "N1001", "PCorner Grocery", "MWeekly", "LGroceries/Vacation", "^",
        "D2/ 1'04", "T2,000.00", "C*", "PEmployer", "L--Split--",
        "SSalary", "EGross", "$2,500.00", "STaxes:Federal", "$-400.00", "S[Brokerage]", "E401k", "$-100.00", "^",
        "D2/ 2'04", "T-50.00", "P**VOID**Nobody", "L[Card]", "^",
        "!Account", "NBrokerage", "TInvst", "^",
        "!Type:Invst",
        "D3/ 1'04", "NBuy", "YIndex Fund", "I20 1/4", "Q100", "U2,029.95", "T2,029.95", "O4.95", "CR", "^",
        "D3/ 2'04", "NXIn", "PFrom checking", "L[Checking]", "$100.00", "U100.00", "T100.00", "^",
        "D3/ 3'04", "NStkSplit", "YIndex Fund", "Q2", "^",
        "!Type:Security", "NIndex Fund", "SIDX", "TMutual Fund", "GGrowth", "^",
        "!Type:Prices", "\"IDX\",20 1/4,\" 3/ 1'04\"", "^", "\"IDX\",,\" 3/ 2'04\"", "^", "\"IDX\",21.125,\" 3/ 3/99\"", "^",
        "!Type:Memorized", "KP", "PCorner Grocery", "T-75.00", "LGroceries", "^",
        "!Type:Bank", "D4/ 1'04", "T-1.00", "LFees", "ZOdd", "^",
        "D99/99'99", "T-1.00", "^",
    });

    const qif::File file = qif::parse(text);

    check(file.tags.size() == 1 && file.tags[0].name == "Vacation" && file.tags[0].description == "Trips away", "tag");
    check(file.categories.size() == 2, "categories");
    check(!file.categories[0].income && file.categories[1].income && file.categories[1].taxRelated
              && file.categories[1].taxLine == "W-2 Salary",
          "category kinds and tax line");
    check(file.accounts.size() == 3, "each account once");
    check(file.accounts[1].type == "Port", "the list's investment type wins over the register's");
    check(file.accounts[1].description == "Taxable" && file.accounts[2].creditLimitCents == 500000,
          "account details from the list");

    check(file.transactions.size() == 8, "all transactions read, including the unreadable ones");
    const qif::Transaction& grocery = file.transactions[0];
    check(grocery.account == "Checking" && grocery.accountType == "Bank", "transaction's account");
    check(grocery.date == 2004y / January / 5 && grocery.cents == -125000 && grocery.cleared == 'X'
              && grocery.number == "1001" && grocery.payee == "Corner Grocery" && grocery.memo == "Weekly",
          "bank fields");
    check(grocery.target.category == "Groceries" && grocery.target.tag == "Vacation", "category and tag");
    check(grocery.source.line > 0 && grocery.source.text.starts_with("D1/ 5'04\nU-1,250.00"), "source text kept");

    const qif::Transaction& pay = file.transactions[1];
    check(pay.splits.size() == 3, "three split lines");
    check(pay.splits[0].target.category == "Salary" && pay.splits[0].memo == "Gross" && pay.splits[0].cents == 250000,
          "first split line");
    check(pay.splits[1].memo.empty() && pay.splits[1].cents == -40000, "split line without a memo");
    check(pay.splits[2].target.transferAccount == "Brokerage" && pay.splits[2].cents == -10000,
          "transfer inside a split");
    check(pay.target.empty(), "--Split-- is not a category");

    check(file.transactions[2].target.transferAccount == "Card", "plain transfer");

    const qif::Transaction& buy = file.transactions[3];
    check(buy.account == "Brokerage" && buy.accountType == "Invst" && buy.action == "Buy" && buy.security == "Index Fund"
              && buy.price == 20250000 && buy.quantity == 100000000 && buy.cents == 202995
              && buy.commissionCents == 495 && buy.cleared == 'R',
          "investment purchase");
    check(file.transactions[4].action == "XIn" && file.transactions[4].transferCents == 10000
              && file.transactions[4].target.transferAccount == "Checking",
          "cash moved into an investment account");
    check(file.transactions[5].action == "StkSplit" && file.transactions[5].quantity == 2000000, "stock split ratio");

    check(file.securities.size() == 1 && file.securities[0].symbol == "IDX" && file.securities[0].goal == "Growth",
          "security");
    check(file.prices.size() == 3, "prices, including a blank one");
    check(file.prices[0].price == 20250000 && file.prices[0].date == 2004y / March / 1, "fraction price");
    check(!file.prices[1].price, "blank price kept as blank");
    check(file.prices[2].price == 21125000 && file.prices[2].date == 1999y / March / 3, "decimal price, 1900s date");

    check(file.memorized.size() == 1 && file.memorized[0].kind == 'P'
              && file.memorized[0].transaction.payee == "Corner Grocery",
          "memorized payee");

    // Problems are reported, not hidden.
    bool unknownField = false, badDate = false;
    for (const qif::Problem& p : file.problems) {
        unknownField = unknownField || (p.kind.starts_with("Unknown field") && p.detail == "Z in Bank");
        badDate = badDate || (p.kind == "Unreadable date" && p.detail == "99/99'99");
    }
    check(unknownField, "an unknown field is reported");
    check(badDate, "an unreadable date is reported");
    check(file.problems.size() == 3, "only those problems (plus the missing date)");
}

} // namespace

int main()
{
    testPieces();
    testFile();
    if (failures == 0)
        std::cout << "All QIF tests passed\n";
    return failures == 0 ? 0 : 1;
}

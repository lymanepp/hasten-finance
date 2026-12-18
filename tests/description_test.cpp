// SPDX-License-Identifier: GPL-3.0-or-later
// The fixed cleanup of bank descriptions (docs/PLAN.md, phase 4). Every
// description here is made up, in the shapes banks send.
#include "core/description.h"

#include <iostream>
#include <string>

namespace {

int failures = 0;

void expect(const std::string& actual, const std::string& expected, const std::string& what)
{
    if (actual != expected) {
        ++failures;
        std::cerr << "FAILED: " << what << ": got \"" << actual << "\", expected \"" << expected << "\"\n";
    }
}

void cleans(const char* bank, const char* expected)
{
    expect(core::cleanDescription(bank), expected, std::string("clean \"") + bank + '"');
}

void capitalizes(const char* text, const char* expected)
{
    expect(core::capitalizeDescription(text), expected, std::string("capitalize \"") + text + '"');
}

void names(const char* bank, const char* expected)
{
    expect(core::downloadedName(bank), expected, std::string("name \"") + bank + '"');
}

} // namespace

int main()
{
    // 1. Processors' prefixes and bank wording.
    cleans("PAYPAL *GADGETHUB SAN JOSE CA", "GADGETHUB SAN JOSE CA");
    cleans("PAYPAL*GADGETHUB", "GADGETHUB");
    cleans("PP*TUNESTREAM*Q7A1B2C3D4 NEW YORK NY", "TUNESTREAM NEW YORK NY");
    cleans("SQ *CORNER BAKERY TAMPA FL", "CORNER BAKERY TAMPA FL");
    cleans("TST*HARBOR GRILL NAPLES FL", "HARBOR GRILL NAPLES FL");
    cleans("TST* HARBOR GRILL NAPLES FL", "HARBOR GRILL NAPLES FL");
    cleans("SP MULCHMART FORT MYERS FL", "MULCHMART FORT MYERS FL");
    cleans("CTLP*SNACK VENDING TAMPA FL", "SNACK VENDING TAMPA FL");
    cleans("FH* BOAT TOURS NAPLES FL", "BOAT TOURS NAPLES FL");
    cleans("DEBIT CARD PURCHASE SWR*RiverClinic Naples FL", "RiverClinic Naples FL");
    cleans("DIRECT DEBIT CITY WATER UTILITY (Cash)", "CITY WATER UTILITY");
    cleans("DIRECT DEPOSIT ACME CORP PAYROLL (Cash)", "ACME CORP PAYROLL");
    cleans("BILL PAYMENT HOPE CHAPEL (Cash)", "HOPE CHAPEL");
    cleans("debit card purchase Corner Bakery Tampa FL", "Corner Bakery Tampa FL");
    // A prefix is only a prefix with a name after it, and only as a whole code.
    cleans("PAYPAL TRANSFER BOSTON MA", "PAYPAL TRANSFER BOSTON MA");
    cleans("SPEEDYMART 12 TAMPA FL", "SPEEDYMART 12 TAMPA FL");
    cleans("IN-N-UP BURGERS TAMPA FL", "IN-N-UP BURGERS TAMPA FL");
    cleans("SQUARE ONE CAFE", "SQUARE ONE CAFE");
    cleans("PAYPAL *", "PAYPAL *");
    cleans("DIRECT DEBIT", "DIRECT DEBIT");

    // 2. Reference codes after "*".
    cleans("SHOPMART MKTPL*7Z3K9Q2L4", "SHOPMART MKTPL");
    cleans("Shopmart.com*1Q2W3E4R5", "Shopmart.com");
    cleans("SHOPMART PRIME*8X8YY40Q3", "SHOPMART PRIME");
    cleans("TOLLWAY*ACC12345678 800-555-0199 FL", "TOLLWAY FL");
    cleans("ROBOTCO *BOTCHAT SUBSCR SAN FRANCISCO CA", "ROBOTCO *BOTCHAT SUBSCR SAN FRANCISCO CA");
    cleans("ROBOTCO* BOT SUB SAN FRANCISCO CA", "ROBOTCO* BOT SUB SAN FRANCISCO CA");
    cleans("*12345", "*12345");

    // 3. Noise: authorization, date stamps, phone and account numbers, markers.
    cleans("DEBIT CARD PURCHASE MAIN ST PHARMACY 239-555-0142 FL 110926 AUTHID:690701 (Cash)",
        "MAIN ST PHARMACY FL");
    cleans("DEBIT CARD PURCHASE LAKE CLINIC NAPLES FL 120726 AUTHID:160198 (Cash)", "LAKE CLINIC NAPLES FL");
    cleans("GUT DOCTORS 404-5550175 GA", "GUT DOCTORS GA");
    cleans("BIGBOX STORE 8005550123 AR", "BIGBOX STORE AR");
    cleans("BIGBOX STORE 1-800-555-0123", "BIGBOX STORE");
    cleans("BIGBOX STORE (800)555-0123", "BIGBOX STORE");
    cleans("POST OFFICE 1151000539 LAUREL FL", "POST OFFICE 1151000539 LAUREL FL"); // Not a phone number
    cleans("COUNTY RECORDS LINCOLN NE - Virtual Account Number 1058", "COUNTY RECORDS LINCOLN NE");
    cleans("MUSEUM SHOP NAPLES FL Card Ending In 1234", "MUSEUM SHOP NAPLES FL");
    cleans("ROTH CONVERSION VS XXX-XXX216-1 (Cash)", "ROTH CONVERSION VS");
    cleans("TRANSFERRED FROM OVERDRAFT TRANSFER VS. X93-919554-1 DIRECT DEBIT (Cash)",
        "TRANSFERRED FROM OVERDRAFT TRANSFER VS. DIRECT DEBIT");
    cleans("TRANSFERRED FROM OVERDRAFT TRANSFER VS. XXX-XXX554-1 DIRECT DEBIT (Cash)",
        "TRANSFERRED FROM OVERDRAFT TRANSFER VS. DIRECT DEBIT");
    cleans("TRANSFERRED TO VS 123-456789-1 CONTRIBUTION (Cash)", "TRANSFERRED TO VS CONTRIBUTION");
    cleans("CARD PAYMENT ****4321 THANK YOU", "CARD PAYMENT THANK YOU");
    cleans("GROCER 12/07 AUTH 123456", "GROCER");
    cleans("GROCER AUTH 110926", "GROCER");
    cleans("GROCER 12/07/26", "GROCER");
    cleans("GROCER 12-07-2026", "GROCER");
    cleans("DIVIDEND RECEIVED GOVT MONEY MARKET (ABCXX) (Cash)", "DIVIDEND RECEIVED GOVT MONEY MARKET (ABCXX)");
    cleans("INTEREST (Margin)", "INTEREST");
    // Store numbers, ZIP codes and numbers that can't be dates stay.
    cleans("WAREHOUSE CLUB #0351 FORT MYERS FL", "WAREHOUSE CLUB #0351 FORT MYERS FL");
    cleans("WAREHOUSE CLUB 004857", "WAREHOUSE CLUB 004857");
    cleans("WAREHOUSE CLUB 134857", "WAREHOUSE CLUB 134857");
    cleans("GARDEN CENTER 33914-1234", "GARDEN CENTER 33914-1234");
    cleans("XXL OUTFITTERS", "XXL OUTFITTERS");
    cleans("BOXMART200015419816822 BENTONVILLE AR", "BOXMART200015419816822 BENTONVILLE AR");
    // The first word always stays, even when it looks like noise.
    cleans("8005550123", "8005550123");
    cleans("120726 STORE", "120726 STORE");
    cleans("(Cash)", "(Cash)");
    cleans("AUTHID:123", "AUTHID:123");

    // Spaces, and what to do when nothing would be left.
    cleans("  CORNER   BAKERY\tTAMPA  FL ", "CORNER BAKERY TAMPA FL");
    cleans("", "");
    cleans("   ", "");

    // Edge cases: nothing non-blank ever comes back empty.
    cleans("DEBIT CARD PURCHASE PAYPAL *GADGETHUB", "GADGETHUB");           // Bank wording, then processor
    cleans("DIRECT DEBIT SQ *CORNER BAKERY", "CORNER BAKERY");
    cleans("PAYPAL *DEBIT CARD PURCHASE", "DEBIT CARD PURCHASE");
    cleans("STORE 8005550123 (Cash) 110926 AUTHID:1", "STORE");              // Only noise after the first word
    cleans("STORE\t12/07\n(Cash)", "STORE");
    cleans("A\t\tB\r\nC", "A B C");
    cleans("*", "*");
    cleans("**", "**");
    cleans("A *", "A *");
    cleans("-", "-");
    cleans(",", ",");
    cleans("PAYPAL * 8005550123", "8005550123"); // Prefix goes, the first word then stays
    cleans("SP 12345", "12345");
    {
        const std::string longWord(5000, 'X');
        const std::string longText = "SQ *" + longWord + " 12/07 (Cash)";
        expect(core::cleanDescription(longText), longWord, "clean very long input");
        std::string many;
        for (int i = 0; i < 2000; ++i)
            many += "WORD ";
        many.pop_back();
        expect(core::cleanDescription(many), many, "clean many words");
    }
    for (const char* blank : {"PAYPAL *", "TST*", "(Cash)", "AUTH 123456", "AUTH", "- ,", "****", "12/07 AUTH 110926"})
        expect(core::cleanDescription(blank).empty() ? "EMPTY" : "ok", "ok", std::string("never empty \"") + blank + '"');

    // Complete labels go with their values, before standalone numbers are looked at.
    cleans("SHOP Card Ending In ****1234", "SHOP");
    cleans("SHOP Card Ending In XXXX1234", "SHOP");
    cleans("SHOP Card Ending In X1234", "SHOP");
    cleans("SHOP Virtual Account Number 110926", "SHOP");
    cleans("SHOP Account Number 12/07", "SHOP");
    cleans("SHOP Card Number 4321", "SHOP");
    names("SHOP Card Ending In ****1234", "Shop");
    names("SHOP Virtual Account Number 110926", "Shop");
    cleans("SHOP Card Ending In", "SHOP Card Ending In");      // No value: not a complete label
    cleans("SHOP Card Ending In FL", "SHOP Card Ending In FL");
    cleans("Card Ending In 1234", "Card Ending In 1234");      // Never the first word
    cleans("Card Ending In ****1234", "Card Ending In");

    // Phones split over words, only in the NANP shape.
    cleans("SHOP (800) 555-0123", "SHOP");
    cleans("SHOP 800 555 0123", "SHOP");
    cleans("SHOP 1 800 555 0123", "SHOP");
    cleans("SHOP (800) 555 0123", "SHOP");
    cleans("SHOP (800) 555-0123 FL", "SHOP FL");
    names("SHOP (800) 555-0123", "Shop");
    names("SHOP (800) 555-0123 FL", "Shop FL");
    cleans("(800) 555-0123 SHOP", "(800) 555-0123 SHOP"); // Never the first word
    // 123 can't be an area code (it starts with 1), so this is a street address and stays.
    cleans("SHOP 123 456 7890", "SHOP 123 456 7890");
    cleans("SHOP 800 155 0123", "SHOP 800 155 0123");       // Exchange can't start with 1
    cleans("SHOP 800 555 012", "SHOP 800 555 012");
    cleans("SHOP 800 555 01234", "SHOP 800 555 01234");
    // Store numbers, ZIP codes and city/state stay.
    cleans("WAREHOUSE CLUB #0351 FORT MYERS FL", "WAREHOUSE CLUB #0351 FORT MYERS FL");
    cleans("SHOP STORE 1234 FORT MYERS FL 33901", "SHOP STORE 1234 FORT MYERS FL 33901");
    cleans("SHOP 800 FORT MYERS FL", "SHOP 800 FORT MYERS FL");

    // Capitals.
    capitalizes("WAREHOUSE CLUB #0351 FORT MYERS FL", "Warehouse Club #0351 Fort Myers FL");
    capitalizes("SAM'S CLUB-WEST FT. MYERS FL", "Sam's Club-West Ft. Myers FL");
    capitalizes("SHOPMART.COM", "Shopmart.com");
    capitalizes("CAFE 7TH AVE", "Cafe 7th Ave");
    capitalizes("PIZZA PLACE OF", "Pizza Place Of");
    capitalizes("ROBOTCO* BOT SUB CA", "Robotco* Bot Sub CA");
    capitalizes("FL", "Fl"); // A state code needs a place before it
    capitalizes("GROCER (FL)", "Grocer (Fl)");
    capitalizes("Shopmart.com", "Shopmart.com");
    capitalizes("RiverClinic NAPLES FL", "RiverClinic NAPLES FL");
    capitalizes("#0351 12/07", "#0351 12/07");
    capitalizes("CAFÉ ROMA", "CAFÉ ROMA"); // Non-ASCII: left as sent

    // Both together, as the matcher and renaming rules see them.
    names("DEBIT CARD PURCHASE MAIN ST PHARMACY 239-555-0142 FL 110926 AUTHID:690701 (Cash)",
        "Main St Pharmacy FL");
    names("PP*TUNESTREAM*Q7A1B2C3D4 NEW YORK NY", "Tunestream New York NY");
    names("Shopmart.com*1Q2W3E4R5", "Shopmart.com");
    names("PAYPAL *", "Paypal *");

    if (failures != 0)
        std::cerr << failures << " failed\n";
    return failures == 0 ? 0 : 1;
}

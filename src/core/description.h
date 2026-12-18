// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>

namespace core {

// The fixed cleanup of a bank's description (docs/PLAN.md, phase 4), so one
// payee isn't dozens of near-identical names. In order, it takes off:
//   1. Bank wording and payment processors' prefixes from a fixed list:
//      "DEBIT CARD PURCHASE ", "PAYPAL *", "PP*", "SQ *", "TST*" and the like.
//   2. Reference codes after a "*": a word of letters and digits with at least
//      one digit, such as "*4K7Q2X9M3", which changes with every purchase.
//   3. Noise that never names anyone: phone numbers and masked or full
//      account numbers after the first word, and at the end authorization
//      numbers, date stamps, "Virtual Account Number 1234" and markers such
//      as "(Cash)".
// The city and state stay. Spaces are collapsed. If nothing would be left,
// the description comes back as it is, with its spaces collapsed.
std::string cleanDescription(std::string_view description);

// An ALL-CAPS description gets a capital first letter in each word only:
// "SAM'S CLUB-WEST FORT MYERS FL" becomes "Sam's Club-West Fort Myers FL". A
// final two-letter US state or territory code stays in capitals. Anything with
// a lower-case letter, or any non-ASCII character, comes back unchanged.
std::string capitalizeDescription(std::string_view description);

// What the renaming rules and the matcher see, and what a new payee is named:
// the description cleaned, then capitalized.
std::string downloadedName(std::string_view description);

} // namespace core

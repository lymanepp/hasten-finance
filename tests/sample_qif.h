// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace sample {

// A made-up 34-year Quicken export (1992 to 2026) with the shape of the
// reference file: 122 accounts of every kind, about 62,000 transactions
// with splits, tags and transfers (the largest register about 7,600 rows),
// 142 securities with 140,000 prices, and memorized payees. `scale`
// multiplies the transactions only, for the 10x speed test. The same file
// is produced on every system.
std::string generateQif(int scale = 1);

} // namespace sample

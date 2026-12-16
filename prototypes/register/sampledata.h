// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

class QSqlDatabase;

namespace sample {

// The size of the largest register in the reference file.
inline constexpr int kTransactionCount = 7600;

// Creates the throwaway schema and fills it with a made-up checking account
// covering 1992 to 2026. The same data is produced on every system.
bool generate(QSqlDatabase& db, int count = kTransactionCount);

} // namespace sample

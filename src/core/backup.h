// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/database.h"

#include <chrono>
#include <filesystem>

namespace core {

// The daily backup: the first time a ledger opens on a given day, a copy
// goes to a "Backups" folder beside it, named for the ledger and the date
// ("Personal 2026-12-17.hasten"), and only the newest `keep` of that
// ledger's daily copies are kept. Copies are told apart by the identity
// stored in each ledger, so another ledger with the same name, such as
// one created in its place, gets its own ("Personal 2026-12-17 (2).hasten").
// Returns the new copy's path, or an empty path when today's copy already
// exists.
std::filesystem::path dailyBackup(Database& db, const std::filesystem::path& ledger,
                                  std::chrono::year_month_day today, int keep = 10);

} // namespace core

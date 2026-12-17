// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/sql_files.h"

namespace core {

class Database;

// The schema version this program writes: the number of migration files in
// src/core/sql/migrations. See docs/DATABASE.md.
inline constexpr int kSchemaVersion = sql::kMigrationCount;

// Creates the schema in a new file by running every migration from the
// first, or upgrades an older file after saving a backup beside it. Refuses
// a file made by a newer version of the program.
void openSchema(Database& db);

} // namespace core

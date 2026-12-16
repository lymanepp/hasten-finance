// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace core {

class Database;

// The schema version this program writes. See docs/DATABASE.md.
inline constexpr int kSchemaVersion = 1;

// Creates the schema in a new file, or upgrades an older one after saving a
// backup beside it. Refuses a file made by a newer version of the program.
void openSchema(Database& db);

} // namespace core

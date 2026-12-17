// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/schema.h"

#include "core/database.h"

#include <string>

namespace core {

void openSchema(Database& db)
{
    db.exec("PRAGMA journal_mode = WAL");
    const auto version = static_cast<int>(db.queryInt("PRAGMA user_version"));
    if (version > kSchemaVersion)
        throw DatabaseError("This file was made by a newer version of the program.");
    if (version == kSchemaVersion)
        return;

    if (version > 0) {
        Statement backup = db.prepare(
            "VACUUM INTO (SELECT file || '.before-upgrade-' || ?1 FROM pragma_database_list WHERE name = 'main')");
        backup.bind(1, version);
        backup.run();
    }

    Transaction transaction(db);
    for (int step = version; step < kSchemaVersion; ++step) {
        const sql::File& migration = sql::kMigrations[static_cast<std::size_t>(step)];
        try {
            db.exec(migration.text);
        } catch (const DatabaseError& error) {
            throw DatabaseError(std::string(migration.name) + ": " + error.what());
        }
    }
    db.exec("PRAGMA user_version = " + std::to_string(kSchemaVersion));
    transaction.commit();
}

} // namespace core

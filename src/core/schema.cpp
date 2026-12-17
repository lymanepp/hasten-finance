// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/schema.h"

#include "core/database.h"

#include <filesystem>
#include <string>

namespace core {

void openSchema(Database& db)
{
    const auto version = static_cast<int>(db.queryInt("PRAGMA user_version"));
    if (version > kSchemaVersion)
        throw DatabaseError("This file was made by a newer version of the program.");
    const auto id = db.queryInt("PRAGMA application_id");
    const bool fresh = version == 0 && id == 0 && !db.inspecting()
                       && db.queryInt("SELECT count(*) FROM sqlite_schema") == 0;
    // V1 predates the application ID. Check its distinctive ledger objects
    // before making any persistent change, including switching journal mode.
    if (!fresh) {
        if (version < 1 || id != (version == 1 ? 0 : 0x4873746e)
            || db.queryInt("SELECT count(*) FROM sqlite_schema WHERE "
                           "(type='table' AND name IN ('txn','split','invest_action','import_file','session_state',"
                           "'txn_search','review','change_log')) OR "
                           "(type='view' AND name IN ('violations','violations_all'))") != 10)
            throw DatabaseError("This is not a recognized Hasten database.");
    }
    if (db.inspecting())
        return; // Versions 1 and 2 have the same inspection queries.
    db.exec("PRAGMA journal_mode = WAL");
    if (version == kSchemaVersion)
        return;

    if (version > 0) {
        // Finish the catalog query before VACUUM opens its own transaction.
        std::string path;
        {
            Statement main = db.prepare("SELECT file FROM pragma_database_list WHERE name = 'main'");
            if (!main.step() || main.text(0).empty())
                throw DatabaseError("Cannot locate the database for the upgrade backup.");
            path = main.text(0);
        }
        Statement backup = db.prepare("VACUUM INTO ?1");
        // A backup left by an earlier attempt is kept; this one takes the next free name.
        std::string name = path + ".before-upgrade-" + std::to_string(version);
        for (int attempt = 2; std::filesystem::exists(name); ++attempt)
            name = path + ".before-upgrade-" + std::to_string(version) + "-" + std::to_string(attempt);
        backup.bind(1, name);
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

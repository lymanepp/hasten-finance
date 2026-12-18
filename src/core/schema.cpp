// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/schema.h"

#include "core/database.h"

#include <filesystem>
#include <string>
#include <vector>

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
    // A development build of version 6 kept a deleted row by one key column
    // (row_id), not its whole key (row_key): the same version, so convert
    // it in place, backed up first like an upgrade.
    const bool earlySix = version == 6
                          && db.queryInt("SELECT count(*) FROM pragma_table_info('outside_delete') WHERE name = 'row_id'") > 0;
    if (version == kSchemaVersion && !earlySix)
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
    if (earlySix) {
        // Its records of rows with a two-column key lost the second column:
        // keep each as covering every row with that first one ("*").
        db.exec("CREATE TEMP TABLE early_outside_delete AS SELECT table_name, CASE WHEN table_name IN "
                "('price', 'split_tag', 'memorized_line_tag') THEN json_array(row_id, '*') ELSE json_array(row_id) END "
                "AS row_key, group_id FROM outside_delete");
        std::vector<std::string> triggers;
        {
            Statement query = db.prepare("SELECT name FROM sqlite_schema WHERE type = 'trigger' AND tbl_name <> "
                                         "'outside_delete' AND name GLOB '*_outside_delete'");
            while (query.step())
                triggers.push_back(query.text(0));
        }
        for (const auto& name : triggers)
            db.exec("DROP TRIGGER \"" + name + "\"");
        db.exec("DROP TABLE outside_delete");
        db.exec(sql::kMigrations[5].text);
        db.exec("INSERT INTO outside_delete SELECT * FROM early_outside_delete; DROP TABLE early_outside_delete");
    }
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

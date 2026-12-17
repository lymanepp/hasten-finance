// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/import_file.h"
#include "core/sha256.h"

namespace core {

ImportResult writeImport(const StagedFile& staged, const qif::File& file,
                         const std::filesystem::path& source, std::string_view bytes)
{
    if (file.accounts.empty() && file.transactions.empty())
        throw std::runtime_error("The QIF file has no accounts or transactions.");
    Database db(utf8Path(staged.path()));
    Ledger ledger(db);
    auto result = importQif(ledger, file, utf8Path(source.filename()), sha256Hex(bytes));
    if (db.queryInt("PRAGMA wal_checkpoint(TRUNCATE)") != 0)
        throw DatabaseError("Unable to checkpoint the imported database");
    return result;
}

} // namespace core

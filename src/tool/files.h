// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/import_file.h"

using core::readBytes;
using core::StagedFile;

inline void checkReportPath(const std::filesystem::path& output, const std::string& database,
                            const std::string& qif, const std::string& balances, const std::string& portfolio)
{
    namespace fs = std::filesystem;
    const auto real = fs::canonical(database).string();
    const auto target = fs::weakly_canonical(fs::absolute(output));
    for (const auto& input : {database, qif, balances, portfolio, real + "-wal", real + "-shm", real + "-journal",
                              database + "-wal", database + "-shm", database + "-journal"}) {
        if (!input.empty() && (target == fs::weakly_canonical(fs::absolute(input))
                               || (fs::exists(output) && fs::exists(input) && fs::equivalent(output, input))))
            throw std::runtime_error("Report destination conflicts with an input or SQLite sidecar");
    }
}

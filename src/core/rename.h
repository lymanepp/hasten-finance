// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace core {

class Database;

// One row of rename_rule (decision 6 in docs/DATABASE.md).
struct RenameRule {
    std::string pattern;
    bool exact = false; // false: matches the start of the name
    std::string payee;
    std::optional<std::int64_t> categoryId;
};

// What a download is called once the rules have run.
struct Renamed {
    std::string payee;
    std::optional<std::int64_t> categoryId;
    bool byRule = false; // false: no rule matched and payee is the downloaded name
};

std::vector<RenameRule> loadRenameRules(Database& db);

// Applies the rules to downloadedName(description). Case-insensitive (ASCII,
// as SQLite's NOCASE). An exact match beats any start match; among start
// matches the longest pattern wins. With no rule, the payee is the downloaded
// name itself and there is no category.
Renamed renameDownload(const std::vector<RenameRule>& rules, std::string_view description);
Renamed renameDownload(Database& db, std::string_view description);

} // namespace core

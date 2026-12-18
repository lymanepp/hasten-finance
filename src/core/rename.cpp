// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/rename.h"

#include "core/database.h"
#include "core/description.h"

#include <cstddef>

namespace core {
namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool sameStart(std::string_view text, std::string_view pattern)
{
    if (pattern.size() > text.size())
        return false;
    for (std::size_t i = 0; i < pattern.size(); ++i)
        if (lower(text[i]) != lower(pattern[i]))
            return false;
    return true;
}

} // namespace

std::vector<RenameRule> loadRenameRules(Database& db)
{
    std::vector<RenameRule> rules;
    Statement query = db.prepare("SELECT pattern, match_kind, payee, category_id FROM rename_rule ORDER BY id");
    while (query.step())
        rules.push_back({query.text(0), query.text(1) == "exact", query.text(2), query.optionalInteger(3)});
    return rules;
}

Renamed renameDownload(const std::vector<RenameRule>& rules, std::string_view description)
{
    const std::string name = downloadedName(description);
    const RenameRule* best = nullptr;
    for (const RenameRule& rule : rules) {
        if (rule.exact) {
            if (rule.pattern.size() == name.size() && sameStart(name, rule.pattern)) {
                best = &rule;
                break;
            }
        } else if (sameStart(name, rule.pattern) &&
                   (!best || (!best->exact && rule.pattern.size() > best->pattern.size()))) {
            best = &rule;
        }
    }
    if (!best)
        return {name, std::nullopt, false};
    return {best->payee, best->categoryId, true};
}

Renamed renameDownload(Database& db, std::string_view description)
{
    return renameDownload(loadRenameRules(db), description);
}

} // namespace core

// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/backup.h"
#include "core/import_file.h"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

namespace core {
namespace {
std::filesystem::path fromUtf8(const std::string& text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// "<stem> YYYY-MM-DD.hasten" for this ledger, and nothing else: another
// ledger whose name starts the same way doesn't match.
bool isDailyCopy(const std::string& name, const std::string& stem)
{
    if (name.size() != stem.size() + 18 || name.compare(0, stem.size(), stem) != 0 || name[stem.size()] != ' ')
        return false;
    const std::string date = name.substr(stem.size() + 1, 10);
    for (std::size_t i = 0; i < date.size(); ++i)
        if (i == 4 || i == 7 ? date[i] != '-' : date[i] < '0' || date[i] > '9')
            return false;
    return name.compare(stem.size() + 11, 7, ".hasten") == 0;
}
} // namespace

std::filesystem::path dailyBackup(Database& db, const std::filesystem::path& ledger,
                                  std::chrono::year_month_day today, int keep)
{
    namespace fs = std::filesystem;
    const fs::path folder = ledger.parent_path() / "Backups";
    fs::create_directories(folder);
    const std::string stem = utf8Path(ledger.stem());
    const std::string date = std::format("{:04}-{:02}-{:02}", static_cast<int>(today.year()),
                                         static_cast<unsigned>(today.month()), static_cast<unsigned>(today.day()));
    const fs::path copy = folder / fromUtf8(stem + ' ' + date + ".hasten");
    fs::path made;
    if (!fs::exists(copy)) {
        // Built under a temporary name and renamed, so a copy that exists is complete.
        fs::path partial = copy;
        partial += ".partial";
        fs::remove(partial);
        db.prepare("VACUUM INTO ?1").bind(1, utf8Path(partial)).run();
        fs::rename(partial, copy);
        made = copy;
    }
    // Dates sort as text, so the newest copies are last.
    std::vector<std::string> copies;
    for (const auto& entry : fs::directory_iterator(folder))
        if (entry.is_regular_file() && isDailyCopy(utf8Path(entry.path().filename()), stem))
            copies.push_back(utf8Path(entry.path().filename()));
    std::sort(copies.begin(), copies.end());
    for (std::size_t i = 0; i + static_cast<std::size_t>(keep) < copies.size(); ++i)
        fs::remove(folder / fromUtf8(copies[i]));
    return made;
}

} // namespace core

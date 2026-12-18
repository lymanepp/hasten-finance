// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/backup.h"
#include "core/import_file.h"

#include <algorithm>
#include <optional>
#include <format>
#include <string>
#include <vector>

namespace core {
namespace {
std::filesystem::path fromUtf8(const std::string& text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// "<stem> YYYY-MM-DD.hasten", or "<stem> YYYY-MM-DD (n).hasten" when two
// ledgers share a name: the date, or empty if the name isn't a daily copy
// of a ledger with this name. Another ledger whose name starts the same way
// doesn't match.
std::string dailyCopyDate(const std::string& name, const std::string& stem)
{
    if (name.size() < stem.size() + 18 || name.compare(0, stem.size(), stem) != 0 || name[stem.size()] != ' ')
        return {};
    const std::string date = name.substr(stem.size() + 1, 10);
    for (std::size_t i = 0; i < date.size(); ++i)
        if (i == 4 || i == 7 ? date[i] != '-' : date[i] < '0' || date[i] > '9')
            return {};
    std::string rest = name.substr(stem.size() + 11);
    if (!rest.ends_with(".hasten"))
        return {};
    rest.resize(rest.size() - 7);
    if (rest.empty())
        return date;
    // " (n)"
    if (rest.size() < 4 || rest.compare(0, 2, " (") != 0 || rest.back() != ')')
        return {};
    for (std::size_t i = 2; i + 1 < rest.size(); ++i)
        if (rest[i] < '0' || rest[i] > '9')
            return {};
    return date;
}

// Which ledger a file is: its identity, "" for a ledger from before
// identities (taken to be the ledger with its name), or nullopt for a file
// that isn't a readable ledger, which is left alone.
std::optional<std::string> identityOf(const std::filesystem::path& file)
{
    try {
        Database db(utf8Path(file), Database::Mode::Inspect);
        if (!db.queryInt("SELECT count(*) FROM sqlite_schema WHERE name = 'ledger_identity'"))
            return std::string();
        auto query = db.prepare("SELECT uuid FROM ledger_identity");
        return query.step() ? query.text(0) : std::string();
    } catch (const std::exception&) {
        return std::nullopt;
    }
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
    const std::string self = [&] {
        auto query = db.prepare("SELECT uuid FROM ledger_identity");
        return query.step() ? query.text(0) : std::string();
    }();
    const auto ours = [&](const fs::path& file) {
        const auto identity = identityOf(file);
        return identity && (identity->empty() || *identity == self);
    };

    // Today's copy, unless this ledger has one: another ledger with the same
    // name takes the next free name.
    fs::path made;
    for (int n = 1;; ++n) {
        const std::string suffix = n == 1 ? std::string() : " (" + std::to_string(n) + ")";
        const fs::path copy = folder / fromUtf8(stem + ' ' + date + suffix + ".hasten");
        if (fs::exists(copy)) {
            if (ours(copy))
                break;
            continue;
        }
        // Built under a temporary name and renamed, so a copy that exists is complete.
        fs::path partial = copy;
        partial += ".partial";
        fs::remove(partial);
        db.prepare("VACUUM INTO ?1").bind(1, utf8Path(partial)).run();
        fs::rename(partial, copy);
        made = copy;
        break;
    }

    // This ledger's copies, oldest first (dates sort as text), keeping the
    // newest `keep`. Another ledger's are left alone.
    std::vector<std::pair<std::string, std::string>> copies; // Date, then name.
    for (const auto& entry : fs::directory_iterator(folder)) {
        if (!entry.is_regular_file())
            continue;
        const std::string name = utf8Path(entry.path().filename());
        const std::string day = dailyCopyDate(name, stem);
        if (!day.empty() && ours(entry.path()))
            copies.emplace_back(day, name);
    }
    std::sort(copies.begin(), copies.end());
    for (std::size_t i = 0; i + static_cast<std::size_t>(keep) < copies.size(); ++i)
        fs::remove(folder / fromUtf8(copies[i].second));
    return made;
}

} // namespace core

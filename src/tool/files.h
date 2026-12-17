// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <random>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

inline std::string readBytes(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("Can't read " + path);
    std::stringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

// Reserve a private staging name on the destination filesystem. Only a
// completed, closed file is ever published at the requested location.
class StagedFile {
public:
    explicit StagedFile(const std::filesystem::path& destination) : destination_(destination)
    {
        std::random_device random;
        directory_ = destination.parent_path() / (".hasten-" + std::to_string(random()));
        if (!std::filesystem::create_directory(directory_))
            throw std::runtime_error("Cannot reserve a staging directory");
    }
    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;
    ~StagedFile()
    {
        std::error_code ignored;
        std::filesystem::remove_all(directory_, ignored);
    }
    std::filesystem::path path() const { return directory_ / "output"; }
    void publishNewDatabase() const
    {
        // Linking fails atomically if another writer claimed the name.
        for (const char* suffix : {"-wal", "-shm", "-journal"}) {
            if (std::filesystem::exists(destination_.string() + suffix))
                throw std::runtime_error("Existing SQLite sidecar at destination");
        }
        std::filesystem::create_hard_link(path(), destination_);
    }
    void publishReport() const { std::filesystem::rename(path(), destination_); }

private:
    std::filesystem::path destination_, directory_;
};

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

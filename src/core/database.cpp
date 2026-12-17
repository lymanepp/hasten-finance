// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/database.h"

#include <sqlite3.h>

namespace core {

Database::Database(const std::string& path, Mode mode) : inspecting_(mode == Mode::Inspect)
{
    const int flags = SQLITE_OPEN_EXRESCODE | (inspecting_ ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    if (sqlite3_open_v2(path.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
        const std::string message = db_ ? sqlite3_errmsg(db_) : "out of memory";
        sqlite3_close(db_);
        db_ = nullptr;
        throw DatabaseError("Can't open " + path + ": " + message);
    }
    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> guard(db_, sqlite3_close_v2);
    sqlite3_busy_timeout(db_, 5000);
    exec("PRAGMA foreign_keys = ON");
    // 64 MB of page cache, so a 30-year file stays in memory once read. The
    // default 2 MB made reports read the same pages over and over.
    exec("PRAGMA cache_size = -65536");
    if (inspecting_)
        exec("BEGIN"); // Keep every inspection query on one snapshot until close.
    guard.release();
}

Database::~Database() { sqlite3_close_v2(db_); }

void Database::fail(const char* what) const
{
    throw DatabaseError(std::string(what) + ": " + sqlite3_errmsg(db_));
}

void Database::exec(std::string_view sql)
{
    const std::string text(sql);
    char* error = nullptr;
    if (sqlite3_exec(db_, text.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
        const std::string message = error ? error : sqlite3_errmsg(db_);
        sqlite3_free(error);
        throw DatabaseError(message);
    }
}

Statement Database::prepare(std::string_view sql) { return Statement(*this, sql); }
std::int64_t Database::lastInsertId() const { return sqlite3_last_insert_rowid(db_); }
int Database::changes() const { return sqlite3_changes(db_); }

std::int64_t Database::queryInt(std::string_view sql)
{
    Statement statement(*this, sql);
    if (!statement.step())
        throw DatabaseError("No result: " + std::string(sql));
    return statement.integer(0);
}

Statement::Statement(Database& db, std::string_view sql)
    : db_(&db)
{
    if (sqlite3_prepare_v3(db.handle(), sql.data(), static_cast<int>(sql.size()),
                           SQLITE_PREPARE_PERSISTENT, &stmt_, nullptr) != SQLITE_OK)
        db.fail("Bad SQL");
}

Statement::~Statement() { sqlite3_finalize(stmt_); }

Statement::Statement(Statement&& other) noexcept
    : db_(other.db_), stmt_(other.stmt_)
{
    other.stmt_ = nullptr;
}

Statement& Statement::bind(int index, std::int64_t value)
{
    if (sqlite3_bind_int64(stmt_, index, value) != SQLITE_OK)
        db_->fail("Bind");
    return *this;
}

Statement& Statement::bind(int index, std::string_view value)
{
    if (sqlite3_bind_text64(stmt_, index, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8) != SQLITE_OK)
        db_->fail("Bind");
    return *this;
}

Statement& Statement::bind(int index, std::nullptr_t)
{
    if (sqlite3_bind_null(stmt_, index) != SQLITE_OK)
        db_->fail("Bind");
    return *this;
}

bool Statement::step()
{
    const int result = sqlite3_step(stmt_);
    if (result == SQLITE_ROW)
        return true;
    if (result == SQLITE_DONE)
        return false;
    const std::string message = sqlite3_errmsg(db_->handle());
    sqlite3_reset(stmt_);
    throw DatabaseError(message);
}

void Statement::run()
{
    while (step()) {
    }
    reset();
}

void Statement::reset()
{
    sqlite3_reset(stmt_);
    sqlite3_clear_bindings(stmt_);
}

bool Statement::isNull(int column) const { return sqlite3_column_type(stmt_, column) == SQLITE_NULL; }
std::int64_t Statement::integer(int column) const { return sqlite3_column_int64(stmt_, column); }

std::string Statement::text(int column) const
{
    const auto* data = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, column));
    return data ? std::string(data, static_cast<std::size_t>(sqlite3_column_bytes(stmt_, column))) : std::string();
}

std::optional<std::int64_t> Statement::optionalInteger(int column) const
{
    return isNull(column) ? std::nullopt : std::optional(integer(column));
}

Transaction::Transaction(Database& db)
    : db_(db)
{
    db_.exec("BEGIN IMMEDIATE");
}

Transaction::~Transaction()
{
    if (!done_) {
        try {
            db_.exec("ROLLBACK");
        } catch (const DatabaseError&) { // Already rolled back by SQLite.
        }
    }
}

void Transaction::commit()
{
    db_.exec("COMMIT");
    done_ = true;
}

} // namespace core

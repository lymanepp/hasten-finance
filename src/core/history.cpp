// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/history.h"

#include <algorithm>
#include <stdexcept>

namespace core {
namespace {

// The tables the edit history logs, the only ones a replay may change.
const char* const kLogged[] = {"account", "category", "feed_match", "invest", "memorized_line", "memorized_line_tag",
                               "memorized_payee", "price", "reconciliation", "review", "security", "split",
                               "split_tag", "tag", "txn"};

std::string quoted(const std::string& name)
{
    std::string text = "\"";
    for (const char c : name)
        text += c == '"' ? std::string("\"\"") : std::string(1, c);
    return text + "\"";
}

// The value of a JSON object's key, keeping its SQL type.
std::string field(int parameter, const std::string& key)
{
    std::string path = "'$.\"";
    for (const char c : key) {
        if (c == '\'')
            path += "''";
        else if (c == '"' || c == '\\')
            path += std::string("\\") + c;
        else
            path += c;
    }
    return "json_extract(?" + std::to_string(parameter) + ", " + path + "\"')";
}

std::vector<std::string> keys(Database& db, const std::string& json)
{
    std::vector<std::string> result;
    auto query = db.prepare("SELECT key FROM json_each(?1)");
    query.bind(1, json);
    while (query.step())
        result.push_back(query.text(0));
    return result;
}

std::vector<std::string> primaryKey(Database& db, const std::string& table)
{
    std::vector<std::pair<std::int64_t, std::string>> columns;
    auto query = db.prepare("SELECT pk, name FROM pragma_table_info(?1) WHERE pk > 0");
    query.bind(1, table);
    while (query.step())
        columns.emplace_back(query.integer(0), query.text(1));
    std::sort(columns.begin(), columns.end());
    std::vector<std::string> names;
    for (auto& column : columns)
        names.push_back(std::move(column.second));
    if (names.empty())
        throw std::runtime_error("The edit history names a table without a key: " + table);
    return names;
}

// "pk = the key's value in parameter n" for each key column.
std::string locate(const std::vector<std::string>& key, int parameter)
{
    std::string where;
    for (const auto& column : key)
        where += (where.empty() ? "" : " AND ") + quoted(column) + " IS " + field(parameter, column);
    return where;
}

struct Change {
    std::string table, action, before, after;
};

std::vector<Change> changesOf(Database& db, std::int64_t group)
{
    std::vector<Change> changes;
    auto query = db.prepare("SELECT table_name, action, ifnull(before, ''), ifnull(after, '') FROM change_log "
                            "WHERE group_id = ?1 ORDER BY id");
    query.bind(1, group);
    while (query.step())
        changes.push_back({query.text(0), query.text(1), query.text(2), query.text(3)});
    return changes;
}

// Something an action changed has been changed since outside the history,
// as by an import, or is gone: putting it back would lose that.
struct Conflict : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void checkTable(const std::string& table)
{
    if (std::find(std::begin(kLogged), std::end(kLogged), table) == std::end(kLogged))
        throw std::runtime_error("The edit history names a table it doesn't log: " + table);
}

// Whether the row `json` names has the values `json` gives for `columns`.
bool matches(Database& db, const std::string& table, const std::vector<std::string>& key,
             const std::vector<std::string>& columns, const std::string& json)
{
    std::string where = locate(key, 1);
    for (const auto& column : columns)
        where += " AND " + quoted(column) + " IS " + field(1, column);
    auto query = db.prepare("SELECT EXISTS (SELECT 1 FROM " + quoted(table) + " WHERE " + where + ")");
    query.bind(1, json);
    return query.step() && query.integer(0) != 0;
}

// The columns one logged update changed.
std::vector<std::string> changed(Database& db, const std::string& from, const std::string& to)
{
    std::vector<std::string> result;
    for (const auto& column : keys(db, to)) {
        auto query = db.prepare("SELECT " + field(1, column) + " IS " + field(2, column));
        query.bind(1, from).bind(2, to);
        if (query.step() && query.integer(0) == 0)
            result.push_back(column);
    }
    return result;
}

// Makes the row `from` describes (or none) into the one `to` describes (or
// none), checking first that it's as `from` says: a later change outside the
// history is never overwritten. An update writes only the columns the action
// changed. `cascaded` says the row was there when the replay began, so if
// it's gone, a deletion earlier in this replay took it with it.
void apply(Database& db, const std::string& table, const std::string& from, const std::string& to, bool cascaded)
{
    checkTable(table);
    const auto key = primaryKey(db, table);
    if (to.empty()) {
        if (!matches(db, table, key, {}, from)) {
            if (cascaded)
                return;
            throw Conflict("it's no longer in the ledger");
        }
        if (!matches(db, table, key, keys(db, from), from))
            throw Conflict("it has been changed since");
        db.prepare("DELETE FROM " + quoted(table) + " WHERE " + locate(key, 1)).bind(1, from).run();
        return;
    }
    const auto columns = keys(db, to);
    if (from.empty()) {
        std::string names, values;
        for (const auto& column : columns) {
            names += (names.empty() ? "" : ", ") + quoted(column);
            values += (values.empty() ? "" : ", ") + field(1, column);
        }
        db.prepare("INSERT INTO " + quoted(table) + " (" + names + ") VALUES (" + values + ")").bind(1, to).run();
        return;
    }
    if (!matches(db, table, key, {}, from))
        throw Conflict("it's no longer in the ledger");
    const auto columns2 = changed(db, from, to);
    if (columns2.empty() || matches(db, table, key, columns2, to))
        return; // Already so, as when a parent category's kind carried to it.
    if (!matches(db, table, key, columns2, from))
        throw Conflict("it has been changed since");
    std::string set;
    for (const auto& column : columns2)
        set += (set.empty() ? "" : ", ") + quoted(column) + " = " + field(2, column);
    db.prepare("UPDATE " + quoted(table) + " SET " + set + " WHERE " + locate(key, 1)).bind(1, from).bind(2, to).run();
}

// Replays changes, `from` to `to` each, in order. A change the schema
// refuses at its turn, such as a subcategory's kind before its parent's,
// waits for the others and is tried again; one still refused when nothing
// else can go in is the replay's error. Throws, with the write rolled back.
void replay(Database& db, const std::vector<std::pair<std::string, std::pair<std::string, std::string>>>& changes,
            const std::string& verb)
{
    // Rows a deletion expects that are there now: one gone later was taken
    // by a deletion in this replay.
    std::vector<bool> present;
    for (const auto& [table, states] : changes) {
        checkTable(table);
        present.push_back(states.second.empty() && matches(db, table, primaryKey(db, table), {}, states.first));
    }
    std::vector<std::size_t> waiting(changes.size());
    for (std::size_t i = 0; i < waiting.size(); ++i)
        waiting[i] = i;
    while (!waiting.empty()) {
        std::vector<std::size_t> refused;
        std::string reason;
        for (const auto i : waiting) {
            const auto& [table, states] = changes[i];
            try {
                apply(db, table, states.first, states.second, present[i]);
            } catch (const Conflict& conflict) {
                throw std::runtime_error("This can't be " + verb + ": a " + table + " it changed " + conflict.what()
                                         + ", as by an import or a download.");
            } catch (const DatabaseError& error) {
                refused.push_back(i);
                if (reason.empty())
                    reason = error.what();
            }
        }
        if (refused.size() == waiting.size())
            throw std::runtime_error("This can't be " + verb + ": " + reason);
        waiting = std::move(refused);
    }
}

std::string text(Database& db, const std::string& json, const char* key)
{
    auto query = db.prepare("SELECT ifnull(json_extract(?1, ?2), '')");
    query.bind(1, json).bind(2, std::string("$.") + key);
    return query.step() ? query.text(0) : std::string();
}

std::optional<HistoryStep> step(Database& db, std::optional<std::int64_t> group)
{
    if (!group)
        return std::nullopt;
    HistoryStep result;
    result.group = *group;
    const auto changes = changesOf(db, *group);
    const auto note = [&](std::int64_t txn) {
        if (txn && std::find(result.transactions.begin(), result.transactions.end(), txn) == result.transactions.end())
            result.transactions.push_back(txn);
    };
    for (const auto& change : changes) {
        const std::string& state = change.after.empty() ? change.before : change.after;
        if (change.table == "txn") {
            note(std::stoll(text(db, state, "id")));
        } else if (change.table == "split" || change.table == "invest" || change.table == "review"
                   || change.table == "feed_match") {
            for (const auto* json : {&change.before, &change.after})
                if (!json->empty() && !text(db, *json, "txn_id").empty())
                    note(std::stoll(text(db, *json, "txn_id")));
        }
    }
    // Named by its first transaction, or else its first change.
    const auto first = std::find_if(changes.begin(), changes.end(), [](const Change& c) { return c.table == "txn"; });
    if (first != changes.end()) {
        const std::string& state = first->after.empty() ? first->before : first->after;
        const std::string payee = text(db, state, "payee");
        const std::string name = (payee.empty() ? std::string("(no payee)") : payee) + ", " + text(db, state, "date");
        result.description = first->action == "insert"   ? "new transaction " + name
                             : first->action == "delete" ? "deleted transaction " + name
                                                         : "change to " + name;
    } else if (!result.transactions.empty()) {
        auto query = db.prepare("SELECT payee, date FROM txn WHERE id = ?1");
        query.bind(1, result.transactions.front());
        result.description = query.step()
            ? "change to " + (query.text(0).empty() ? std::string("(no payee)") : query.text(0)) + ", " + query.text(1)
            : "change";
    } else if (!changes.empty() && (changes.front().table == "category" || changes.front().table == "account"
                                    || changes.front().table == "tag" || changes.front().table == "memorized_payee")) {
        const Change& c = changes.front();
        const std::string& state = c.after.empty() ? c.before : c.after;
        const std::string kind = c.table == "memorized_payee" ? "memorized payee" : c.table;
        const std::string name = text(db, state, c.table == "memorized_payee" ? "payee" : "name");
        result.description = (c.action == "insert" ? "new " : c.action == "delete" ? "deleted " : "change to ") + kind
                             + " " + name;
    } else {
        result.description = "change";
    }
    return result;
}

std::optional<std::int64_t> undoGroup(Database& db)
{
    auto query = db.prepare("SELECT max(group_id) FROM change_log WHERE group_id NOT IN (SELECT group_id FROM undo_state)");
    return query.step() ? query.optionalInteger(0) : std::nullopt;
}

std::optional<std::int64_t> redoGroup(Database& db)
{
    auto query = db.prepare("SELECT min(group_id) FROM undo_state WHERE state = 'undone'");
    return query.step() ? query.optionalInteger(0) : std::nullopt;
}

} // namespace

std::optional<HistoryStep> nextUndo(Database& db)
{
    return step(db, undoGroup(db));
}

std::optional<HistoryStep> nextRedo(Database& db)
{
    return step(db, redoGroup(db));
}

HistoryStep undo(Ledger& ledger)
{
    auto next = nextUndo(ledger.database());
    if (!next)
        throw std::runtime_error("There's nothing to undo.");
    ledger.write([&](Database& db) {
        // Rows come back before what refers to them only in the end.
        db.exec("PRAGMA defer_foreign_keys = ON");
        auto changes = changesOf(db, next->group);
        std::reverse(changes.begin(), changes.end());
        std::vector<std::pair<std::string, std::pair<std::string, std::string>>> steps;
        for (const auto& change : changes)
            steps.push_back({change.table, {change.after, change.before}});
        replay(db, steps, "undone");
        db.prepare("INSERT INTO undo_state (group_id, state) VALUES (?1, 'undone')").bind(1, next->group).run();
    }, Ledger::Mode::Replay);
    return *next;
}

HistoryStep redo(Ledger& ledger)
{
    auto next = nextRedo(ledger.database());
    if (!next)
        throw std::runtime_error("There's nothing to redo.");
    ledger.write([&](Database& db) {
        db.exec("PRAGMA defer_foreign_keys = ON");
        std::vector<std::pair<std::string, std::pair<std::string, std::string>>> steps;
        for (const auto& change : changesOf(db, next->group))
            steps.push_back({change.table, {change.before, change.after}});
        replay(db, steps, "redone");
        db.prepare("DELETE FROM undo_state WHERE group_id = ?1").bind(1, next->group).run();
    }, Ledger::Mode::Replay);
    return *next;
}

} // namespace core

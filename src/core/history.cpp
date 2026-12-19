// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/history.h"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace core {
namespace {

// The tables the edit history logs, the only ones a replay may change.
const char* const kLogged[] = {"account", "category", "feed_account_ignore", "feed_connection", "feed_conflict", "feed_ignore", "feed_item_review", "feed_link", "feed_match", "feed_match_state",
                               "invest", "memorized_line", "memorized_line_tag",
                               "memorized_payee", "price", "reconciliation", "rename_rule", "review", "security",
                               "split", "split_tag", "tag", "txn"};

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

// Columns that change on their own, outside the history, without making a
// row a different one: a transaction's cleared status, as reconciling or a
// download sets it. Every other column of a row an update names must be as
// logged, or it's another row that took the same ID.
bool independent(const std::string& table, const std::string& column)
{
    return table == "txn" && column == "cleared";
}

// A row's identity: its table and key values, as `json` gives them.
std::string identity(Database& db, const std::string& table, const std::vector<std::string>& key, const std::string& json)
{
    std::string values;
    for (const auto& column : key)
        values += (values.empty() ? "" : ", ") + field(1, column);
    auto query = db.prepare("SELECT json_array(" + values + ")");
    query.bind(1, json);
    return table + "|" + (query.step() ? query.text(0) : std::string());
}

// Rows elsewhere that deleting the row `json` names would delete or change
// with it (ON DELETE CASCADE or SET NULL), as identities.
std::vector<std::string> dependents(Database& db, const std::string& table, const std::string& json)
{
    std::vector<std::string> result;
    std::vector<std::string> tables;
    for (auto query = db.prepare("SELECT name FROM sqlite_schema WHERE type = 'table'"); query.step();)
        tables.push_back(query.text(0));
    for (const auto& child : tables) {
        auto links = db.prepare("SELECT \"from\", ifnull(\"to\", '') FROM pragma_foreign_key_list(?1) "
                                "WHERE \"table\" = ?2 AND on_delete IN ('CASCADE', 'SET NULL', 'SET DEFAULT')");
        links.bind(1, child).bind(2, table);
        while (links.step()) {
            const std::string from = links.text(0);
            const std::string to = links.text(1).empty() ? primaryKey(db, table).front() : links.text(1);
            std::vector<std::string> key;
            auto pk = db.prepare("SELECT name FROM pragma_table_info(?1) WHERE pk > 0 ORDER BY pk");
            pk.bind(1, child);
            while (pk.step())
                key.push_back(pk.text(0));
            std::string values;
            for (const auto& column : key.empty() ? std::vector<std::string>{"rowid"} : key)
                values += (values.empty() ? "" : ", ") + quoted(column);
            auto rows = db.prepare("SELECT json_array(" + values + ") FROM " + quoted(child) + " WHERE " + quoted(from)
                                   + " IS " + field(1, to));
            rows.bind(1, json);
            while (rows.step())
                result.push_back(child + "|" + rows.text(0));
        }
    }
    return result;
}

// Makes the row `from` describes (or none) into the one `to` describes (or
// none), checking first that it's as `from` says: a later change outside the
// history is never overwritten. An update writes only the columns the action
// changed. `cascaded` says the row was there when the replay began, so if
// it's gone, a deletion earlier in this replay took it with it.
void apply(Database& db, const std::string& table, const std::string& from, const std::string& to, bool cascaded,
           const std::set<std::string>& replayed)
{
    checkTable(table);
    const auto key = primaryKey(db, table);
    if (to.empty()) {
        if (!matches(db, table, key, {}, from)) {
            if (cascaded)
                return;
            throw Conflict("is no longer in the ledger");
        }
        if (!matches(db, table, key, keys(db, from), from))
            throw Conflict("has been changed since");
        // What deleting it would take with it must be part of this action
        // too: a bank match or tag added since would be lost.
        for (const auto& dependent : dependents(db, table, from))
            if (!replayed.contains(dependent))
                throw Conflict("has something added since that depends on it");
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
        throw Conflict("is no longer in the ledger");
    const auto columns2 = changed(db, from, to);
    // The rest of the row as logged: otherwise another row took its ID.
    std::vector<std::string> same;
    for (const auto& column : keys(db, from))
        if (std::find(columns2.begin(), columns2.end(), column) == columns2.end() && !independent(table, column))
            same.push_back(column);
    if (!matches(db, table, key, same, from))
        throw Conflict("has been changed since");
    if (columns2.empty() || matches(db, table, key, columns2, to))
        return; // Already so, as when a parent category's kind carried to it.
    if (!matches(db, table, key, columns2, from))
        throw Conflict("has been changed since");
    std::string set;
    for (const auto& column : columns2)
        set += (set.empty() ? "" : ", ") + quoted(column) + " = " + field(2, column);
    db.prepare("UPDATE " + quoted(table) + " SET " + set + " WHERE " + locate(key, 1)).bind(1, from).bind(2, to).run();
}

// A table's rows, as a person would name one.
std::string described(const std::string& table)
{
    if (table == "txn")
        return "a transaction";
    if (table == "split")
        return "a transaction's line";
    if (table == "split_tag" || table == "memorized_line_tag")
        return "a tag";
    if (table == "feed_match" || table == "feed_match_state")
        return "a bank match";
    if (table == "invest")
        return "an investment action";
    if (table == "feed_account_ignore")
        return "an ignored feed account";
    if (table == "feed_link")
        return "a feed account link";
    if (table == "feed_connection")
        return "a feed connection";
    if (table == "feed_ignore")
        return "an ignored download";
    if (table == "rename_rule")
        return "a renaming rule";
    if (table == "memorized_payee" || table == "memorized_line")
        return "a memorized payee";
    if (table == "review")
        return "a review item";
    return (table == "account" ? "an " : "a ") + table;
}

// Replays changes, `from` to `to` each, in order. A change the schema
// refuses at its turn, such as a subcategory's kind before its parent's,
// waits for the others and is tried again; one still refused when nothing
// else can go in is the replay's error. Throws, with the write rolled back.
bool replay(Database& db, std::int64_t group,
            const std::vector<std::pair<std::string, std::pair<std::string, std::string>>>& changes,
            const std::string& verb)
{
    // The outside deletion record for the row a change names, by its whole
    // key, from after the action.
    const auto deletedSince = [&](const std::string& table, const std::string& row, const char* sql) {
        const std::string name = identity(db, table, primaryKey(db, table), row);
        // "*" in place of a second key column covers them all (a record an
        // early version 6 kept; see schema.cpp).
        auto query = db.prepare(std::string(sql) + " FROM outside_delete WHERE table_name = ?2 AND group_id > ?1 "
                                "AND (row_key = ?3 OR row_key = json_array(json_extract(?3, '$[0]'), '*'))");
        query.bind(1, group).bind(2, table).bind(3, name.substr(table.size() + 1));
        return query.step();
    };
    // Rows a deletion expects that are there now: one gone later was taken
    // by a deletion in this replay.
    std::vector<bool> present;
    std::set<std::string> replayed; // Every row this replay deletes or changes.
    for (const auto& [table, states] : changes) {
        checkTable(table);
        // Check the original ledger before any part of this step can
        // change a cleared flag or cascade a match deletion.
        if (table == "feed_match") {
            auto reconciled = db.prepare("SELECT 1 FROM txn WHERE cleared=2 AND id IN "
                                         "(json_extract(nullif(?1,''),'$.txn_id'),json_extract(nullif(?2,''),'$.txn_id'))");
            reconciled.bind(1, states.first).bind(2, states.second);
            if (reconciled.step())
                throw std::runtime_error("This can't be " + verb + " because the matched transaction is reconciled.");
        }
        const auto key = primaryKey(db, table);
        present.push_back(states.second.empty() && matches(db, table, key, {}, states.first));
        if (!states.first.empty())
            replayed.insert(identity(db, table, key, states.first));
    }
    // Link as New can create an account and store machine-owned items in
    // the same write. Those items survive undo, including across restarts.
    const bool undoing = verb == "undone";
    std::set<std::int64_t> retained;
    for (const auto& [table, states] : changes) {
        if (table != "feed_link" || !(undoing ? states.second : states.first).empty())
            continue;
        auto linked = db.prepare("SELECT account_id FROM feed_item WHERE account_id=json_extract(?1,'$.account_id') LIMIT 1");
        linked.bind(1, undoing ? states.first : states.second);
        if (linked.step())
            retained.insert(linked.integer(0));
    }
    bool kept = false;
    std::vector<std::size_t> waiting;
    for (std::size_t i = 0; i < changes.size(); ++i) {
        const auto& [table, states] = changes[i];
        if (!retained.empty() && table == "account" && (undoing ? states.second : states.first).empty()) {
            const auto& row = undoing ? states.first : states.second;
            auto id = db.prepare("SELECT json_extract(?1,'$.id')");
            id.bind(1, row);
            if (id.step() && retained.contains(id.integer(0))) {
                if (deletedSince(table, row, "SELECT 1") ||
                    !matches(db, table, primaryKey(db, table), keys(db, row), row))
                    throw std::runtime_error("This can't be " + verb + " because the linked account has changed.");
                kept = true;
                continue;
            }
        }
        waiting.push_back(i);
    }
    while (!waiting.empty()) {
        std::vector<std::size_t> refused;
        std::string reason;
        for (const auto i : waiting) {
            const auto& [table, states] = changes[i];
            try {
                // A row a bulk write deleted after the action may be back as
                // another that only looks the same, with other lines: refuse.
                if (!states.first.empty() && deletedSince(table, states.first, "SELECT 1"))
                    throw std::runtime_error("This can't be " + verb + ": " + described(table)
                                             + " it changed was deleted since, outside the edit history (as by an "
                                               "import or a download), and may have been replaced.");
                apply(db, table, states.first, states.second, present[i], replayed);
                // A row the history puts back is its own again.
                if (states.first.empty())
                    deletedSince(table, states.second, "DELETE");
            } catch (const Conflict& conflict) {
                throw std::runtime_error("This can't be " + verb + ": " + described(table) + " it changed "
                                         + conflict.what() + ", outside the edit history (as by an import or a download).");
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
    return kept;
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
    const auto statement = std::find_if(changes.begin(), changes.end(), [](const Change& c) {
        return c.table == "reconciliation" && c.action == "insert";
    });
    if (statement != changes.end()) {
        result.description = "reconciliation, " + text(db, statement->after, "statement_date");
        return result;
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
    } else if (std::any_of(changes.begin(), changes.end(), [](const Change& c) { return c.table == "feed_link" && c.action == "insert"; })) {
        const auto count = std::count_if(changes.begin(), changes.end(), [](const Change& c) { return c.table == "feed_link" && c.action == "insert"; });
        result.description = count == 1 ? "linked feed account" : "linked " + std::to_string(count) + " feed accounts";
    } else if (std::any_of(changes.begin(), changes.end(), [](const Change& c) { return c.table == "feed_account_ignore"; })) {
        const auto count = std::count_if(changes.begin(), changes.end(), [](const Change& c) { return c.table == "feed_account_ignore" && c.action == "insert"; });
        result.description = count == 1 ? "ignored feed account" : "ignored " + std::to_string(count) + " feed accounts";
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
        if (replay(db, next->group, steps, "undone"))
            next->description += " (the account was kept because it has downloaded items)";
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
        replay(db, next->group, steps, "redone");
        db.prepare("DELETE FROM undo_state WHERE group_id = ?1").bind(1, next->group).run();
    }, Ledger::Mode::Replay);
    return *next;
}

} // namespace core

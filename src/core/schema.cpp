// SPDX-License-Identifier: GPL-3.0-or-later
// The schema, as numbered upgrade steps. A step never changes once it has
// been released; later changes are new steps.
#include "core/schema.h"

#include "core/database.h"

#include <string>
#include <vector>

namespace core {
namespace {

// Writes every insert, update and delete of a table to change_log as JSON,
// while session_state.logging is on.
std::string changeLogTriggers(const std::string& table, const std::string& key,
                              const std::vector<std::string>& columns)
{
    const auto object = [&](const char* row) {
        std::string json = "json_object(";
        for (std::size_t i = 0; i < columns.size(); ++i) {
            if (i > 0)
                json += ", ";
            json += "'" + columns[i] + "', " + row + "." + columns[i];
        }
        return json + ")";
    };
    const std::string log =
        "INSERT INTO change_log (group_id, table_name, row_id, action, before, after) "
        "SELECT group_id, '" + table + "', ";
    const std::string when = " WHEN (SELECT logging FROM session_state) = 1 BEGIN ";
    return "CREATE TRIGGER " + table + "_log_insert AFTER INSERT ON " + table + when + log
        + "NEW." + key + ", 'insert', NULL, " + object("NEW") + " FROM session_state; END;\n"
        + "CREATE TRIGGER " + table + "_log_update AFTER UPDATE ON " + table + when + log
        + "NEW." + key + ", 'update', " + object("OLD") + ", " + object("NEW") + " FROM session_state; END;\n"
        + "CREATE TRIGGER " + table + "_log_delete AFTER DELETE ON " + table + when + log
        + "OLD." + key + ", 'delete', " + object("OLD") + ", NULL FROM session_state; END;\n";
}

const char* const kVersion1 = R"SQL(
CREATE TABLE account (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE COLLATE NOCASE CHECK (name <> ''),
    kind TEXT NOT NULL CHECK (kind IN ('bank', 'cash', 'credit_card', 'asset', 'liability',
                                       'investment', 'retirement')),
    description TEXT NOT NULL DEFAULT '',
    closed INTEGER NOT NULL DEFAULT 0 CHECK (closed IN (0, 1))
) STRICT;

CREATE TABLE category (
    id INTEGER PRIMARY KEY,
    parent_id INTEGER REFERENCES category (id),
    name TEXT NOT NULL COLLATE NOCASE CHECK (name <> '' AND instr(name, ':') = 0),
    kind TEXT NOT NULL CHECK (kind IN ('income', 'expense')),
    tax_line TEXT NOT NULL DEFAULT '',
    description TEXT NOT NULL DEFAULT '',
    hidden INTEGER NOT NULL DEFAULT 0 CHECK (hidden IN (0, 1))
) STRICT;
CREATE UNIQUE INDEX category_name ON category (ifnull(parent_id, 0), name);
CREATE TRIGGER category_kind_insert BEFORE INSERT ON category
WHEN NEW.parent_id IS NOT NULL AND NEW.kind <> (SELECT kind FROM category WHERE id = NEW.parent_id)
BEGIN SELECT RAISE(ABORT, 'A subcategory must have its parent''s kind'); END;
CREATE TRIGGER category_kind_update BEFORE UPDATE OF parent_id, kind ON category
WHEN NEW.parent_id IS NOT NULL AND NEW.kind <> (SELECT kind FROM category WHERE id = NEW.parent_id)
BEGIN SELECT RAISE(ABORT, 'A subcategory must have its parent''s kind'); END;

CREATE TABLE tag (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE COLLATE NOCASE CHECK (name <> ''),
    description TEXT NOT NULL DEFAULT ''
) STRICT;

CREATE TABLE import_file (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    sha256 TEXT NOT NULL UNIQUE,
    imported_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
) STRICT;

CREATE TABLE source_line (
    id INTEGER PRIMARY KEY,
    file_id INTEGER NOT NULL REFERENCES import_file (id) ON DELETE CASCADE,
    line INTEGER NOT NULL,
    text TEXT NOT NULL
) STRICT;

CREATE TABLE txn (
    id INTEGER PRIMARY KEY,
    account_id INTEGER NOT NULL REFERENCES account (id),
    date TEXT NOT NULL CHECK (date GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]' AND date(date) = date),
    num TEXT NOT NULL DEFAULT '',
    payee TEXT NOT NULL DEFAULT '',
    memo TEXT NOT NULL DEFAULT '',
    cleared INTEGER NOT NULL DEFAULT 0 CHECK (cleared IN (0, 1, 2)), -- none, cleared, reconciled
    void INTEGER NOT NULL DEFAULT 0 CHECK (void IN (0, 1)),
    source_id INTEGER REFERENCES source_line (id)
) STRICT;
CREATE INDEX txn_register ON txn (account_id, date, id);
CREATE INDEX txn_date ON txn (date);

-- A line carries a category, or a transfer to another account, or neither.
-- partner_id is the matching line in the other account's transaction.
CREATE TABLE split (
    id INTEGER PRIMARY KEY,
    txn_id INTEGER NOT NULL REFERENCES txn (id) ON DELETE CASCADE,
    seq INTEGER NOT NULL,
    category_id INTEGER REFERENCES category (id),
    transfer_account_id INTEGER REFERENCES account (id),
    partner_id INTEGER REFERENCES split (id) ON DELETE SET NULL DEFERRABLE INITIALLY DEFERRED,
    memo TEXT NOT NULL DEFAULT '',
    amount INTEGER NOT NULL, -- cents
    CHECK (category_id IS NULL OR transfer_account_id IS NULL),
    CHECK (partner_id IS NULL OR transfer_account_id IS NOT NULL),
    UNIQUE (txn_id, seq)
) STRICT;
CREATE INDEX split_category ON split (category_id) WHERE category_id IS NOT NULL;
CREATE INDEX split_transfer ON split (transfer_account_id) WHERE transfer_account_id IS NOT NULL;
CREATE UNIQUE INDEX split_partner ON split (partner_id) WHERE partner_id IS NOT NULL;

CREATE TABLE split_tag (
    split_id INTEGER NOT NULL REFERENCES split (id) ON DELETE CASCADE,
    tag_id INTEGER NOT NULL REFERENCES tag (id),
    PRIMARY KEY (split_id, tag_id)
) STRICT, WITHOUT ROWID;

CREATE TABLE security (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE COLLATE NOCASE CHECK (name <> ''),
    symbol TEXT NOT NULL DEFAULT '',
    kind TEXT NOT NULL DEFAULT '',
    goal TEXT NOT NULL DEFAULT '',
    cash_equivalent INTEGER NOT NULL DEFAULT 0 CHECK (cash_equivalent IN (0, 1))
) STRICT;
CREATE UNIQUE INDEX security_symbol ON security (symbol COLLATE NOCASE) WHERE symbol <> '';

CREATE TABLE price (
    security_id INTEGER NOT NULL REFERENCES security (id) ON DELETE CASCADE,
    date TEXT NOT NULL CHECK (date(date) = date),
    price INTEGER NOT NULL CHECK (price >= 0), -- millionths
    PRIMARY KEY (security_id, date)
) STRICT, WITHOUT ROWID;

-- What each investment action needs; shares_sign says how it moves holdings.
CREATE TABLE invest_action (
    name TEXT PRIMARY KEY,
    needs_security INTEGER NOT NULL,
    needs_quantity INTEGER NOT NULL,
    shares_sign INTEGER NOT NULL CHECK (shares_sign IN (-1, 0, 1))
) STRICT, WITHOUT ROWID;
INSERT INTO invest_action VALUES
    ('Buy', 1, 1, 1), ('BuyX', 1, 1, 1), ('Sell', 1, 1, -1), ('SellX', 1, 1, -1),
    ('ShrsIn', 1, 1, 1), ('ShrsOut', 1, 1, -1), ('StkSplit', 1, 0, 0),
    ('ReinvDiv', 1, 1, 1), ('ReinvInt', 1, 1, 1), ('ReinvLg', 1, 1, 1), ('ReinvMd', 1, 1, 1),
    ('ReinvSh', 1, 1, 1),
    ('Div', 1, 0, 0), ('DivX', 1, 0, 0), ('CGLong', 1, 0, 0), ('CGLongX', 1, 0, 0),
    ('CGMid', 1, 0, 0), ('CGMidX', 1, 0, 0), ('CGShort', 1, 0, 0), ('CGShortX', 1, 0, 0),
    ('RtrnCap', 1, 0, 0), ('RtrnCapX', 1, 0, 0),
    ('IntInc', 0, 0, 0), ('IntIncX', 0, 0, 0), ('MiscInc', 0, 0, 0), ('MiscIncX', 0, 0, 0),
    ('MiscExp', 0, 0, 0), ('MiscExpX', 0, 0, 0), ('MargInt', 0, 0, 0), ('MargIntX', 0, 0, 0),
    ('XIn', 0, 0, 0), ('XOut', 0, 0, 0), ('ContribX', 0, 0, 0), ('WithdrwX', 0, 0, 0),
    ('Cash', 0, 0, 0),
    ('Grant', 1, 0, 0), ('Vest', 1, 0, 0), ('Exercise', 1, 0, 0), ('Expire', 1, 0, 0);

CREATE TABLE invest (
    txn_id INTEGER PRIMARY KEY REFERENCES txn (id) ON DELETE CASCADE,
    action TEXT NOT NULL REFERENCES invest_action (name),
    security_id INTEGER REFERENCES security (id),
    quantity INTEGER CHECK (quantity >= 0), -- millionths of a share
    price INTEGER CHECK (price >= 0),       -- millionths
    commission INTEGER NOT NULL DEFAULT 0,  -- cents
    ratio_new INTEGER CHECK (ratio_new > 0),
    ratio_old INTEGER CHECK (ratio_old > 0)
) STRICT;
CREATE INDEX invest_security ON invest (security_id);

CREATE TABLE reconciliation (
    id INTEGER PRIMARY KEY,
    account_id INTEGER NOT NULL REFERENCES account (id),
    statement_date TEXT NOT NULL CHECK (date(statement_date) = statement_date),
    ending_balance INTEGER NOT NULL,
    completed_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
) STRICT;

CREATE TABLE memorized_payee (
    id INTEGER PRIMARY KEY,
    payee TEXT NOT NULL UNIQUE COLLATE NOCASE,
    memo TEXT NOT NULL DEFAULT '',
    lines TEXT NOT NULL DEFAULT '[]' CHECK (json_valid(lines)) -- [{category, transfer, memo, amount}]
) STRICT;

-- Known exceptions, from the importer. An open item lets the matching
-- violation stand until someone resolves it.
CREATE TABLE review (
    id INTEGER PRIMARY KEY,
    kind TEXT NOT NULL,
    txn_id INTEGER REFERENCES txn (id) ON DELETE CASCADE,
    detail TEXT NOT NULL DEFAULT '',
    resolved INTEGER NOT NULL DEFAULT 0 CHECK (resolved IN (0, 1))
) STRICT;
CREATE INDEX review_open ON review (txn_id, kind) WHERE resolved = 0;

CREATE TABLE feed_item (
    id INTEGER PRIMARY KEY,
    account_id INTEGER NOT NULL REFERENCES account (id),
    provider TEXT NOT NULL,
    provider_txn_id TEXT NOT NULL,
    posted TEXT NOT NULL CHECK (date(posted) = posted),
    amount INTEGER NOT NULL,
    description TEXT NOT NULL DEFAULT '',
    raw TEXT NOT NULL,
    UNIQUE (account_id, provider, provider_txn_id)
) STRICT;

CREATE TABLE feed_match (
    feed_item_id INTEGER PRIMARY KEY REFERENCES feed_item (id) ON DELETE CASCADE,
    txn_id INTEGER NOT NULL REFERENCES txn (id) ON DELETE CASCADE
) STRICT;

CREATE TABLE session_state (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    group_id INTEGER NOT NULL,
    logging INTEGER NOT NULL CHECK (logging IN (0, 1))
) STRICT;
INSERT INTO session_state VALUES (1, 0, 1);

CREATE TABLE change_log (
    id INTEGER PRIMARY KEY,
    group_id INTEGER NOT NULL,
    at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),
    table_name TEXT NOT NULL,
    row_id INTEGER NOT NULL,
    action TEXT NOT NULL CHECK (action IN ('insert', 'update', 'delete')),
    before TEXT,
    after TEXT
) STRICT;
CREATE INDEX change_log_group ON change_log (group_id);

CREATE VIRTUAL TABLE txn_search USING fts5 (payee, memo, content = 'txn', content_rowid = 'id');
CREATE TRIGGER txn_search_insert AFTER INSERT ON txn BEGIN
    INSERT INTO txn_search (rowid, payee, memo) VALUES (NEW.id, NEW.payee, NEW.memo);
END;
CREATE TRIGGER txn_search_delete AFTER DELETE ON txn BEGIN
    INSERT INTO txn_search (txn_search, rowid, payee, memo) VALUES ('delete', OLD.id, OLD.payee, OLD.memo);
END;
CREATE TRIGGER txn_search_update AFTER UPDATE OF payee, memo ON txn BEGIN
    INSERT INTO txn_search (txn_search, rowid, payee, memo) VALUES ('delete', OLD.id, OLD.payee, OLD.memo);
    INSERT INTO txn_search (rowid, payee, memo) VALUES (NEW.id, NEW.payee, NEW.memo);
END;

-- Every rule that spans rows. One row per broken rule; an open review item
-- of the same kind for the transaction lets it stand.
CREATE VIEW violations_all AS
    SELECT t.id AS txn_id, 'no_lines' AS kind, '' AS detail
    FROM txn t WHERE NOT EXISTS (SELECT 1 FROM split s WHERE s.txn_id = t.id)
UNION ALL
    SELECT s.txn_id, 'unpaired_transfer', 'line ' || s.seq
    FROM split s JOIN txn t ON t.id = s.txn_id
    WHERE s.transfer_account_id IS NOT NULL AND s.transfer_account_id <> t.account_id AND s.partner_id IS NULL
UNION ALL
    SELECT s.txn_id, 'transfer_mismatch', 'line ' || s.seq
    FROM split s JOIN txn t ON t.id = s.txn_id
    JOIN split p ON p.id = s.partner_id JOIN txn pt ON pt.id = p.txn_id
    WHERE p.partner_id IS NOT s.id OR p.amount <> -s.amount OR p.txn_id = s.txn_id
       OR pt.account_id <> s.transfer_account_id OR p.transfer_account_id IS NOT t.account_id
UNION ALL
    SELECT i.txn_id, 'not_investment_account', a.name
    FROM invest i JOIN txn t ON t.id = i.txn_id JOIN account a ON a.id = t.account_id
    WHERE a.kind NOT IN ('investment', 'retirement')
UNION ALL
    SELECT i.txn_id, 'missing_security', i.action
    FROM invest i JOIN invest_action ia ON ia.name = i.action
    WHERE ia.needs_security = 1 AND i.security_id IS NULL
UNION ALL
    SELECT i.txn_id, 'missing_quantity', i.action
    FROM invest i JOIN invest_action ia ON ia.name = i.action
    WHERE ia.needs_quantity = 1 AND i.quantity IS NULL
UNION ALL
    SELECT i.txn_id, 'missing_ratio', i.action
    FROM invest i WHERE i.action = 'StkSplit' AND (i.ratio_new IS NULL OR i.ratio_old IS NULL);

CREATE VIEW violations AS
    SELECT v.* FROM violations_all v
    WHERE NOT EXISTS (SELECT 1 FROM review r
                      WHERE r.txn_id = v.txn_id AND r.kind = v.kind AND r.resolved = 0);
)SQL";

void upgradeTo1(Database& db)
{
    db.exec(kVersion1);
    db.exec(changeLogTriggers("account", "id", {"id", "name", "kind", "description", "closed"}));
    db.exec(changeLogTriggers("category", "id", {"id", "parent_id", "name", "kind", "tax_line", "description", "hidden"}));
    db.exec(changeLogTriggers("tag", "id", {"id", "name", "description"}));
    db.exec(changeLogTriggers("txn", "id", {"id", "account_id", "date", "num", "payee", "memo", "cleared", "void"}));
    db.exec(changeLogTriggers("split", "id", {"id", "txn_id", "seq", "category_id", "transfer_account_id",
                                        "partner_id", "memo", "amount"}));
    db.exec(changeLogTriggers("invest", "txn_id", {"txn_id", "action", "security_id", "quantity", "price",
                                         "commission", "ratio_new", "ratio_old"}));
    db.exec(changeLogTriggers("security", "id", {"id", "name", "symbol", "kind", "goal", "cash_equivalent"}));
    db.exec(changeLogTriggers("memorized_payee", "id", {"id", "payee", "memo", "lines"}));
    db.exec(changeLogTriggers("reconciliation", "id", {"id", "account_id", "statement_date", "ending_balance"}));
}

using Step = void (*)(Database&);
const Step kSteps[] = {upgradeTo1};
static_assert(std::size(kSteps) == kSchemaVersion);

} // namespace

void openSchema(Database& db)
{
    db.exec("PRAGMA journal_mode = WAL");
    const auto version = static_cast<int>(db.queryInt("PRAGMA user_version"));
    if (version > kSchemaVersion)
        throw DatabaseError("This file was made by a newer version of the program.");
    if (version == kSchemaVersion)
        return;

    if (version > 0) {
        Statement backup = db.prepare("VACUUM INTO (SELECT file || '.before-upgrade-' || ?1 FROM pragma_database_list WHERE name = 'main')");
        backup.bind(1, version);
        backup.run();
    }
    Transaction transaction(db);
    for (int step = version; step < kSchemaVersion; ++step)
        kSteps[step](db);
    db.exec("PRAGMA user_version = " + std::to_string(kSchemaVersion));
    transaction.commit();
}

} // namespace core

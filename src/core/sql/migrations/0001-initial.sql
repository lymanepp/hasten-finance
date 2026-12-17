-- SPDX-License-Identifier: GPL-3.0-or-later
-- Migration 1: the first schema (docs/DATABASE.md).
--
-- A released migration never changes. Every change after it is a new,
-- numbered file in this folder, applied in order by core::openSchema().
-- src/core/sql/schema.sql shows the schema that results from all of them.

CREATE TABLE account (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE COLLATE NOCASE CHECK (name <> ''),
    kind TEXT NOT NULL CHECK (kind IN ('bank', 'cash', 'credit_card', 'asset', 'liability', 'investment')),
    -- An option on investment accounts: a brokerage account is taxable, a
    -- traditional IRA or 401(k) tax-deferred, a Roth IRA, HSA or 529 tax-free.
    tax_treatment TEXT NOT NULL DEFAULT 'taxable'
        CHECK (tax_treatment IN ('taxable', 'tax_deferred', 'tax_free')),
    description TEXT NOT NULL DEFAULT '',
    closed INTEGER NOT NULL DEFAULT 0 CHECK (closed IN (0, 1)),
    CHECK (kind = 'investment' OR tax_treatment = 'taxable')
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
-- A category can't be its own parent, or sit under one of its own subcategories.
CREATE TRIGGER category_cycle_insert BEFORE INSERT ON category
WHEN NEW.parent_id IS NOT NULL AND NEW.parent_id = NEW.id
BEGIN SELECT RAISE(ABORT, 'A category can''t be its own parent'); END;
CREATE TRIGGER category_cycle_update BEFORE UPDATE OF parent_id ON category
WHEN NEW.parent_id IS NOT NULL AND NEW.id IN (
    WITH RECURSIVE above (id) AS (
        SELECT NEW.parent_id
        UNION SELECT c.parent_id FROM category c JOIN above ON c.id = above.id WHERE c.parent_id IS NOT NULL)
    SELECT id FROM above)
BEGIN SELECT RAISE(ABORT, 'A category can''t be moved under its own subcategory'); END;
-- Changing a category from expense to income, or back, changes its
-- subcategories with it, so no subcategory is left with the other kind.
CREATE TRIGGER category_kind_cascade AFTER UPDATE OF kind ON category
WHEN NEW.kind <> OLD.kind
BEGIN
    UPDATE category SET kind = NEW.kind WHERE kind <> NEW.kind AND id IN (
        WITH RECURSIVE below (id) AS (
            SELECT id FROM category WHERE parent_id = NEW.id
            UNION SELECT c.id FROM category c JOIN below ON c.parent_id = below.id)
        SELECT id FROM below);
END;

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

-- Dates are checked with IS: date() gives NULL for an impossible date such
-- as 2025-99-99, and a CHECK that comes out NULL passes.
CREATE TABLE txn (
    id INTEGER PRIMARY KEY,
    account_id INTEGER NOT NULL REFERENCES account (id),
    date TEXT NOT NULL CHECK (date GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]' AND date(date) IS date),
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

-- Where a price came from. Only prices you enter are in the edit history:
-- imported and downloaded ones can be fetched again, and a daily download
-- would fill the history with entries nobody wants to undo.
CREATE TABLE price (
    security_id INTEGER NOT NULL REFERENCES security (id) ON DELETE CASCADE,
    date TEXT NOT NULL CHECK (date(date) IS date),
    price INTEGER NOT NULL CHECK (price >= 0), -- millionths
    source TEXT NOT NULL CHECK (source IN ('manual', 'import', 'download')),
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
-- Fixed: the rules for every transaction depend on these rows, and the write
-- path checks only the transactions a change touches. A migration that
-- needs to change them drops these triggers first and recreates them.
CREATE TRIGGER invest_action_fixed_insert BEFORE INSERT ON invest_action
BEGIN SELECT RAISE(ABORT, 'Investment actions can only be changed by a schema migration'); END;
CREATE TRIGGER invest_action_fixed_update BEFORE UPDATE ON invest_action
BEGIN SELECT RAISE(ABORT, 'Investment actions can only be changed by a schema migration'); END;
CREATE TRIGGER invest_action_fixed_delete BEFORE DELETE ON invest_action
BEGIN SELECT RAISE(ABORT, 'Investment actions can only be changed by a schema migration'); END;

CREATE TABLE invest (
    txn_id INTEGER PRIMARY KEY REFERENCES txn (id) ON DELETE CASCADE,
    action TEXT NOT NULL REFERENCES invest_action (name),
    security_id INTEGER REFERENCES security (id),
    -- Millionths of a share, moved in the direction shares_sign gives; a
    -- negative quantity moves the other way, as Quicken allows.
    quantity INTEGER,
    price INTEGER CHECK (price >= 0),       -- millionths
    commission INTEGER NOT NULL DEFAULT 0,  -- cents
    ratio_new INTEGER CHECK (ratio_new > 0),
    ratio_old INTEGER CHECK (ratio_old > 0),
    CHECK (action = 'StkSplit' OR (ratio_new IS NULL AND ratio_old IS NULL))
) STRICT;
CREATE INDEX invest_security ON invest (security_id);

CREATE TABLE reconciliation (
    id INTEGER PRIMARY KEY,
    account_id INTEGER NOT NULL REFERENCES account (id),
    statement_date TEXT NOT NULL CHECK (date(statement_date) IS statement_date),
    ending_balance INTEGER NOT NULL,
    completed_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
) STRICT;

-- What autofill fills in for a payee. Its lines link to categories,
-- accounts and tags by id, like a transaction's, so renaming one changes
-- nothing here and deleting one in use is refused. No amounts: a payee's
-- amount differs from one time to the next.
CREATE TABLE memorized_payee (
    id INTEGER PRIMARY KEY,
    payee TEXT NOT NULL UNIQUE COLLATE NOCASE,
    memo TEXT NOT NULL DEFAULT ''
) STRICT;

CREATE TABLE memorized_line (
    id INTEGER PRIMARY KEY,
    memorized_id INTEGER NOT NULL REFERENCES memorized_payee (id) ON DELETE CASCADE,
    seq INTEGER NOT NULL,
    category_id INTEGER REFERENCES category (id),
    transfer_account_id INTEGER REFERENCES account (id),
    memo TEXT NOT NULL DEFAULT '',
    CHECK (category_id IS NULL OR transfer_account_id IS NULL),
    UNIQUE (memorized_id, seq)
) STRICT;
CREATE INDEX memorized_line_category ON memorized_line (category_id) WHERE category_id IS NOT NULL;
CREATE INDEX memorized_line_transfer ON memorized_line (transfer_account_id) WHERE transfer_account_id IS NOT NULL;

CREATE TABLE memorized_line_tag (
    line_id INTEGER NOT NULL REFERENCES memorized_line (id) ON DELETE CASCADE,
    tag_id INTEGER NOT NULL REFERENCES tag (id),
    PRIMARY KEY (line_id, tag_id)
) STRICT, WITHOUT ROWID;
CREATE INDEX memorized_line_tag_tag ON memorized_line_tag (tag_id);

-- Known exceptions, from the importer. An open item lets the matching
-- violation stand until someone resolves it. For a rule about one line
-- (a transfer), the item names the line and records what the line was
-- (`state`), so it excuses only that line, and only until the line changes.
CREATE TABLE review (
    id INTEGER PRIMARY KEY,
    kind TEXT NOT NULL,
    txn_id INTEGER REFERENCES txn (id) ON DELETE CASCADE,
    split_id INTEGER REFERENCES split (id) ON DELETE CASCADE,
    state TEXT,
    detail TEXT NOT NULL DEFAULT '',
    resolved INTEGER NOT NULL DEFAULT 0 CHECK (resolved IN (0, 1)),
    CHECK (split_id IS NULL OR (txn_id IS NOT NULL AND state IS NOT NULL))
) STRICT;
CREATE INDEX review_open ON review (txn_id, kind) WHERE resolved = 0;

CREATE TABLE feed_item (
    id INTEGER PRIMARY KEY,
    account_id INTEGER NOT NULL REFERENCES account (id),
    provider TEXT NOT NULL,
    provider_txn_id TEXT NOT NULL,
    posted TEXT NOT NULL CHECK (date(posted) IS posted),
    amount INTEGER NOT NULL,
    description TEXT NOT NULL DEFAULT '',
    raw TEXT NOT NULL,
    UNIQUE (account_id, provider, provider_txn_id)
) STRICT;

CREATE TABLE feed_match (
    feed_item_id INTEGER PRIMARY KEY REFERENCES feed_item (id) ON DELETE CASCADE,
    txn_id INTEGER NOT NULL REFERENCES txn (id) ON DELETE CASCADE
) STRICT;

-- Settings for the write in progress. Both flags are on except inside a
-- bulk write (core::Ledger::write), which turns them off and back on in
-- its own transaction, so a failure can't leave them off.
CREATE TABLE session_state (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    group_id INTEGER NOT NULL,
    logging INTEGER NOT NULL CHECK (logging IN (0, 1)),  -- the edit history
    indexing INTEGER NOT NULL CHECK (indexing IN (0, 1)) -- the search index, rebuilt after a bulk write
) STRICT;
INSERT INTO session_state (id, group_id, logging, indexing) VALUES (1, 0, 1, 1);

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
CREATE TRIGGER txn_search_insert AFTER INSERT ON txn
WHEN (SELECT indexing FROM session_state) = 1
BEGIN
    INSERT INTO txn_search (rowid, payee, memo) VALUES (NEW.id, NEW.payee, NEW.memo);
END;
CREATE TRIGGER txn_search_delete AFTER DELETE ON txn
WHEN (SELECT indexing FROM session_state) = 1
BEGIN
    INSERT INTO txn_search (txn_search, rowid, payee, memo) VALUES ('delete', OLD.id, OLD.payee, OLD.memo);
END;
CREATE TRIGGER txn_search_update AFTER UPDATE OF payee, memo ON txn
WHEN (SELECT indexing FROM session_state) = 1
BEGIN
    INSERT INTO txn_search (txn_search, rowid, payee, memo) VALUES ('delete', OLD.id, OLD.payee, OLD.memo);
    INSERT INTO txn_search (rowid, payee, memo) VALUES (NEW.id, NEW.payee, NEW.memo);
END;

-- Every rule that spans rows. One row per broken rule; an open review item
-- of the same kind for the transaction lets it stand, or for a rule about a
-- line, an item for that line while the line is as it was (review.state).
CREATE VIEW violations_all AS
    SELECT t.id AS txn_id, 'no_lines' AS kind, '' AS detail, NULL AS split_id, NULL AS state
    FROM txn t WHERE NOT EXISTS (SELECT 1 FROM split s WHERE s.txn_id = t.id)
                 AND NOT EXISTS (SELECT 1 FROM invest i WHERE i.txn_id = t.id) -- a stock split moves no cash
UNION ALL
    SELECT s.txn_id, 'unpaired_transfer', 'line ' || s.seq, s.id, s.transfer_account_id || ' ' || s.amount
    FROM split s JOIN txn t ON t.id = s.txn_id
    WHERE s.transfer_account_id IS NOT NULL AND s.transfer_account_id <> t.account_id AND s.partner_id IS NULL
UNION ALL
    SELECT s.txn_id, 'transfer_mismatch', 'line ' || s.seq, s.id, s.transfer_account_id || ' ' || s.amount
    FROM split s JOIN txn t ON t.id = s.txn_id
    JOIN split p ON p.id = s.partner_id JOIN txn pt ON pt.id = p.txn_id
    WHERE p.partner_id IS NOT s.id OR p.amount <> -s.amount OR p.txn_id = s.txn_id
       OR pt.account_id <> s.transfer_account_id OR p.transfer_account_id IS NOT t.account_id
UNION ALL
    SELECT i.txn_id, 'not_investment_account', a.name, NULL, NULL
    FROM invest i JOIN txn t ON t.id = i.txn_id JOIN account a ON a.id = t.account_id
    WHERE a.kind <> 'investment'
UNION ALL
    SELECT i.txn_id, 'missing_security', i.action, NULL, NULL
    FROM invest i JOIN invest_action ia ON ia.name = i.action
    WHERE ia.needs_security = 1 AND i.security_id IS NULL
UNION ALL
    SELECT i.txn_id, 'missing_quantity', i.action, NULL, NULL
    FROM invest i JOIN invest_action ia ON ia.name = i.action
    WHERE ia.needs_quantity = 1 AND i.quantity IS NULL
UNION ALL
    SELECT i.txn_id, 'missing_ratio', i.action, NULL, NULL
    FROM invest i WHERE i.action = 'StkSplit' AND (i.ratio_new IS NULL OR i.ratio_old IS NULL);

CREATE VIEW violations AS
    SELECT v.* FROM violations_all v
    WHERE NOT EXISTS (SELECT 1 FROM review r
                      WHERE r.txn_id = v.txn_id AND r.kind = v.kind AND r.resolved = 0
                        AND r.split_id IS v.split_id AND r.state IS v.state);

-- Edit history: every insert, update and delete of these tables is written
-- to change_log as JSON, while session_state.logging is on.

CREATE TRIGGER account_log_insert AFTER INSERT ON account
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'account', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'name', NEW.name, 'kind', NEW.kind,
                       'tax_treatment', NEW.tax_treatment, 'description', NEW.description,
                       'closed', NEW.closed)
    FROM session_state;
END;

CREATE TRIGGER account_log_update AFTER UPDATE ON account
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'account', NEW.id, 'update',
           json_object('id', OLD.id, 'name', OLD.name, 'kind', OLD.kind,
                       'tax_treatment', OLD.tax_treatment, 'description', OLD.description,
                       'closed', OLD.closed),
           json_object('id', NEW.id, 'name', NEW.name, 'kind', NEW.kind,
                       'tax_treatment', NEW.tax_treatment, 'description', NEW.description,
                       'closed', NEW.closed)
    FROM session_state;
END;

CREATE TRIGGER account_log_delete AFTER DELETE ON account
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'account', OLD.id, 'delete',
           json_object('id', OLD.id, 'name', OLD.name, 'kind', OLD.kind,
                       'tax_treatment', OLD.tax_treatment, 'description', OLD.description,
                       'closed', OLD.closed),
           NULL
    FROM session_state;
END;

CREATE TRIGGER category_log_insert AFTER INSERT ON category
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'category', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'parent_id', NEW.parent_id, 'name', NEW.name,
                       'kind', NEW.kind, 'tax_line', NEW.tax_line,
                       'description', NEW.description, 'hidden', NEW.hidden)
    FROM session_state;
END;

CREATE TRIGGER category_log_update AFTER UPDATE ON category
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'category', NEW.id, 'update',
           json_object('id', OLD.id, 'parent_id', OLD.parent_id, 'name', OLD.name,
                       'kind', OLD.kind, 'tax_line', OLD.tax_line,
                       'description', OLD.description, 'hidden', OLD.hidden),
           json_object('id', NEW.id, 'parent_id', NEW.parent_id, 'name', NEW.name,
                       'kind', NEW.kind, 'tax_line', NEW.tax_line,
                       'description', NEW.description, 'hidden', NEW.hidden)
    FROM session_state;
END;

CREATE TRIGGER category_log_delete AFTER DELETE ON category
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'category', OLD.id, 'delete',
           json_object('id', OLD.id, 'parent_id', OLD.parent_id, 'name', OLD.name,
                       'kind', OLD.kind, 'tax_line', OLD.tax_line,
                       'description', OLD.description, 'hidden', OLD.hidden),
           NULL
    FROM session_state;
END;

CREATE TRIGGER tag_log_insert AFTER INSERT ON tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'tag', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'name', NEW.name, 'description', NEW.description)
    FROM session_state;
END;

CREATE TRIGGER tag_log_update AFTER UPDATE ON tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'tag', NEW.id, 'update',
           json_object('id', OLD.id, 'name', OLD.name, 'description', OLD.description),
           json_object('id', NEW.id, 'name', NEW.name, 'description', NEW.description)
    FROM session_state;
END;

CREATE TRIGGER tag_log_delete AFTER DELETE ON tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'tag', OLD.id, 'delete',
           json_object('id', OLD.id, 'name', OLD.name, 'description', OLD.description),
           NULL
    FROM session_state;
END;

CREATE TRIGGER txn_log_insert AFTER INSERT ON txn
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'txn', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'account_id', NEW.account_id, 'date', NEW.date,
                       'num', NEW.num, 'payee', NEW.payee, 'memo', NEW.memo,
                       'cleared', NEW.cleared, 'void', NEW.void)
    FROM session_state;
END;

CREATE TRIGGER txn_log_update AFTER UPDATE ON txn
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'txn', NEW.id, 'update',
           json_object('id', OLD.id, 'account_id', OLD.account_id, 'date', OLD.date,
                       'num', OLD.num, 'payee', OLD.payee, 'memo', OLD.memo,
                       'cleared', OLD.cleared, 'void', OLD.void),
           json_object('id', NEW.id, 'account_id', NEW.account_id, 'date', NEW.date,
                       'num', NEW.num, 'payee', NEW.payee, 'memo', NEW.memo,
                       'cleared', NEW.cleared, 'void', NEW.void)
    FROM session_state;
END;

CREATE TRIGGER txn_log_delete AFTER DELETE ON txn
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'txn', OLD.id, 'delete',
           json_object('id', OLD.id, 'account_id', OLD.account_id, 'date', OLD.date,
                       'num', OLD.num, 'payee', OLD.payee, 'memo', OLD.memo,
                       'cleared', OLD.cleared, 'void', OLD.void),
           NULL
    FROM session_state;
END;

CREATE TRIGGER split_log_insert AFTER INSERT ON split
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'split', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'txn_id', NEW.txn_id, 'seq', NEW.seq,
                       'category_id', NEW.category_id,
                       'transfer_account_id', NEW.transfer_account_id,
                       'partner_id', NEW.partner_id, 'memo', NEW.memo, 'amount', NEW.amount)
    FROM session_state;
END;

CREATE TRIGGER split_log_update AFTER UPDATE ON split
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'split', NEW.id, 'update',
           json_object('id', OLD.id, 'txn_id', OLD.txn_id, 'seq', OLD.seq,
                       'category_id', OLD.category_id,
                       'transfer_account_id', OLD.transfer_account_id,
                       'partner_id', OLD.partner_id, 'memo', OLD.memo, 'amount', OLD.amount),
           json_object('id', NEW.id, 'txn_id', NEW.txn_id, 'seq', NEW.seq,
                       'category_id', NEW.category_id,
                       'transfer_account_id', NEW.transfer_account_id,
                       'partner_id', NEW.partner_id, 'memo', NEW.memo, 'amount', NEW.amount)
    FROM session_state;
END;

CREATE TRIGGER split_log_delete AFTER DELETE ON split
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'split', OLD.id, 'delete',
           json_object('id', OLD.id, 'txn_id', OLD.txn_id, 'seq', OLD.seq,
                       'category_id', OLD.category_id,
                       'transfer_account_id', OLD.transfer_account_id,
                       'partner_id', OLD.partner_id, 'memo', OLD.memo, 'amount', OLD.amount),
           NULL
    FROM session_state;
END;

-- A tag assignment has two keys: row_id is the line, and the JSON has both.
CREATE TRIGGER split_tag_log_insert AFTER INSERT ON split_tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'split_tag', NEW.split_id, 'insert',
           NULL,
           json_object('split_id', NEW.split_id, 'tag_id', NEW.tag_id)
    FROM session_state;
END;

CREATE TRIGGER split_tag_log_update AFTER UPDATE ON split_tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'split_tag', NEW.split_id, 'update',
           json_object('split_id', OLD.split_id, 'tag_id', OLD.tag_id),
           json_object('split_id', NEW.split_id, 'tag_id', NEW.tag_id)
    FROM session_state;
END;

CREATE TRIGGER split_tag_log_delete AFTER DELETE ON split_tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'split_tag', OLD.split_id, 'delete',
           json_object('split_id', OLD.split_id, 'tag_id', OLD.tag_id),
           NULL
    FROM session_state;
END;

CREATE TRIGGER invest_log_insert AFTER INSERT ON invest
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'invest', NEW.txn_id, 'insert',
           NULL,
           json_object('txn_id', NEW.txn_id, 'action', NEW.action, 'security_id', NEW.security_id,
                       'quantity', NEW.quantity, 'price', NEW.price,
                       'commission', NEW.commission, 'ratio_new', NEW.ratio_new,
                       'ratio_old', NEW.ratio_old)
    FROM session_state;
END;

CREATE TRIGGER invest_log_update AFTER UPDATE ON invest
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'invest', NEW.txn_id, 'update',
           json_object('txn_id', OLD.txn_id, 'action', OLD.action, 'security_id', OLD.security_id,
                       'quantity', OLD.quantity, 'price', OLD.price,
                       'commission', OLD.commission, 'ratio_new', OLD.ratio_new,
                       'ratio_old', OLD.ratio_old),
           json_object('txn_id', NEW.txn_id, 'action', NEW.action, 'security_id', NEW.security_id,
                       'quantity', NEW.quantity, 'price', NEW.price,
                       'commission', NEW.commission, 'ratio_new', NEW.ratio_new,
                       'ratio_old', NEW.ratio_old)
    FROM session_state;
END;

CREATE TRIGGER invest_log_delete AFTER DELETE ON invest
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'invest', OLD.txn_id, 'delete',
           json_object('txn_id', OLD.txn_id, 'action', OLD.action, 'security_id', OLD.security_id,
                       'quantity', OLD.quantity, 'price', OLD.price,
                       'commission', OLD.commission, 'ratio_new', OLD.ratio_new,
                       'ratio_old', OLD.ratio_old),
           NULL
    FROM session_state;
END;

CREATE TRIGGER security_log_insert AFTER INSERT ON security
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'security', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'name', NEW.name, 'symbol', NEW.symbol, 'kind', NEW.kind,
                       'goal', NEW.goal, 'cash_equivalent', NEW.cash_equivalent)
    FROM session_state;
END;

CREATE TRIGGER security_log_update AFTER UPDATE ON security
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'security', NEW.id, 'update',
           json_object('id', OLD.id, 'name', OLD.name, 'symbol', OLD.symbol, 'kind', OLD.kind,
                       'goal', OLD.goal, 'cash_equivalent', OLD.cash_equivalent),
           json_object('id', NEW.id, 'name', NEW.name, 'symbol', NEW.symbol, 'kind', NEW.kind,
                       'goal', NEW.goal, 'cash_equivalent', NEW.cash_equivalent)
    FROM session_state;
END;

CREATE TRIGGER security_log_delete AFTER DELETE ON security
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'security', OLD.id, 'delete',
           json_object('id', OLD.id, 'name', OLD.name, 'symbol', OLD.symbol, 'kind', OLD.kind,
                       'goal', OLD.goal, 'cash_equivalent', OLD.cash_equivalent),
           NULL
    FROM session_state;
END;

CREATE TRIGGER memorized_payee_log_insert AFTER INSERT ON memorized_payee
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_payee', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'payee', NEW.payee, 'memo', NEW.memo)
    FROM session_state;
END;

CREATE TRIGGER memorized_payee_log_update AFTER UPDATE ON memorized_payee
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_payee', NEW.id, 'update',
           json_object('id', OLD.id, 'payee', OLD.payee, 'memo', OLD.memo),
           json_object('id', NEW.id, 'payee', NEW.payee, 'memo', NEW.memo)
    FROM session_state;
END;

CREATE TRIGGER memorized_payee_log_delete AFTER DELETE ON memorized_payee
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_payee', OLD.id, 'delete',
           json_object('id', OLD.id, 'payee', OLD.payee, 'memo', OLD.memo),
           NULL
    FROM session_state;
END;

CREATE TRIGGER memorized_line_log_insert AFTER INSERT ON memorized_line
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_line', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'memorized_id', NEW.memorized_id, 'seq', NEW.seq, 'category_id', NEW.category_id, 'transfer_account_id', NEW.transfer_account_id, 'memo', NEW.memo)
    FROM session_state;
END;

CREATE TRIGGER memorized_line_log_update AFTER UPDATE ON memorized_line
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_line', NEW.id, 'update',
           json_object('id', OLD.id, 'memorized_id', OLD.memorized_id, 'seq', OLD.seq, 'category_id', OLD.category_id, 'transfer_account_id', OLD.transfer_account_id, 'memo', OLD.memo),
           json_object('id', NEW.id, 'memorized_id', NEW.memorized_id, 'seq', NEW.seq, 'category_id', NEW.category_id, 'transfer_account_id', NEW.transfer_account_id, 'memo', NEW.memo)
    FROM session_state;
END;

CREATE TRIGGER memorized_line_log_delete AFTER DELETE ON memorized_line
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_line', OLD.id, 'delete',
           json_object('id', OLD.id, 'memorized_id', OLD.memorized_id, 'seq', OLD.seq, 'category_id', OLD.category_id, 'transfer_account_id', OLD.transfer_account_id, 'memo', OLD.memo),
           NULL
    FROM session_state;
END;

-- Like split_tag: row_id is the line, and the JSON has both keys.
CREATE TRIGGER memorized_line_tag_log_insert AFTER INSERT ON memorized_line_tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_line_tag', NEW.line_id, 'insert',
           NULL,
           json_object('line_id', NEW.line_id, 'tag_id', NEW.tag_id)
    FROM session_state;
END;

CREATE TRIGGER memorized_line_tag_log_update AFTER UPDATE ON memorized_line_tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_line_tag', NEW.line_id, 'update',
           json_object('line_id', OLD.line_id, 'tag_id', OLD.tag_id),
           json_object('line_id', NEW.line_id, 'tag_id', NEW.tag_id)
    FROM session_state;
END;

CREATE TRIGGER memorized_line_tag_log_delete AFTER DELETE ON memorized_line_tag
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'memorized_line_tag', OLD.line_id, 'delete',
           json_object('line_id', OLD.line_id, 'tag_id', OLD.tag_id),
           NULL
    FROM session_state;
END;

-- Prices: only those you enter (source 'manual'). The key is the security
-- and date; row_id is the security, and the JSON has the date.
CREATE TRIGGER price_log_insert AFTER INSERT ON price
WHEN (SELECT logging FROM session_state) = 1 AND NEW.source = 'manual'
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'price', NEW.security_id, 'insert',
           NULL,
           json_object('security_id', NEW.security_id, 'date', NEW.date, 'price', NEW.price, 'source', NEW.source)
    FROM session_state;
END;

CREATE TRIGGER price_log_update AFTER UPDATE ON price
WHEN (SELECT logging FROM session_state) = 1 AND 'manual' IN (OLD.source, NEW.source)
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'price', NEW.security_id, 'update',
           json_object('security_id', OLD.security_id, 'date', OLD.date, 'price', OLD.price, 'source', OLD.source),
           json_object('security_id', NEW.security_id, 'date', NEW.date, 'price', NEW.price, 'source', NEW.source)
    FROM session_state;
END;

CREATE TRIGGER price_log_delete AFTER DELETE ON price
WHEN (SELECT logging FROM session_state) = 1 AND OLD.source = 'manual'
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'price', OLD.security_id, 'delete',
           json_object('security_id', OLD.security_id, 'date', OLD.date, 'price', OLD.price, 'source', OLD.source),
           NULL
    FROM session_state;
END;

CREATE TRIGGER reconciliation_log_insert AFTER INSERT ON reconciliation
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'reconciliation', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'account_id', NEW.account_id,
                       'statement_date', NEW.statement_date,
                       'ending_balance', NEW.ending_balance)
    FROM session_state;
END;

CREATE TRIGGER reconciliation_log_update AFTER UPDATE ON reconciliation
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'reconciliation', NEW.id, 'update',
           json_object('id', OLD.id, 'account_id', OLD.account_id,
                       'statement_date', OLD.statement_date,
                       'ending_balance', OLD.ending_balance),
           json_object('id', NEW.id, 'account_id', NEW.account_id,
                       'statement_date', NEW.statement_date,
                       'ending_balance', NEW.ending_balance)
    FROM session_state;
END;

CREATE TRIGGER reconciliation_log_delete AFTER DELETE ON reconciliation
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'reconciliation', OLD.id, 'delete',
           json_object('id', OLD.id, 'account_id', OLD.account_id,
                       'statement_date', OLD.statement_date,
                       'ending_balance', OLD.ending_balance),
           NULL
    FROM session_state;
END;

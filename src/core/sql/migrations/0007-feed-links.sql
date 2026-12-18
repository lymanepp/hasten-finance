-- SPDX-License-Identifier: GPL-3.0-or-later
-- Migration 7: feed links, ignored feed items and renaming rules (phase 4,
-- decisions 9 and 10 in docs/DATABASE.md). All three are things the person
-- changes, so they are in the edit history and a bulk deletion of one is
-- recorded in outside_delete, as for feed_match. feed_link has a two-column
-- key, so its change_log row_id is the row's rowid; undo finds the row by
-- its key columns in the logged JSON.
CREATE TABLE feed_link (
    provider TEXT NOT NULL CHECK (provider <> ''),
    external_account_id TEXT NOT NULL CHECK (external_account_id <> ''),
    account_id INTEGER NOT NULL REFERENCES account (id),
    -- Items posted before it are skipped: the history already holds them.
    start_date TEXT NOT NULL CHECK (date(start_date) IS start_date),
    PRIMARY KEY (provider, external_account_id),
    UNIQUE (account_id, provider)
) STRICT;

CREATE TABLE feed_ignore (
    feed_item_id INTEGER PRIMARY KEY REFERENCES feed_item (id) ON DELETE CASCADE
) STRICT;

CREATE TABLE rename_rule (
    id INTEGER PRIMARY KEY,
    pattern TEXT NOT NULL COLLATE NOCASE CHECK (pattern <> ''),
    match_kind TEXT NOT NULL CHECK (match_kind IN ('exact', 'start')),
    payee TEXT NOT NULL CHECK (payee <> ''),
    category_id INTEGER REFERENCES category (id),
    UNIQUE (match_kind, pattern)
) STRICT;

CREATE TRIGGER feed_ignore_log_delete AFTER DELETE ON feed_ignore
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_ignore', OLD.feed_item_id, 'delete', json_object('feed_item_id', OLD.feed_item_id), NULL
    FROM session_state;
END;

CREATE TRIGGER feed_ignore_log_insert AFTER INSERT ON feed_ignore
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_ignore', NEW.feed_item_id, 'insert', NULL, json_object('feed_item_id', NEW.feed_item_id)
    FROM session_state;
END;

CREATE TRIGGER feed_ignore_log_update AFTER UPDATE ON feed_ignore
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_ignore', NEW.feed_item_id, 'update', json_object('feed_item_id', OLD.feed_item_id), json_object('feed_item_id', NEW.feed_item_id)
    FROM session_state;
END;

CREATE TRIGGER feed_ignore_outside_delete AFTER DELETE ON feed_ignore
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'feed_ignore', json_array(OLD.feed_item_id), group_id FROM session_state;
END;

CREATE TRIGGER feed_link_log_delete AFTER DELETE ON feed_link
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_link', OLD.rowid, 'delete', json_object('provider', OLD.provider, 'external_account_id', OLD.external_account_id, 'account_id', OLD.account_id, 'start_date', OLD.start_date), NULL
    FROM session_state;
END;

CREATE TRIGGER feed_link_log_insert AFTER INSERT ON feed_link
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_link', NEW.rowid, 'insert', NULL, json_object('provider', NEW.provider, 'external_account_id', NEW.external_account_id, 'account_id', NEW.account_id, 'start_date', NEW.start_date)
    FROM session_state;
END;

CREATE TRIGGER feed_link_log_update AFTER UPDATE ON feed_link
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_link', NEW.rowid, 'update', json_object('provider', OLD.provider, 'external_account_id', OLD.external_account_id, 'account_id', OLD.account_id, 'start_date', OLD.start_date), json_object('provider', NEW.provider, 'external_account_id', NEW.external_account_id, 'account_id', NEW.account_id, 'start_date', NEW.start_date)
    FROM session_state;
END;

CREATE TRIGGER feed_link_outside_delete AFTER DELETE ON feed_link
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'feed_link', json_array(OLD.provider, OLD.external_account_id), group_id FROM session_state;
END;

CREATE TRIGGER rename_rule_log_delete AFTER DELETE ON rename_rule
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'rename_rule', OLD.id, 'delete', json_object('id', OLD.id, 'pattern', OLD.pattern, 'match_kind', OLD.match_kind, 'payee', OLD.payee, 'category_id', OLD.category_id), NULL
    FROM session_state;
END;

CREATE TRIGGER rename_rule_log_insert AFTER INSERT ON rename_rule
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'rename_rule', NEW.id, 'insert', NULL, json_object('id', NEW.id, 'pattern', NEW.pattern, 'match_kind', NEW.match_kind, 'payee', NEW.payee, 'category_id', NEW.category_id)
    FROM session_state;
END;

CREATE TRIGGER rename_rule_log_update AFTER UPDATE ON rename_rule
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'rename_rule', NEW.id, 'update', json_object('id', OLD.id, 'pattern', OLD.pattern, 'match_kind', OLD.match_kind, 'payee', OLD.payee, 'category_id', OLD.category_id), json_object('id', NEW.id, 'pattern', NEW.pattern, 'match_kind', NEW.match_kind, 'payee', NEW.payee, 'category_id', NEW.category_id)
    FROM session_state;
END;

CREATE TRIGGER rename_rule_outside_delete AFTER DELETE ON rename_rule
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'rename_rule', json_array(OLD.id), group_id FROM session_state;
END;

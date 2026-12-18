-- SPDX-License-Identifier: GPL-3.0-or-later
-- Migration 8: the connections to feed providers (their IDs are what
-- `provider` holds in the tables below and in migration 7's), feed accounts the person chose to ignore (decision 9 in
-- docs/DATABASE.md), the provider's reported balances and the time of the
-- last download. A feed account that is neither linked nor ignored is
-- new. The row is the person's choice, so it is in the edit history, and a
-- bulk deletion of one is recorded in outside_delete, as for feed_link. The
-- key has two columns, so change_log's row_id is the row's rowid and undo
-- finds the row by its key columns in the logged JSON.
-- A connection to a provider, made when its token is claimed. The secret is in
-- the OS credential store under credential_name, never here. The feed tables
-- can't reference it (migration 7's can't be rebuilt), so storing a download
-- or a link checks it. The person's data, so in the edit history; a bulk
-- deletion is recorded in outside_delete.
CREATE TABLE feed_connection (
    id TEXT PRIMARY KEY CHECK (id <> ''),
    kind TEXT NOT NULL CHECK (kind IN ('simplefin')),
    credential_name TEXT NOT NULL CHECK (credential_name <> ''),
    created TEXT NOT NULL CHECK (created GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z')
) STRICT;

CREATE TABLE feed_account_ignore (
    provider TEXT NOT NULL CHECK (provider <> ''),
    external_account_id TEXT NOT NULL CHECK (external_account_id <> ''),
    PRIMARY KEY (provider, external_account_id)
) STRICT;

-- What the provider reported, kept like feed_item: downloaded, not typed, so
-- never in the edit history. One balance per account per day; a newer report
-- for the same day replaces it. The register shows the latest as the online
-- balance, and the matcher checks its running balance against these.
CREATE TABLE feed_balance (
    provider TEXT NOT NULL CHECK (provider <> ''),
    external_account_id TEXT NOT NULL CHECK (external_account_id <> ''),
    balance_date TEXT NOT NULL CHECK (date(balance_date) IS balance_date),
    balance INTEGER NOT NULL, -- cents
    PRIMARY KEY (provider, external_account_id, balance_date)
) STRICT, WITHOUT ROWID;

-- When each connection last downloaded successfully (ISO 8601, UTC). Not logged.
CREATE TABLE feed_sync (
    provider TEXT PRIMARY KEY CHECK (provider <> ''),
    last_download TEXT NOT NULL CHECK (last_download GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z')
) STRICT, WITHOUT ROWID;

CREATE TRIGGER feed_account_ignore_log_delete AFTER DELETE ON feed_account_ignore
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_account_ignore', OLD.rowid, 'delete', json_object('provider', OLD.provider, 'external_account_id', OLD.external_account_id), NULL
    FROM session_state;
END;

CREATE TRIGGER feed_account_ignore_log_insert AFTER INSERT ON feed_account_ignore
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_account_ignore', NEW.rowid, 'insert', NULL, json_object('provider', NEW.provider, 'external_account_id', NEW.external_account_id)
    FROM session_state;
END;

CREATE TRIGGER feed_account_ignore_log_update AFTER UPDATE ON feed_account_ignore
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_account_ignore', NEW.rowid, 'update', json_object('provider', OLD.provider, 'external_account_id', OLD.external_account_id), json_object('provider', NEW.provider, 'external_account_id', NEW.external_account_id)
    FROM session_state;
END;

CREATE TRIGGER feed_account_ignore_outside_delete AFTER DELETE ON feed_account_ignore
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'feed_account_ignore', json_array(OLD.provider, OLD.external_account_id), group_id FROM session_state;
END;

CREATE TRIGGER feed_connection_log_delete AFTER DELETE ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', OLD.rowid, 'delete', json_object('id', OLD.id, 'kind', OLD.kind, 'credential_name', OLD.credential_name, 'created', OLD.created), NULL
    FROM session_state;
END;

CREATE TRIGGER feed_connection_log_insert AFTER INSERT ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', NEW.rowid, 'insert', NULL, json_object('id', NEW.id, 'kind', NEW.kind, 'credential_name', NEW.credential_name, 'created', NEW.created)
    FROM session_state;
END;

CREATE TRIGGER feed_connection_log_update AFTER UPDATE ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', NEW.rowid, 'update', json_object('id', OLD.id, 'kind', OLD.kind, 'credential_name', OLD.credential_name, 'created', OLD.created), json_object('id', NEW.id, 'kind', NEW.kind, 'credential_name', NEW.credential_name, 'created', NEW.created)
    FROM session_state;
END;

CREATE TRIGGER feed_connection_outside_delete AFTER DELETE ON feed_connection
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'feed_connection', json_array(OLD.id), group_id FROM session_state;
END;

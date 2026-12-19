-- SPDX-License-Identifier: GPL-3.0-or-later
-- Connection names are editable ledger data. Downloaded account details and
-- the safe last failure code are operational metadata, not edit history.
ALTER TABLE feed_connection ADD COLUMN name TEXT NOT NULL DEFAULT 'SimpleFIN'
    CHECK (length(trim(name)) > 0);

DROP TRIGGER feed_connection_log_delete;
CREATE TRIGGER feed_connection_log_delete AFTER DELETE ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', OLD.rowid, 'delete', json_object('id', OLD.id, 'kind', OLD.kind, 'credential_name', OLD.credential_name, 'created', OLD.created, 'disconnected', OLD.disconnected, 'name', OLD.name), NULL
    FROM session_state;
END;

DROP TRIGGER feed_connection_log_insert;
CREATE TRIGGER feed_connection_log_insert AFTER INSERT ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', NEW.rowid, 'insert', NULL, json_object('id', NEW.id, 'kind', NEW.kind, 'credential_name', NEW.credential_name, 'created', NEW.created, 'disconnected', NEW.disconnected, 'name', NEW.name)
    FROM session_state;
END;

DROP TRIGGER feed_connection_log_update;
CREATE TRIGGER feed_connection_log_update AFTER UPDATE ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', NEW.rowid, 'update', json_object('id', OLD.id, 'kind', OLD.kind, 'credential_name', OLD.credential_name, 'created', OLD.created, 'disconnected', OLD.disconnected, 'name', OLD.name), json_object('id', NEW.id, 'kind', NEW.kind, 'credential_name', NEW.credential_name, 'created', NEW.created, 'disconnected', NEW.disconnected, 'name', NEW.name)
    FROM session_state;
END;

CREATE TABLE feed_account_snapshot (
    provider TEXT NOT NULL CHECK (provider <> ''),
    external_account_id TEXT NOT NULL CHECK (external_account_id <> ''),
    institution TEXT NOT NULL DEFAULT '',
    name TEXT NOT NULL,
    balance INTEGER,
    balance_date TEXT NOT NULL DEFAULT '' CHECK (balance_date = '' OR date(balance_date) IS balance_date),
    last_seen TEXT NOT NULL CHECK (last_seen GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z'),
    PRIMARY KEY (provider, external_account_id)
) STRICT, WITHOUT ROWID;

CREATE TABLE feed_sync_failure (
    provider TEXT PRIMARY KEY CHECK (provider <> ''),
    failure TEXT NOT NULL CHECK (failure IN ('needs_sign_in', 'download_failed'))
) STRICT, WITHOUT ROWID;

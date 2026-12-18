-- SPDX-License-Identifier: GPL-3.0-or-later
-- Disconnect retains links and history. Record both images, including the
-- timestamp, without changing the primary key or outside-delete trigger.
ALTER TABLE feed_connection ADD COLUMN disconnected TEXT
    CHECK (disconnected IS NULL OR (length(disconnected)=20 AND datetime(disconnected) IS NOT NULL));

DROP TRIGGER feed_connection_log_delete;
CREATE TRIGGER feed_connection_log_delete AFTER DELETE ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', OLD.rowid, 'delete', json_object('id', OLD.id, 'kind', OLD.kind, 'credential_name', OLD.credential_name, 'created', OLD.created, 'disconnected', OLD.disconnected), NULL
    FROM session_state;
END;

DROP TRIGGER feed_connection_log_insert;
CREATE TRIGGER feed_connection_log_insert AFTER INSERT ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', NEW.rowid, 'insert', NULL, json_object('id', NEW.id, 'kind', NEW.kind, 'credential_name', NEW.credential_name, 'created', NEW.created, 'disconnected', NEW.disconnected)
    FROM session_state;
END;

DROP TRIGGER feed_connection_log_update;
CREATE TRIGGER feed_connection_log_update AFTER UPDATE ON feed_connection
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_connection', NEW.rowid, 'update', json_object('id', OLD.id, 'kind', OLD.kind, 'credential_name', OLD.credential_name, 'created', OLD.created, 'disconnected', OLD.disconnected), json_object('id', NEW.id, 'kind', NEW.kind, 'credential_name', NEW.credential_name, 'created', NEW.created, 'disconnected', NEW.disconnected)
    FROM session_state;
END;

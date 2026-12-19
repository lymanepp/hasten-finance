-- Preserve replaced IDs on the link so later moves still find older downloads.
ALTER TABLE feed_link ADD COLUMN replaced_external_ids TEXT NOT NULL DEFAULT '[]'
    CHECK (json_valid(replaced_external_ids) AND json_type(replaced_external_ids)='array');

DROP TRIGGER IF EXISTS feed_link_log_delete;
DROP TRIGGER IF EXISTS feed_link_log_insert;
DROP TRIGGER IF EXISTS feed_link_log_update;
CREATE TRIGGER feed_link_log_delete AFTER DELETE ON feed_link WHEN (SELECT logging FROM session_state)=1 BEGIN
    INSERT INTO change_log(group_id,table_name,row_id,action,before,after)
    SELECT group_id,'feed_link',OLD.rowid,'delete',json_object('provider',OLD.provider,'external_account_id',OLD.external_account_id,'account_id',OLD.account_id,'start_date',OLD.start_date,'replaced_external_ids',OLD.replaced_external_ids),NULL FROM session_state;
END;
CREATE TRIGGER feed_link_log_insert AFTER INSERT ON feed_link WHEN (SELECT logging FROM session_state)=1 BEGIN
    INSERT INTO change_log(group_id,table_name,row_id,action,before,after)
    SELECT group_id,'feed_link',NEW.rowid,'insert',NULL,json_object('provider',NEW.provider,'external_account_id',NEW.external_account_id,'account_id',NEW.account_id,'start_date',NEW.start_date,'replaced_external_ids',NEW.replaced_external_ids) FROM session_state;
END;
CREATE TRIGGER feed_link_log_update AFTER UPDATE ON feed_link WHEN (SELECT logging FROM session_state)=1 BEGIN
    INSERT INTO change_log(group_id,table_name,row_id,action,before,after)
    SELECT group_id,'feed_link',NEW.rowid,'update',json_object('provider',OLD.provider,'external_account_id',OLD.external_account_id,'account_id',OLD.account_id,'start_date',OLD.start_date,'replaced_external_ids',OLD.replaced_external_ids),json_object('provider',NEW.provider,'external_account_id',NEW.external_account_id,'account_id',NEW.account_id,'start_date',NEW.start_date,'replaced_external_ids',NEW.replaced_external_ids) FROM session_state;
END;

-- A link move includes current and replaced IDs, never unrelated items from
-- the same provider.
DROP TRIGGER IF EXISTS feed_link_move_pending_update;
CREATE TRIGGER feed_link_move_pending_update AFTER UPDATE OF account_id ON feed_link
WHEN OLD.account_id <> NEW.account_id
BEGIN
    INSERT OR IGNORE INTO feed_link_pending_origin(feed_item_id,account_id)
    SELECT f.id,f.account_id FROM feed_item f
    WHERE f.provider=NEW.provider
      AND (f.external_account_id IN (OLD.external_account_id,NEW.external_account_id)
           OR f.external_account_id IN (SELECT value FROM json_each(NEW.replaced_external_ids)))
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=f.id)
      AND NOT EXISTS (SELECT 1 FROM feed_ignore WHERE feed_item_id=f.id);
    UPDATE feed_item SET account_id=NEW.account_id
    WHERE provider=NEW.provider
      AND (external_account_id IN (OLD.external_account_id,NEW.external_account_id)
           OR external_account_id IN (SELECT value FROM json_each(NEW.replaced_external_ids)))
      AND account_id=OLD.account_id
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=feed_item.id)
      AND NOT EXISTS (SELECT 1 FROM feed_ignore WHERE feed_item_id=feed_item.id);
    DELETE FROM feed_link_pending_origin
    WHERE account_id=NEW.account_id AND feed_item_id IN (
        SELECT f.id FROM feed_item f WHERE f.provider=NEW.provider
          AND (f.external_account_id IN (OLD.external_account_id,NEW.external_account_id)
               OR f.external_account_id IN (SELECT value FROM json_each(NEW.replaced_external_ids)))
          AND f.account_id=NEW.account_id);
END;

-- Ignored items are not pending, and an insert-move has the same undo
-- bookkeeping rules as an update-move.
DROP TRIGGER IF EXISTS feed_link_move_pending_insert;
CREATE TRIGGER feed_link_move_pending_insert AFTER INSERT ON feed_link
BEGIN
    INSERT OR IGNORE INTO feed_link_pending_origin(feed_item_id,account_id)
    SELECT f.id,f.account_id FROM feed_item f
    WHERE f.provider=NEW.provider AND (f.external_account_id=NEW.external_account_id
      OR f.external_account_id IN (SELECT value FROM json_each(NEW.replaced_external_ids)))
      AND f.account_id<>NEW.account_id
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=f.id)
      AND NOT EXISTS (SELECT 1 FROM feed_ignore WHERE feed_item_id=f.id);
    UPDATE feed_item SET account_id=NEW.account_id
    WHERE provider=NEW.provider AND (external_account_id=NEW.external_account_id
      OR external_account_id IN (SELECT value FROM json_each(NEW.replaced_external_ids)))
      AND account_id<>NEW.account_id
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=feed_item.id)
      AND NOT EXISTS (SELECT 1 FROM feed_ignore WHERE feed_item_id=feed_item.id);
END;

-- Once a row is matched or ignored, its old pending location is no longer
-- needed for a future link replay.
DROP TRIGGER IF EXISTS feed_link_pending_origin_match;
CREATE TRIGGER feed_link_pending_origin_match AFTER INSERT ON feed_match
BEGIN
    DELETE FROM feed_link_pending_origin WHERE feed_item_id=NEW.feed_item_id;
END;

DROP TRIGGER IF EXISTS feed_link_pending_origin_ignore;
CREATE TRIGGER feed_link_pending_origin_ignore AFTER INSERT ON feed_ignore
BEGIN
    DELETE FROM feed_link_pending_origin WHERE feed_item_id=NEW.feed_item_id;
END;

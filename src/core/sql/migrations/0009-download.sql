-- SPDX-License-Identifier: GPL-3.0-or-later
-- Keep existing feed_match rows and their logged images compatible.
CREATE INDEX feed_match_txn ON feed_match(txn_id);

CREATE TABLE feed_match_state (
    feed_item_id INTEGER PRIMARY KEY REFERENCES feed_match(feed_item_id) ON DELETE CASCADE,
    prior_cleared INTEGER NOT NULL CHECK (prior_cleared IN (0, 1)),
    accepted INTEGER NOT NULL CHECK (accepted IN (0, 1))
) STRICT;

-- A void entry cannot account for a bank posting. History replay already
-- contains the deletion and must verify the original rows itself.
CREATE TRIGGER release_void_download BEFORE UPDATE OF void ON txn
WHEN NEW.void = 1 AND OLD.void = 0 AND (SELECT logging OR NOT indexing FROM session_state)
BEGIN
    DELETE FROM feed_match WHERE txn_id = OLD.id;
END;

CREATE TRIGGER feed_match_state_log_delete AFTER DELETE ON feed_match_state
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_match_state', OLD.feed_item_id, 'delete', json_object('feed_item_id', OLD.feed_item_id, 'prior_cleared', OLD.prior_cleared, 'accepted', OLD.accepted), NULL
    FROM session_state;
END;

CREATE TRIGGER feed_match_state_log_insert AFTER INSERT ON feed_match_state
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_match_state', NEW.feed_item_id, 'insert', NULL, json_object('feed_item_id', NEW.feed_item_id, 'prior_cleared', NEW.prior_cleared, 'accepted', NEW.accepted)
    FROM session_state;
END;

CREATE TRIGGER feed_match_state_log_update AFTER UPDATE ON feed_match_state
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_match_state', NEW.feed_item_id, 'update', json_object('feed_item_id', OLD.feed_item_id, 'prior_cleared', OLD.prior_cleared, 'accepted', OLD.accepted), json_object('feed_item_id', NEW.feed_item_id, 'prior_cleared', NEW.prior_cleared, 'accepted', NEW.accepted)
    FROM session_state;
END;

CREATE TRIGGER feed_match_state_outside_delete AFTER DELETE ON feed_match_state
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'feed_match_state', json_array(OLD.feed_item_id), group_id FROM session_state;
END;

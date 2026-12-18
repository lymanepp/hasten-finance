-- SPDX-License-Identifier: GPL-3.0-or-later
-- Migration 6: rows a bulk write (an import, a download) deleted, outside
-- the edit history, and when (phase 3b, step 6). A row with the same key may
-- have taken its place, looking just like it but for rows elsewhere, such
-- as a transaction's lines: undo and redo of a change older than the
-- deletion are refused for it. Keyed by the row's whole primary key, as a
-- JSON array. A bulk write is the one with both logging and indexing off; a
-- replay of the edit history turns only logging off. The connection turns
-- recursive triggers on, so a row INSERT OR REPLACE removes counts too.
CREATE TABLE outside_delete (
    table_name TEXT NOT NULL,
    row_key TEXT NOT NULL,
    group_id INTEGER NOT NULL, -- the write that deleted it, as session_state counts them
    PRIMARY KEY (table_name, row_key)
) STRICT, WITHOUT ROWID;

CREATE TRIGGER account_outside_delete AFTER DELETE ON account
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'account', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER category_outside_delete AFTER DELETE ON category
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'category', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER feed_match_outside_delete AFTER DELETE ON feed_match
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'feed_match', json_array(OLD.feed_item_id), group_id FROM session_state;
END;

CREATE TRIGGER invest_outside_delete AFTER DELETE ON invest
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'invest', json_array(OLD.txn_id), group_id FROM session_state;
END;

CREATE TRIGGER memorized_line_outside_delete AFTER DELETE ON memorized_line
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'memorized_line', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER memorized_line_tag_outside_delete AFTER DELETE ON memorized_line_tag
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'memorized_line_tag', json_array(OLD.line_id, OLD.tag_id), group_id FROM session_state;
END;

CREATE TRIGGER memorized_payee_outside_delete AFTER DELETE ON memorized_payee
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'memorized_payee', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER price_outside_delete AFTER DELETE ON price
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'price', json_array(OLD.security_id, OLD.date), group_id FROM session_state;
END;

CREATE TRIGGER reconciliation_outside_delete AFTER DELETE ON reconciliation
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'reconciliation', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER review_outside_delete AFTER DELETE ON review
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'review', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER security_outside_delete AFTER DELETE ON security
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'security', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER split_outside_delete AFTER DELETE ON split
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'split', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER split_tag_outside_delete AFTER DELETE ON split_tag
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'split_tag', json_array(OLD.split_id, OLD.tag_id), group_id FROM session_state;
END;

CREATE TRIGGER tag_outside_delete AFTER DELETE ON tag
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'tag', json_array(OLD.id), group_id FROM session_state;
END;

CREATE TRIGGER txn_outside_delete AFTER DELETE ON txn
WHEN (SELECT logging = 0 AND indexing = 0 FROM session_state)
BEGIN
    INSERT OR REPLACE INTO outside_delete (table_name, row_key, group_id)
    SELECT 'txn', json_array(OLD.id), group_id FROM session_state;
END;

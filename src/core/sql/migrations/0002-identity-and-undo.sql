-- SPDX-License-Identifier: GPL-3.0-or-later
-- Migration 2: tell Hasten files apart, and keep in the edit history the
-- rows undo must bring back (docs/ARCHITECTURE_REVIEW.md, findings 2 and 4).

-- 'Hstn': marks the file as Hasten's, so the program can refuse any other
-- SQLite file before changing it. A version 1 file is recognized by its
-- tables instead (core::openSchema) and gets the mark when upgraded.
PRAGMA application_id = 1215525998;

-- A review item is the permission that lets a known exception stand, so it
-- is part of the history: deleting a transaction deletes its items with it,
-- and undo must restore them in the same step, or the restored transaction
-- would be refused. Items the importer adds aren't logged (bulk writes skip
-- the history); resolving or deleting one later is.
CREATE TRIGGER review_log_insert AFTER INSERT ON review
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'review', NEW.id, 'insert', NULL, json_object('id', NEW.id, 'kind', NEW.kind, 'txn_id', NEW.txn_id, 'split_id', NEW.split_id, 'state', NEW.state, 'detail', NEW.detail, 'resolved', NEW.resolved)
    FROM session_state;
END;

CREATE TRIGGER review_log_update AFTER UPDATE ON review
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'review', NEW.id, 'update', json_object('id', OLD.id, 'kind', OLD.kind, 'txn_id', OLD.txn_id, 'split_id', OLD.split_id, 'state', OLD.state, 'detail', OLD.detail, 'resolved', OLD.resolved), json_object('id', NEW.id, 'kind', NEW.kind, 'txn_id', NEW.txn_id, 'split_id', NEW.split_id, 'state', NEW.state, 'detail', NEW.detail, 'resolved', NEW.resolved)
    FROM session_state;
END;

CREATE TRIGGER review_log_delete AFTER DELETE ON review
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'review', OLD.id, 'delete', json_object('id', OLD.id, 'kind', OLD.kind, 'txn_id', OLD.txn_id, 'split_id', OLD.split_id, 'state', OLD.state, 'detail', OLD.detail, 'resolved', OLD.resolved), NULL
    FROM session_state;
END;

-- A bank-download match you confirmed is lost when its transaction is
-- deleted, so it is logged too.
CREATE TRIGGER feed_match_log_insert AFTER INSERT ON feed_match
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_match', NEW.feed_item_id, 'insert', NULL, json_object('feed_item_id', NEW.feed_item_id, 'txn_id', NEW.txn_id)
    FROM session_state;
END;

CREATE TRIGGER feed_match_log_update AFTER UPDATE ON feed_match
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_match', NEW.feed_item_id, 'update', json_object('feed_item_id', OLD.feed_item_id, 'txn_id', OLD.txn_id), json_object('feed_item_id', NEW.feed_item_id, 'txn_id', NEW.txn_id)
    FROM session_state;
END;

CREATE TRIGGER feed_match_log_delete AFTER DELETE ON feed_match
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'feed_match', OLD.feed_item_id, 'delete', json_object('feed_item_id', OLD.feed_item_id, 'txn_id', OLD.txn_id), NULL
    FROM session_state;
END;

-- Deleting a security deletes its prices. Every deleted price is logged,
-- whatever its source, so undoing the deletion brings its history back.
-- Adding and changing prices is still logged only for prices entered by hand.
DROP TRIGGER price_log_delete;
CREATE TRIGGER price_log_delete AFTER DELETE ON price
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'price', OLD.security_id, 'delete', json_object('security_id', OLD.security_id, 'date', OLD.date, 'price', OLD.price, 'source', OLD.source), NULL
    FROM session_state;
END;

-- Preserve the link to the permanent imported record across delete/restore.
DROP TRIGGER txn_log_insert;
DROP TRIGGER txn_log_update;
DROP TRIGGER txn_log_delete;
CREATE TRIGGER txn_log_insert AFTER INSERT ON txn
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'txn', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'account_id', NEW.account_id, 'date', NEW.date,
                       'num', NEW.num, 'payee', NEW.payee, 'memo', NEW.memo,
                       'cleared', NEW.cleared, 'void', NEW.void, 'source_id', NEW.source_id)
    FROM session_state;
END;

CREATE TRIGGER txn_log_update AFTER UPDATE ON txn
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'txn', NEW.id, 'update',
           json_object('id', OLD.id, 'account_id', OLD.account_id, 'date', OLD.date,
                       'num', OLD.num, 'payee', OLD.payee, 'memo', OLD.memo,
                       'cleared', OLD.cleared, 'void', OLD.void, 'source_id', OLD.source_id),
           json_object('id', NEW.id, 'account_id', NEW.account_id, 'date', NEW.date,
                       'num', NEW.num, 'payee', NEW.payee, 'memo', NEW.memo,
                       'cleared', NEW.cleared, 'void', NEW.void, 'source_id', NEW.source_id)
    FROM session_state;
END;

CREATE TRIGGER txn_log_delete AFTER DELETE ON txn
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'txn', OLD.id, 'delete',
           json_object('id', OLD.id, 'account_id', OLD.account_id, 'date', OLD.date,
                       'num', OLD.num, 'payee', OLD.payee, 'memo', OLD.memo,
                       'cleared', OLD.cleared, 'void', OLD.void, 'source_id', OLD.source_id),
           NULL
    FROM session_state;
END;

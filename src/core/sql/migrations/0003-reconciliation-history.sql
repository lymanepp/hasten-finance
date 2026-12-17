-- SPDX-License-Identifier: GPL-3.0-or-later
-- Migration 3: keep a reconciliation's completion time in the edit history,
-- so undoing its deletion restores the original time rather than the time
-- of the undo. Found by tests/ledger_integrity_test.cpp (images). History
-- written before this upgrade keeps its rows as they were.

DROP TRIGGER reconciliation_log_insert;
DROP TRIGGER reconciliation_log_update;
DROP TRIGGER reconciliation_log_delete;

CREATE TRIGGER reconciliation_log_insert AFTER INSERT ON reconciliation
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'reconciliation', NEW.id, 'insert',
           NULL,
           json_object('id', NEW.id, 'account_id', NEW.account_id,
                       'statement_date', NEW.statement_date,
                       'ending_balance', NEW.ending_balance,
                       'completed_at', NEW.completed_at)
    FROM session_state;
END;

CREATE TRIGGER reconciliation_log_update AFTER UPDATE ON reconciliation
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'reconciliation', NEW.id, 'update',
           json_object('id', OLD.id, 'account_id', OLD.account_id,
                       'statement_date', OLD.statement_date,
                       'ending_balance', OLD.ending_balance,
                       'completed_at', OLD.completed_at),
           json_object('id', NEW.id, 'account_id', NEW.account_id,
                       'statement_date', NEW.statement_date,
                       'ending_balance', NEW.ending_balance,
                       'completed_at', NEW.completed_at)
    FROM session_state;
END;

CREATE TRIGGER reconciliation_log_delete AFTER DELETE ON reconciliation
WHEN (SELECT logging FROM session_state) = 1
BEGIN
    INSERT INTO change_log (group_id, table_name, row_id, action, before, after)
    SELECT group_id, 'reconciliation', OLD.id, 'delete',
           json_object('id', OLD.id, 'account_id', OLD.account_id,
                       'statement_date', OLD.statement_date,
                       'ending_balance', OLD.ending_balance,
                       'completed_at', OLD.completed_at),
           NULL
    FROM session_state;
END;

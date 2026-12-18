-- A row INSERT OR REPLACE removes runs the delete triggers too, so the
-- edit history and migration 6's record of bulk deletions see it. The one
-- trigger that writes a table with triggers, category_kind_cascade, stops
-- where the kind is already the parent's.
PRAGMA recursive_triggers = ON;
-- SPDX-License-Identifier: GPL-3.0-or-later
-- Run on every connection by core::Ledger; not part of the saved schema.
--
-- Temporary triggers note every transaction a change touches, including the
-- other side of a transfer, so the write path checks only those against the
-- violations view before committing. Every table a rule in the view reads
-- needs a trigger here, or a guard that refuses ordinary changes to it
-- (invest_action). Category changes can't break a rule in the view.

CREATE TEMP TABLE IF NOT EXISTS touched (id INTEGER); -- Repeats are harmless.
CREATE TEMP TRIGGER IF NOT EXISTS touched_txn_insert AFTER INSERT ON main.txn BEGIN
    INSERT INTO touched VALUES (NEW.id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_txn_update AFTER UPDATE ON main.txn BEGIN
    INSERT INTO touched VALUES (OLD.id), (NEW.id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_split_insert AFTER INSERT ON main.split BEGIN
    INSERT INTO touched VALUES (NEW.txn_id);
    INSERT INTO touched SELECT txn_id FROM main.split WHERE id = NEW.partner_id;
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_split_update AFTER UPDATE ON main.split BEGIN
    INSERT INTO touched VALUES (OLD.txn_id), (NEW.txn_id);
    INSERT INTO touched SELECT txn_id FROM main.split WHERE id IN (OLD.partner_id, NEW.partner_id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_split_delete BEFORE DELETE ON main.split BEGIN
    INSERT INTO touched VALUES (OLD.txn_id);
    INSERT INTO touched SELECT txn_id FROM main.split WHERE id = OLD.partner_id OR partner_id = OLD.id;
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_invest_insert AFTER INSERT ON main.invest BEGIN
    INSERT INTO touched VALUES (NEW.txn_id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_invest_update AFTER UPDATE ON main.invest BEGIN
    INSERT INTO touched VALUES (OLD.txn_id), (NEW.txn_id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_invest_delete AFTER DELETE ON main.invest BEGIN
    INSERT INTO touched VALUES (OLD.txn_id);
END;
-- Whether an account holds investments decides a rule for every one of its transactions.
CREATE TEMP TRIGGER IF NOT EXISTS touched_account_kind AFTER UPDATE OF kind ON main.account BEGIN
    INSERT INTO touched SELECT id FROM main.txn WHERE account_id = NEW.id;
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_review_update AFTER UPDATE ON main.review BEGIN
    INSERT INTO touched VALUES (OLD.txn_id), (NEW.txn_id);
END;
CREATE TEMP TRIGGER IF NOT EXISTS touched_review_delete AFTER DELETE ON main.review BEGIN
    INSERT INTO touched VALUES (OLD.txn_id);
END;

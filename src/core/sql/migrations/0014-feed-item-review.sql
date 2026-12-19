-- SPDX-License-Identifier: GPL-3.0-or-later
-- Keep provider versions and user review decisions independently. The view
-- is the sole read path for the values used by matching and the register.
ALTER TABLE feed_conflict ADD COLUMN resolved INTEGER NOT NULL DEFAULT 0 CHECK (resolved IN (0,1));

CREATE TABLE feed_item_review (
    feed_item_id INTEGER PRIMARY KEY REFERENCES feed_item(id),
    posted TEXT NOT NULL CHECK (date(posted) IS posted),
    amount INTEGER NOT NULL,
    description TEXT NOT NULL
) STRICT;

CREATE VIEW effective_feed_item AS
SELECT f.id, f.account_id, f.provider, f.provider_txn_id,
       coalesce(r.posted, f.posted) AS posted,
       coalesce(r.amount, f.amount) AS amount,
       coalesce(r.description, f.description) AS description,
       f.raw, f.external_account_id
FROM feed_item f LEFT JOIN feed_item_review r ON r.feed_item_id=f.id;

CREATE TRIGGER feed_conflict_log_insert AFTER INSERT ON feed_conflict
WHEN (SELECT logging FROM session_state)=1
BEGIN
  INSERT INTO change_log(group_id,table_name,row_id,action,after)
  VALUES((SELECT group_id FROM session_state),'feed_conflict',new.id,'insert',json_object(
    'id',new.id,'feed_item_id',new.feed_item_id,'external_account_id',new.external_account_id,
    'posted',new.posted,'amount',new.amount,'description',new.description,'raw',new.raw,
    'received',new.received,'resolved',new.resolved));
END;
CREATE TRIGGER feed_conflict_log_update AFTER UPDATE ON feed_conflict
WHEN (SELECT logging FROM session_state)=1
BEGIN
  INSERT INTO change_log(group_id,table_name,row_id,action,before,after)
  VALUES((SELECT group_id FROM session_state),'feed_conflict',new.id,'update',json_object(
    'id',old.id,'feed_item_id',old.feed_item_id,'external_account_id',old.external_account_id,
    'posted',old.posted,'amount',old.amount,'description',old.description,'raw',old.raw,
    'received',old.received,'resolved',old.resolved),json_object(
    'id',new.id,'feed_item_id',new.feed_item_id,'external_account_id',new.external_account_id,
    'posted',new.posted,'amount',new.amount,'description',new.description,'raw',new.raw,
    'received',new.received,'resolved',new.resolved));
END;
CREATE TRIGGER feed_conflict_log_delete AFTER DELETE ON feed_conflict
WHEN (SELECT logging FROM session_state)=1
BEGIN
  INSERT INTO change_log(group_id,table_name,row_id,action,before)
  VALUES((SELECT group_id FROM session_state),'feed_conflict',old.id,'delete',json_object(
    'id',old.id,'feed_item_id',old.feed_item_id,'external_account_id',old.external_account_id,
    'posted',old.posted,'amount',old.amount,'description',old.description,'raw',old.raw,
    'received',old.received,'resolved',old.resolved));
END;

CREATE TRIGGER feed_item_review_log_insert AFTER INSERT ON feed_item_review
WHEN (SELECT logging FROM session_state)=1
BEGIN
  INSERT INTO change_log(group_id,table_name,row_id,action,after)
  VALUES((SELECT group_id FROM session_state),'feed_item_review',new.feed_item_id,'insert',
    json_object('feed_item_id',new.feed_item_id,'posted',new.posted,'amount',new.amount,'description',new.description));
END;
CREATE TRIGGER feed_item_review_log_update AFTER UPDATE ON feed_item_review
WHEN (SELECT logging FROM session_state)=1
BEGIN
  INSERT INTO change_log(group_id,table_name,row_id,action,before,after)
  VALUES((SELECT group_id FROM session_state),'feed_item_review',new.feed_item_id,'update',
    json_object('feed_item_id',old.feed_item_id,'posted',old.posted,'amount',old.amount,'description',old.description),
    json_object('feed_item_id',new.feed_item_id,'posted',new.posted,'amount',new.amount,'description',new.description));
END;
CREATE TRIGGER feed_item_review_log_delete AFTER DELETE ON feed_item_review
WHEN (SELECT logging FROM session_state)=1
BEGIN
  INSERT INTO change_log(group_id,table_name,row_id,action,before)
  VALUES((SELECT group_id FROM session_state),'feed_item_review',old.feed_item_id,'delete',
    json_object('feed_item_id',old.feed_item_id,'posted',old.posted,'amount',old.amount,'description',old.description));
END;

CREATE TRIGGER feed_conflict_outside_delete AFTER DELETE ON feed_conflict
WHEN (SELECT logging=0 AND indexing=0 FROM session_state)
BEGIN
  INSERT OR REPLACE INTO outside_delete(table_name,row_key,group_id)
  SELECT 'feed_conflict',json_array(old.id),group_id FROM session_state;
END;
CREATE TRIGGER feed_item_review_outside_delete AFTER DELETE ON feed_item_review
WHEN (SELECT logging=0 AND indexing=0 FROM session_state)
BEGIN
  INSERT OR REPLACE INTO outside_delete(table_name,row_key,group_id)
  SELECT 'feed_item_review',json_array(old.feed_item_id),group_id FROM session_state;
END;

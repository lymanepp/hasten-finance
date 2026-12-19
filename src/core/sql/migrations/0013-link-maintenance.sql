-- Remember the original account for pending rows moved by a link insert or
-- update. This operational bookkeeping lets undoing a relink put them back.
CREATE TABLE feed_link_pending_origin (
    feed_item_id INTEGER PRIMARY KEY REFERENCES feed_item(id) ON DELETE CASCADE,
    account_id INTEGER NOT NULL REFERENCES account(id)
) STRICT;

-- Pending downloads follow the local account link, including rows retained
-- under older provider IDs. Accepted matches stay with their transactions.
CREATE TRIGGER feed_link_move_pending_update AFTER UPDATE OF account_id ON feed_link
WHEN OLD.account_id <> NEW.account_id
BEGIN
    INSERT OR IGNORE INTO feed_link_pending_origin(feed_item_id,account_id)
    SELECT f.id,f.account_id FROM feed_item f
    WHERE f.provider=NEW.provider AND f.account_id=OLD.account_id
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=f.id);
    UPDATE feed_item SET account_id = NEW.account_id
    WHERE account_id = OLD.account_id AND provider = NEW.provider
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id = feed_item.id);
    DELETE FROM feed_link_pending_origin
    WHERE account_id=NEW.account_id AND feed_item_id IN (
        SELECT f.id FROM feed_item f WHERE f.provider=NEW.provider AND f.account_id=NEW.account_id);
END;

-- Relinking an unlinked provider account moves its pending rows as well.
CREATE TRIGGER feed_link_move_pending_insert AFTER INSERT ON feed_link
BEGIN
    INSERT OR IGNORE INTO feed_link_pending_origin(feed_item_id,account_id)
    SELECT f.id,f.account_id FROM feed_item f
    WHERE f.provider=NEW.provider AND f.external_account_id=NEW.external_account_id
      AND f.account_id<>NEW.account_id
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=f.id);
    UPDATE feed_item SET account_id = NEW.account_id
    WHERE provider=NEW.provider AND external_account_id=NEW.external_account_id
      AND account_id<>NEW.account_id
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=feed_item.id);
END;

-- An ordinary unlink keeps pending rows where they are and resets their
-- movement baseline. Undoing a relink restores rows to their saved origin.
CREATE TRIGGER feed_link_unlink_pending AFTER DELETE ON feed_link
BEGIN
    UPDATE feed_item SET account_id=(
        SELECT o.account_id FROM feed_link_pending_origin o WHERE o.feed_item_id=feed_item.id)
    WHERE (SELECT logging FROM session_state)=0
      AND provider=OLD.provider AND account_id=OLD.account_id
      AND EXISTS (SELECT 1 FROM feed_link_pending_origin o WHERE o.feed_item_id=feed_item.id)
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id=feed_item.id);
    DELETE FROM feed_link_pending_origin
    WHERE feed_item_id IN (
        SELECT f.id FROM feed_item f WHERE f.provider=OLD.provider
          AND (f.account_id=OLD.account_id OR f.account_id=feed_link_pending_origin.account_id));
END;

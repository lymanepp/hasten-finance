-- Pending downloads follow a manually repaired link. Accepted matches remain
-- attached to their transactions, and this operational update is not logged.
CREATE TRIGGER feed_link_move_pending AFTER UPDATE OF account_id ON feed_link
WHEN OLD.account_id <> NEW.account_id
BEGIN
    UPDATE feed_item SET account_id = NEW.account_id
    WHERE account_id = OLD.account_id AND provider = NEW.provider
      AND external_account_id IN (OLD.external_account_id, NEW.external_account_id)
      AND NOT EXISTS (SELECT 1 FROM feed_match WHERE feed_item_id = feed_item.id);
END;

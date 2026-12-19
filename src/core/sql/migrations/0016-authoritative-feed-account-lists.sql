ALTER TABLE feed_account_snapshot ADD COLUMN account_generation INTEGER NOT NULL DEFAULT 0 CHECK (account_generation >= 0);
ALTER TABLE feed_sync ADD COLUMN account_generation INTEGER NOT NULL DEFAULT 0 CHECK (account_generation >= 0);
ALTER TABLE feed_sync ADD COLUMN account_list_complete INTEGER NOT NULL DEFAULT 0 CHECK (account_list_complete IN (0, 1));

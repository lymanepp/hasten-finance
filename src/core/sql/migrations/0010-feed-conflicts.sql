-- SPDX-License-Identifier: GPL-3.0-or-later
-- Existing items predate source account tracking. Like feed_item, incoming
-- versions are machine records and never part of editable history.
ALTER TABLE feed_item ADD COLUMN external_account_id TEXT;

CREATE TABLE feed_conflict (
    id INTEGER PRIMARY KEY,
    feed_item_id INTEGER NOT NULL REFERENCES feed_item(id),
    external_account_id TEXT NOT NULL,
    posted TEXT NOT NULL CHECK (date(posted) IS posted),
    amount INTEGER NOT NULL,
    description TEXT NOT NULL,
    raw TEXT NOT NULL,
    received TEXT NOT NULL,
    UNIQUE(feed_item_id, external_account_id, posted, amount, description)
) STRICT;

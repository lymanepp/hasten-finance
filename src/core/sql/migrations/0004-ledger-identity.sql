-- SPDX-License-Identifier: GPL-3.0-or-later
-- Migration 4: a random identity for each ledger, so its daily backups can't
-- be mistaken for another ledger's with the same name, such as one created
-- in its place (docs/PHASE_3B_STEPS_1_3_REVIEW.md, step 1). A copy of the
-- file, such as a backup, keeps it.
CREATE TABLE ledger_identity (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    uuid TEXT NOT NULL CHECK (length(uuid) = 32)
) STRICT;

INSERT INTO ledger_identity VALUES (1, lower(hex(randomblob(16))));

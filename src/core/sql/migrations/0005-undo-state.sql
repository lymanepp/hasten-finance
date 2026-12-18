-- SPDX-License-Identifier: GPL-3.0-or-later
-- Migration 5: which user actions in the edit history are undone, so undo
-- and redo carry on where they left off after the program closes (phase
-- 3b, step 6). An undone action can be redone until a new change is made;
-- then it's abandoned: its changes stay taken back, and undo passes over it.
-- Not itself in the edit history.
CREATE TABLE undo_state (
    group_id INTEGER PRIMARY KEY,
    state TEXT NOT NULL CHECK (state IN ('undone', 'abandoned'))
) STRICT;

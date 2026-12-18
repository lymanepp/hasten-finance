# Step 6 review — 3181bb4

Proceed to Step 7. One compatibility case remains for ledgers with ambiguous deletion history from the early version 6 development build.

## Restoring one price clears protection for another date

[Conversion](../src/core/schema.cpp#L60) maps an old price deletion to a marker such as `[1,"*"]` because the original date was never stored. [History lookup](../src/core/history.cpp#L269) correctly checks this wildcard but [restoring one row](../src/core/history.cpp#L303) deletes the wildcard too.

Independent reproduction using the migrations from 7d3c2dd and synthetic writes:

1. Seed security 1 with manual prices for January 1 and 2. Change January 1 from 100 to 120 stored units, then delete January 2 in a separate logged action.
2. Outside history, bulk-delete January 1 and insert a replacement at 120. Open the file with 3181bb4.
3. Undo the January 2 deletion. The marker count falls from one to zero.
4. Undo again. The replacement January 1 price changes to 100. With the current version 6 layout the marker survives, undo is refused and January 1 stays at 120.

**Fix and test.** Match wildcard markers when checking conflicts. Clear only exact keys when restoring a row. Test both dates across reopening and verify the pending action survives a refusal. Apply the same rule to split tags and memorized-line tags. This case required synthetic bulk changes under the earlier development schema.

## Verification

Version 5 and early version 6 were backed up and upgraded. Current version 6 opened without an upgrade. A payment survived undo and redo with reopening on all three paths, with zero ledger violations. Linux Docker passed `tools/dev/run test debug` (31/31), `tools/dev/run test checked` (31/31) and `tools/dev/run test release` (33/33). Windows was outside this run.

# Hasten design and database review

Reviewed commit `c835845`, schema v1. The first priority is closing gaps in commit validation. A write can succeed even when a full scan immediately reports a broken transaction. Other errors escape both checks.

## Scope and evidence

I compared [the plan](PLAN.md) and [database design](DATABASE.md) with the C++ ledger, import, validation and balance code, [migration 1](../src/core/sql/migrations/0001-initial.sql) and [connection triggers](../src/core/sql/connection.sql). I ran focused SQL probes on SQLite 3.45.1 in memory with foreign keys enabled and both SQL files loaded. The probes exercised the SQL directly. I did not run the C++ suite, inspect private exports, benchmark large files or assess the prototype UI.

Keep the transaction boundary in [Ledger::write](../src/core/ledger.cpp), integer monetary units and shared violation definitions. They make rollback and independent verification practical. The main design risk is that the rules, the list of affected rows and the exceptions to those rules are maintained separately.

## High priority

### 1. Changes can bypass commit validation

**Reproduced.** Create a valid investment transaction with a security, a 2-for-1 StkSplit and no cash lines. In the next write, run the following with its ID bound to ?1.

```sql
DELETE FROM temp.touched;
DELETE FROM invest WHERE txn_id = ?1;
SELECT * FROM violations WHERE txn_id IN (SELECT id FROM temp.touched);
SELECT * FROM violations;
```

The first query returned nothing. The second returned `no_lines`. The temporary triggers cover investment inserts and updates but omit deletes. By inspection, changing an investment account to a bank account also skips validation of its existing investments. Changes to the action lookup can affect every transaction using that action.

Record OLD.txn_id on investment deletion, track dependent transactions on account kind changes and make action definitions immutable during ordinary writes or track their dependents. Add ledger tests for each mutation that expect rollback, plus a successful whole-transaction deletion. On clean test fixtures, assert that every accepted write leaves the full view empty.

### 2. One import exception can hide new transfer errors

**Code review.** [Importer::pairTransfers](../src/core/qif_import.cpp#L572) records unpaired transfers by transaction with empty detail. The [violations view](../src/core/sql/schema.sql#L196) suppresses every violation matching an open review's transaction and kind. Add a second unmatched transfer to a transaction with one reviewed unmatched line and both disappear from validation. A full scan uses the same filter.

Give line-level exceptions a stable split reference and invalidate the exception when its target account or amount changes. Keep transaction-level exceptions for transaction-level rules. Test that an unrelated memo edit succeeds, a new unmatched line fails, and resolving the original exception requires repairing the line. Rebuild ambiguous existing exceptions from the underlying violations during migration.

### 3. Import can leave edit history disabled

**Code review.** [importQif](../src/core/qif_import.cpp#L768) disables logging before opening the ledger transaction and enables it after completion. The flag lives in the database's shared session_state row. A process exit after disabling history can leave future edits unlogged across restarts. A second writer can also observe the disabled setting between commits. The normal exit assumes logging was previously enabled.

Move suppression and restoration of the previous value inside the same write transaction as the import. Rollback then restores the flag on failure. Test success, exception and forced process exit against a disposable file, then reopen and verify that the next ordinary edit produces history. Address already-disabled files on upgrade.

## Schema and calculation findings

### 4. Invalid dates pass constraints · High

**Reproduced.** A transaction dated `2025-99-99` was accepted. The shape matches the glob and SQLite returns NULL from date(), which passes a CHECK. The price, feed_item and reconciliation date fields use the same equality pattern. Invalid dates can disappear from as-of balances or sort into the wrong period.

Require the ISO shape and a non-null normalized result equal to the input, for example `date(posted, '+0 days') IS posted` on the non-null posted column. Test invalid months, April 31, leap days and non-date strings across all four tables. Identify existing bad rows before rebuilding tables so users can correct them without guessing dates.

### 5. Category trees can lose reachable paths · Medium

**Reproduced.** Create expense A with child B, then set A's parent to B. Both rows survive, but the root-based traversal in [validate.cpp](../src/core/validate.cpp#L407) cannot reach either. The category triggers also compare only against the new parent, so changing a root's kind can leave children of the opposite kind.

Reject self-parenting and cycles using an ancestor check, and validate immediate children on kind changes. Test a self-link, a deeper cycle, a root kind change and a valid subtree move. Check existing files for unreachable categories and mismatched edges.

### 6. A ratio can silently replace a purchase · High

**Code review.** The schema checks for missing StkSplit ratios but permits ratios on other actions. [holdings](../src/core/balances.cpp#L35) treats any complete ratio as a stock split. A Buy of ten shares with a 2-for-1 ratio on an empty position yields zero shares despite a valid quantity and security.

Forbid either ratio field on other actions and dispatch the calculation by action. Preserve the importer's explicit review path for incomplete historical splits. Test both partial and complete ratios on Buy and a valid split following a purchase.

## Decisions before register editing and reconciliation

### 7. Undo lacks tag assignments · Medium

**Reproduced.** Inserting a split_tag association produced no change_log entry. Deleting a split cascades to its associations, so reconstructing the split from its logged JSON cannot restore its tags. The history format has a single row_id while this association has a composite key.

Define which edits undo covers. Record both IDs for association changes and replay them in dependency order. Test a tag-only edit and deletion of a multi-tag split followed by undo. Verify exact membership as well as the restored amount.

### 8. Reconciled edits remain possible · Medium

**Reproduced.** Updating a split amount succeeded with its transaction still marked cleared = 2. The [database design](DATABASE.md#L76) describes an edit guard, while the [plan](PLAN.md#L191) schedules reconciliation for phase 4. The current schema provides no such guard.

Clarify the current guarantee in the design. Before exposing edits, define which changes require reopening reconciliation and protect those paths, including split moves and transaction deletion. Test that a protected edit fails until explicitly reopened, and that importing already-reconciled history still works.

## Delivery order

1. Extend [ledger tests](../tests/ledger_test.cpp) with the missed dependency and exception cases. Add an interrupted-import test to [import tests](../tests/import_test.cpp).
2. Fix connection triggers and import transaction boundaries. Add the next numbered migration for persistent constraints, views and history changes. Regenerate the schema snapshot using the [documented workflow](DATABASE.md#L92).
3. Compare a fresh database with an upgraded v1 fixture containing reviewed transfers, tagged splits and investment history. Check foreign keys, raw and filtered violations, balances and tag membership. Verify that invalid legacy rows produce actionable diagnostics and leave the original data recoverable.

## Responses

All eight findings were confirmed against the code and fixed on 2026-12-16. Schema version 1 had not shipped, and the only files using it were private test imports that are re-imported from QIF. So the fixes went into migration 1 rather than a migration 2, and the upgrade comparison in step 3 of the delivery order has no older file to run against. After the design is approved, every change is a new numbered migration.

| # | Finding | Fix | Tests (`tests/ledger_test.cpp` unless noted) |
| --- | --- | --- | --- |
| 1 | Changes bypass commit validation | The connection triggers now note investment deletes, and every transaction of an account whose kind changes. The investment actions refuse changes except through a migration. | Deleting a stock split's `invest` row is refused (`no_lines`); deleting the whole transaction is saved; making an investment account a bank account is refused; changing or deleting an action is refused. After every accepted change, the test checks that the whole file has no violation. |
| 2 | One exception hides new transfer errors | A review item for a line-level rule names its line (`review.split_id`) and the line's account and amount when listed (`review.state`). It excuses only that line, and only while the line is unchanged. The importer lists each unpaired line separately. | A memo edit is saved. A second unpaired line, a change to the listed line, and a whole-transaction item without a line are all refused. Resolving the item without pairing the line is refused. |
| 3 | Import can leave history off | `Ledger::write(change, Mode::Bulk)` turns history off and back on inside the write's own transaction, so a rollback restores it. `setHistory` is gone. | After a bulk write, and after one that fails half way, history is on (also checked after an import in `import_test.cpp`). A forced process exit is covered by the same transaction: the setting is never committed off. |
| 4 | Invalid dates pass | Every date column is checked with `date(x) IS x`. | In each of the four tables, `2025-99-99`, `2025-04-31`, `2025-02-29`, `2025-13-01`, `2025-1-5`, `soon` and an empty date are refused, and `2024-02-29` is saved. |
| 5 | Category trees can lose paths | Triggers refuse a self-parent and a move under a descendant. Changing a category's kind changes all of its subcategories with it, at every level. Cascading was chosen over refusing, so a whole tree can still change kind. | A self-parent on insert and update, a deeper cycle, a root kind change carrying to two levels, a valid subtree move, and a move under the other kind. |
| 6 | A ratio replaces a purchase | A CHECK allows ratios only on `StkSplit`. `holdings()` applies a ratio only to a stock split, and an incomplete split changes nothing while it stays on the review list. | A Buy with a ratio is refused; a 2-for-1 split after a purchase of 2.5 shares gives 5. |
| 7 | Undo lacks tag assignments | `split_tag` changes are logged; `row_id` is the line and the JSON has both keys. DATABASE.md now says which tables the history covers, and that undo replays newest first, so a line returns before its tags. | Adding two tags logs two inserts; deleting the tagged line logs both tag deletions. |
| 8 | Reconciled edits remain possible | Intended: decision 5 (approved) allows editing a reconciled transaction after a warning. The design wrongly said the database refused such edits; it now says the register gives the warning (phase 3) and the reconciliation check shows which statement no longer adds up (phase 4). Importing reconciled history is unaffected. | None needed now; the warning and the reconciliation check come with phases 3 and 4. |

The schema snapshot (`src/core/sql/schema.sql`) was regenerated. The debug and sanitizer builds pass all tests. The real export re-imports and validates, apart from changes made in Quicken after the comparison reports were saved.

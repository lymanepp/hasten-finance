# Architecture review after database approval

Reviewed commit `af92515` against the [plan](PLAN.md), [approved database design](DATABASE.md), [first review and responses](DESIGN_REVIEW.md) and local [quote proposal](QUOTE_DESIGN_REVIEW.md).

**Keep the desktop architecture and frozen schema v1. Fix file handling and validation before relying on Phase 2 results. Prove undo can restore imported exceptions before building register editing around the change log.** These issues can be addressed incrementally. None calls for a different database or a server.

The earlier review led to meaningful improvements. The ledger now tracks investment deletes and account kind changes, scopes transfer exceptions to individual lines, and restores bulk settings within the transaction. The schema guards dates, category trees and split ratios and logs tag assignments. The approved reconciliation policy leaves the warning to Phase 3 and statement checking to Phase 4. Those features remain pending.

## 1. Report output can destroy an input file — Critical

[Command parsing](../src/tool/main.cpp#L221) accepts a caller-selected output path. [reportCommand](../src/tool/report.cpp#L308) opens it with truncation while the database is still open. If the destination names the database, the QIF, a comparison report or an alias of one of them, the input can be lost. This is a code finding. I did not run a destructive test.

Reject destinations that identify any input or SQLite sidecar. Check filesystem identity for existing paths, including hard links, and account for symlinks. Write a fresh temporary file in the destination directory, check write and close errors, then publish it atomically. Preserve an existing report on failure. Test same-path and alias cases on disposable fixtures and compare every input byte before and after.

## 2. Inspection can initialize an unrelated database — High

**Reproduced.** I created a SQLite file with one unrelated table and user_version 0. Running validate against it returned failure but changed user_version to 1. [Database](../src/core/database.cpp#L8) opens read-write with creation enabled. Both [validate](../src/tool/main.cpp#L161) and [report](../src/tool/report.cpp#L288) construct a Ledger, whose [schema opener](../src/core/schema.cpp#L10) requests WAL before identifying the file and installs the schema at version zero. A matching version alone also cannot identify a Hasten file.

Separate create-new, inspect-existing and upgrade-existing operations. Open inspection connections read-only and run all checks in a single consistent read transaction. Share the violations query without constructing a migrating writer. Verify a known schema signature for existing v1 files and introduce an application identifier in the next migration. Reject foreign, empty and newer files before any persistent operation. Test both commands against each case and verify journal mode, schema, version and contents are unchanged.

The same separation helps import. [importCommand](../src/tool/main.cpp#L119) creates the schema before attempting the bulk write. A refused import can leave an empty database that blocks retry at the same path. Stage the import in a new file, close and checkpoint it safely, then publish without replacing an existing destination.

## 3. A different export can pass validation — High

**Reproduced.** I imported a one-transaction QIF, changed the date from January 2 to February 3 and the payee from First to Other, then validated the changed file against the original import without comparison reports. The command returned success. [everyRecord](../src/core/validate.cpp#L307) counts source rows and matches ordinary transactions by source line, account and total. The import already saves a SHA-256 digest, but validation does not compare it.

Make two separate checks visible in both commands.

1. **Source identity.** Compare the digest of the supplied bytes with import_file.sha256. Report a different export explicitly. Allow an intentional comparison to proceed with that distinction visible.
2. **Import fidelity.** Verify dates, payees, ordered splits, categories, tags and investment cash effects against the expected conversion. Require one-to-one transaction coverage, detecting duplicate source references and unexpected rows. Account for documented transformations such as combined transfer lines.

Test a different export and a matching export with an altered database separately. Include a split reassignment that preserves the transaction total and every account balance. A digest alone cannot catch that error.

## 4. Undo loses the exception that made a transaction valid — High before Phase 3

**Reproduced at the SQL layer.** An imported unpaired transfer with a matching open review passed the violations view. Deleting its transaction cascaded to the review. The log contained only split and transaction deletes. Restoring both rows with their original IDs produced an unpaired_transfer violation. A normal ledger write would refuse that replay.

The [approved history policy](DATABASE.md#L110) assumes machine-generated rows can be rebuilt. Here the [review row](../src/core/sql/schema.sql#L124) supplies permission for a specific historical exception. Recreating it from any currently broken line would also excuse new mistakes.

Preserve the exact exception and resolution state with the action that removes it, or retain durable exception records independent of live rows. Restore them inside the same validated undo group. Add a delete, close, reopen, undo and redo test. Also decide how to recover user-confirmed feed matches and imported prices lost through cascades. Keep migration 1 frozen.

## 5. Reconcile the quote proposal with the approved schema — Before Phase 6

[price.source](../src/core/sql/schema.sql#L108) already distinguishes manual, import and download. Preserve those values and the existing manual history triggers. Add provider identity separately, alongside retrieval time and any explicit lock override. Keep the Massive pilot a proposal until coverage and licensing are verified. The plan still selects Tiingo.

[holdingsValue](../src/core/balances.cpp#L86) treats a missing price as zero. A portfolio with one unpriced holding can display a plausible but incomplete total. Return a subtotal with missing securities and the date and origin of each selected price. Use the same result for individual balances, all-account balances, reports and validation. Test a missing quote, a confirmed zero and a stale quote spanning a stock split.

## Implementation order and evidence

Start with CLI regression tests for findings 1–3. Keep file lifecycle decisions in one core entry point shared by the tool and future Qt application. Give register code named operations for edits, transfers and undo so it can apply reconciliation warnings and preserve dependent state consistently. Keep Ledger::write as the atomic validation boundary.

I ran the existing debug binaries for money, dates, ledger, QIF, import and schema snapshot. All six passed. I used temporary synthetic files for the CLI probes and an in-memory SQLite database loaded from migration 1 and connection.sql for the undo probe. I did not rebuild the binaries, inspect private data, run Windows or UI tests, or repeat the idle-machine 10× benchmark. That performance gate remains open in the plan.

## Responses

Recorded 2026-12-17. Findings 1 to 4 were confirmed in the code and fixed on branch `file-safety`; finding 5 is built into the finalized Phase 6 design.

| # | Finding | Response |
| --- | --- | --- |
| 1 | Report output can destroy an input file | **Fixed.** `report` refuses a destination that is any input, or the database's `-wal`, `-shm` or `-journal` file, by path or by file identity, so hard links and symbolic links are caught. The page is written to a temporary file in a hidden folder beside the destination, and replaces it only after a successful close; on failure the old report stays. A command-line test (`tests/tool_files.cmake`) tries each case on made-up files and compares the database's SHA-256 before and after |
| 2 | Inspection can initialize an unrelated database | **Fixed.** `Database` has an inspection mode: read-only, one snapshot for every query. Checking never migrates or changes the journal mode. Migration 2 sets `application_id` to `Hstn`; a version 1 file is recognized by its tables and views. Foreign, empty and newer files are refused before any change, tested for both modes and versions 0, 1, 2 and 99. Import builds the new file in a hidden staging folder, checkpoints it, and publishes it with a hard link, which never replaces an existing file; a refused import leaves nothing behind |
| 3 | A different export can pass validation | **Fixed.** A new first check compares the QIF's SHA-256 with the import's and reports a different export as such, while the other checks still run. The record check now requires one transaction per QIF transaction, refuses duplicate source references, compares account, date, payee, memo, number, cleared status and void flag, and for investments the action, security, shares, price, commission and split ratio. Lines (amounts, categories, transfer accounts and partners, memos, tags, in order) are compared with a fresh in-memory import of the same file. That catches a line moved between categories with the same total, but not a mistake the importer makes every time, which the checks against Quicken's reports cover. Tests alter each field in turn. The fresh import roughly doubles validation time (about 8 s on the reference export) |
| 4 | Undo loses the exception that made a transaction valid | **Fixed in migration 2.** Review items, confirmed bank matches, each transaction's import record link and every deleted price are now in the edit history, so undoing a deletion restores them in the same step. A test deletes a transaction with an open exception, a bank match and a security with an imported price, closes and reopens the file, replays the history, and finds every row back with no broken rule. Migration 1 is unchanged |
| 5 | Reconcile the quote proposal with the approved schema | **Accepted into Phase 6.** The plan's finalized Phase 6 keeps `price.source` and the history of hand-entered prices, adds provider, fetch time and lock separately, keeps the Massive download a pilot until coverage and terms are checked, and requires a shared valuation that never treats a missing price as zero |

Smaller points left for later: a version 1 file is recognized by the names of 10 tables and views, which a look-alike could pass (it matters only until such files are upgraded); `Database`'s default mode still creates a missing file, so the phase 3 app's Open command must use a mode that doesn't; and a crash during an import can leave a hidden `.hasten-…` staging folder behind.


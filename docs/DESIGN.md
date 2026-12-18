# Hasten design

[Implementation plan](PLAN.md) · [Ledger and import](DATABASE.md) · [Desktop behavior](SHELL.md) · [Investments](INVESTMENTS.md)

Hasten is a local, single-user desktop ledger for decades of financial history. Linux and Windows share a file format and the same usability and performance targets. The register, import and reports must work offline.

## System boundaries

| Component | Responsibility |
| --- | --- |
| [Qt desktop](../src/app) | File lifecycle, account navigation, register drafts, keyboard handling and user decisions |
| [C++ core](../src/core) | Accounting, import, validation, matching primitives and transactional writes without Qt |
| [SQLite schema](../src/core/sql) | Persistent ledger, constraints, history, migrations and search index |
| [Command-line tools](../src/tool) | Repeatable import, validation and diagnostics against the same core |

### From a draft to a saved transaction

1. The register holds edits in memory. Invalid input keeps the draft open. Enter records a valid transaction and Escape discards the draft.
2. [Entry operations](../src/core/entry.cpp) update the transaction, its lines and linked transfers together. A total is the sum of its lines. Money uses signed cents and shares and prices use millionths. The [shared void rule](../src/core/balances.h) keeps original amounts visible but excludes void entries from running balances, account totals, holdings and transaction-derived prices.
3. [Ledger writes](DATABASE.md#how-the-rules-are-enforced) validate affected records before commit. A rejected change rolls back as a unit. The history groups changes by user action for planned undo and redo.
4. Recompute balances from the ledger. Format negative payments without negating the minimum signed value.

### Files and recovery

Keep the live SQLite file on local storage, outside cloud sync and network shares. Close Hasten before copying the ledger to another computer. A lock prevents simultaneous editing. [Daily copies](SHELL.md#register-editing-phase-3b) and [pre-upgrade snapshots](DATABASE.md#schema-files-and-upgrades) serve different recovery needs. Test restoration before cutover.

A Quicken conversion builds a separate ledger. The user reviews validation results before publishing it. Inspection uses a read-only snapshot. See [QIF import](DATABASE.md#importing-qif) and [validation](DATABASE.md#the-validator).

### Planned network access

Use replaceable providers for [posted bank transactions](PLAN.md#phase-4-feeds-and-reconciliation) and [end-of-day prices](INVESTMENTS.md). Keep keys and access URLs in the OS credential store. Perform network work outside ledger transactions. Keep downloaded bank records separate from user entries until matched or accepted. The background `hasten-tool fetch` command opens the ledger read-only, fetches each active connection from its newest stored date with a seven-day overlap, and writes raw responses to owner-only inbox files beside the ledger. Hasten imports those files when it opens the ledger; each file is removed only after the database commit. Logs contain timestamps, hashed connection labels, counts and generic errors, never URLs or bank data. Daily scheduling is optional and current-user only: an interactive Windows task or a systemd user timer, without enabling lingering. A locked credential store produces a safe log entry and no response file. Opening a ledger catches up connections whose last successful download is more than 24 hours old. Disconnect removes the local credential and marks the connection inactive while retaining ledger history; provider-side deletion remains a separate user action.

## Name and open-source rules

- **Easy to rename:** The name is defined in one place in the code. Ledger files use the .hasten extension.
- **References to Quicken:** Plain comparisons only, with no Quicken logo, colors or lookalike icon.
- **License:** GPLv3 or later, which permits every open-source Qt module and keeps modified versions open when they are distributed.
- **No real financial data in the repository, ever.** Tests, demos and screenshots use a generated 34-year dataset. Speed tests on real data run only on private machines.

## Platform and delivery

Use C++20 with Qt 6.12 Widgets, GCC on Linux and MSVC on Windows. Support light and dark themes. Use Qt parent ownership or smart pointers and keep accounting independent of widgets. See [build and deployment instructions](../README.md#building).

**Why these choices.** Qt supports Wayland well, which Ubuntu and Kubuntu now use by default, and Qt Widgets gives mature editable tables without depending on the GPU. C# with Avalonia was the runner-up and would be safer and quicker to write, but its Wayland support is [still experimental and off by default](https://avaloniaui.net/blog/release-12-1). Both systems use the same Qt release, so they behave the same. Each compiler catches mistakes the other misses, and MSVC is Qt's best-supported compiler on Windows. One custom theme, light and dark, with a custom-drawn register, makes the app look equally finished on both systems rather than leaning on either one's default style.

| System | Role | Standard |
| --- | --- | --- |
| Kubuntu and Ubuntu, on Wayland | Permanent target | Full: function, speed, looks and display scaling |
| Windows 11, native build | Permanent target | Full: the same tests and the same standard |
| WSLg | Development only | Functional: cosmetic flaws found only here are not fixed |

Build and run automated tests on both permanent targets for each change. A failure on either platform blocks the change. Ship a Windows installer and a [Linux AppImage](PLAN.md#release-scope) with Qt 6.12 bundled.

## Speed

This much data is small for a modern database. `tests/speed_test` measures each everyday operation on the real schema, through the core library, on a generated file the size of the reference file (122 accounts, about 60,000 transactions, a 7,800-row largest register, 131,000 prices), on the real export, and on a copy with ten times the transactions.

| Operation | Generated file | Real export | 10× transactions | Budget on screen |
| --- | --: | --: | --: | --: |
| Import everything from scratch | 1.5 s | 7 s* | 12 s | 10 s |
| Newest 200 rows of the largest register | 2 ms | 2 ms | 20 ms | 100 ms |
| Entire largest register with running balance | 6 ms | 6 ms | 70 ms | 100 ms |
| Balances for every account, at market value | 13 ms | 16 ms | 130 ms | 100 ms |
| Search payees and memos across all years | 2 ms | 1 ms | 24 ms | 100 ms |
| Save an edit and update the account balance | 2 ms | 2 ms | 20 ms | 50 ms |
| Save a transfer edit (both sides) | 2 ms | 2 ms | 19 ms | 50 ms |
| Category totals by year, all history | 10 ms | 11 ms | 111 ms | 300 ms |

These are median database times in a release build on Linux, leaving out screen drawing, measured on an idle machine on 2026-12-17. *The real import, which includes reading the QIF file, is from 2026-12-16 on a busy machine. Every operation is within budget on the reference-sized files and within twice its budget on the 10× copy, on Linux and on Windows 11, where times run up to 40% slower (the 10× import takes 17 s there). Cash totals for every account read transactions and then lines straight through, like category totals; joining each line to its transaction took all-account balances to 196 ms of 200 on Windows. If they grow again, the options are storing each line's account and date with it (kept in step by triggers), or totals kept per account and month.

### Design rules that keep it fast

1. **Draw only visible rows.** The register scrolls through thousands of rows but paints only a screenful at a time.
2. **Never wait on the network.** Bank sync and price updates run in the background. The app opens and works normally while they run.
3. **Compute balances; don't store them.** At these speeds cached totals aren't needed, and they are a common source of wrong balances.
4. **Index for the real screens:** account and date, category and date, plus full-text search.
5. **Store money as whole cents.** Shares and prices are stored as scaled whole numbers. This is both exact and fast.
6. **Test speed on every change.** The release build's tests fail if an operation exceeds its budget on a generated dataset the size of the reference file, or twice its budget on a 10× copy (`tests/speed_test`). They run on the target machines, with `tools/dev/run test release` and `tools/dev/run-windows test`, ideally idle. CI builds them but skips them: shared runners' times vary too much to judge a budget.

The [Downloaded panel release tests](../tests/download_speed.cpp) time 200 pending items against 7,600 transactions. Both the ordinary case and a group of 150 equal amounts on one date must open in under 100 ms. The [matcher](../src/core/matcher.cpp) leaves interchangeable candidates for review, skips repeated confidence calculations above 50 competing items and uses a review-only greedy assignment above 150 items or candidates.

See [Qt supported platforms](https://doc.qt.io/qt-6/supported-platforms.html) and the [speed tests](../tests/speed_test.cpp).

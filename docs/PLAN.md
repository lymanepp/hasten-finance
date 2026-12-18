# Hasten implementation plan

**Next work — [Phase 4: Feeds and reconciliation](#phase-4-feeds-and-reconciliation).** Phase 3b is complete: all seven steps passed review, and keyboard-only entry and speed with the full data were accepted on Windows and Kubuntu (2026-12-18). Continue the [SimpleFIN trial](#check-2-one-month-feed-trial) and [desktop checks](#check-4-register-prototype) in parallel.

| Reference | What it covers |
| --- | --- |
| [System design](DESIGN.md) | Architecture, privacy, platform support and speed budgets |
| [Database](DATABASE.md) | Accounting decisions, migrations, QIF conversion, validation and feed matching |
| [Application shell](SHELL.md) | Register behavior, shortcuts, preferences and navigation checks |
| [Investments](INVESTMENTS.md) | Lots, valuation, quote provider research and pilot tests |
| [Build and test](../README.md#building) | Linux Docker, Windows and local development |
| [Contributing](CONTRIBUTING.md) | Branches, tests, migrations, privacy and hand-offs; the [documentation list](README.md) |

## Release scope

Replace Quicken for personal use on Linux and Windows while preserving decades of history offline.

**In the first release:** registers, splits, transfers, categories, tags, payee autofill, reconciliation, bank feeds, core reports and investment accounts.

Ship the first Linux release as an **AppImage** with Qt 6.12 bundled. This keeps ledger and backup access, system credential storage and scheduled sync straightforward. Reconsider Flatpak after cutover.

**Left out:** bank-file import (OFX, QFX, CSV) until after cutover, bill pay, tax filing, mobile apps, and budgeting or forecasting.

## Delivery status

| Phase | Status | Exit criterion |
| --- | --- | --- |
| [1. Ledger](#phase-1-database-design-and-review) | Complete | Approved schema, integrity, recovery and speed tests |
| [2. Import](#phase-2-importer) | Complete | Repeatable conversion and comparison against source reports |
| [3a. Navigation](#phase-3a-application-shell-and-navigation) | Complete | Keyboard acceptance checks on Linux and Windows |
| [3b. Register](#phase-3b-register-editing) | Complete | Full-data entry and speed accepted on Windows and Kubuntu |
| [4. Feeds](#phase-4-feeds-and-reconciliation) | Steps 1–3 and 5 complete, step 4 partial | Reconcile a full statement cycle for every bank and card |
| [5. Reports](#phase-5-reports) | Planned | Match two years of Quicken totals |
| [6. Investments](#phase-6-investments) | Designed | Match broker positions and annual taxable gains |
| [7. Cutover](#phase-7-parallel-run-and-cutover) | Planned | Three matching month-ends and a successful restore |

## Completion and verification

A phase is never complete until its automated tests are written, registered in the test suite and passing. Record the test command and results with the phase review. Manual checks supplement the automated tests.

Run the following from the repository root. Use generated fixtures in the repository. Keep real financial records and trial responses private.

```sh
tools/dev/run test debug
tools/dev/run test checked
tools/dev/run test release
tools/dev/run-windows test
```

The [Windows CI job](../.github/workflows/ci.yml) lists the eight slowest GUI checks. The 60-second CTest timeout covers the complete `shell` suite. Qt records individual durations in `src/app/shell-timing.xml` under the build directory. Two consecutive [CI runs](https://github.com/lymanepp/hasten-finance/actions/runs/50368712395) passed on `8c7e6df`. Windows ran 39 tests in each. Each Linux job passed 38 and skipped the credential test.

Phase 1 passed on Linux and Windows 11 after migration 3, including the release speed budgets. The Linux Docker review of `a4ab159` passed 31/31 debug, 31/31 checked and 33/33 release tests, including the 1× and 10× [speed checks](DESIGN.md#speed). The independent checked Qt probe displayed the minimum signed split total safely. Each fix in that review also passed `tools/dev/run-windows test` on Windows 11 and the shell tests on the Kubuntu VM.

## Readiness checks

### Check 1: Bank coverage

**Passed.** SimpleFIN supports every institution needed for the trial.

### Check 2: One-month feed trial

- [x] Subscribe for one month ($1.50 plus tax) and connect every institution. **Completed** on 2026-12-17: 6 institutions, 19 accounts (the last added the same day)
- [x] Run a daily script that saves the raw responses. **Completed:** `tools/feed/fetch`, run daily at 6:00 AM by Windows Task Scheduler (`tools/feed/schedule`), saves each response to `private/feed/`
- [ ] After 30 days, compare posted transactions with Quicken, account by account
- [ ] Compare share counts with broker statements
- [ ] Log every time a connection needs a new sign-in. *`private/feed/log.txt` records each fetch, its failures and the count of SimpleFIN connection messages; reviewed at the end of the trial*

**Pass:** every posted transaction appears exactly once, and no important connection needs attention more than once in the month.

### Check 3: Old data

- [x] Parse a full QIF export and test splits, transfers and share history
- [x] Compare account balances and share counts with Quicken's own reports for the same date. **Completed** with `hasten-tool validate`: every active account matched to the cent except one whose fund has no ticker, so the QIF carries no current price; with the report's own price it matches too. All share counts matched the Portfolio Value report.
- [ ] **Verify the updated QIF transfer pairing on the reference export.** Use [File → New and the validator](../README.md#check-imported-transfers) with the original reports. Compare against the previous 7,899 pairs and 57 unpaired lines. Spot-check each different-date pair, including split retirement contributions. Confirm each remaining line has an explanation and rerun the source, ledger, balance and portfolio checks.

**Pass:** all active accounts match to the cent, all share counts match, and every difference in a closed account is explained.

### Check 4: Register prototype

- [x] Set up a Kubuntu virtual machine for testing with `tools/dev/run-vm`
- [x] Build the register in Qt with a 7,600-row generated account: scrolling, inline editing, splits and search. **Completed** in `prototypes/register`, which also has payee autofill, Quicken's date keys and a light and dark theme. Loading every row with running balances takes 10 to 14 ms (budget 100) and saving an edit under 0.1 ms (budget 50), on Linux and Windows, not counting drawing
- [ ] Run it on Kubuntu, Ubuntu and native Windows 11, at 100%, 125%, 150% and 200% display scaling. *Windows 11 at 175% looks good. Kubuntu 26.04 (Plasma 6, Wayland, in a Hyper-V VM via `tools/dev/run-vm`) is sharp at all four levels and follows a scaling change without restarting; at 200% the register's Payee column is cut short. Still to do: Ubuntu, and the four levels on Windows*
- [x] Confirm that it works on WSLg for development. **Completed.** WSLg draws Linux apps at 100%, so the run script passes the Windows display scaling to Qt
- [x] Check appearance and smoothness on real Windows 11 hardware. The prototype looked good at 175% scaling.
- [ ] Check appearance and smoothness on real Linux hardware. A virtual machine can distort both.

**Pass:** it meets the speed budgets, stays sharp at every scaling level, works entirely from the keyboard, and looks good on both Linux and Windows.

## Remaining phases

### Phase 4: Feeds and reconciliation

Automatic aggregation is a first-release requirement. Users can work offline without connecting an account. Bank-file import (OFX, QFX, CSV) is deferred until after cutover: it isn't needed to replace Quicken. Avoid maintaining separate integrations for individual banks.

Steps 1–3, 5 and 9 are implemented. The [feed interface](../src/core/feed.h), SimpleFIN downloads, account linking, Downloaded panel, background sync and disconnect are in place. Step 4 is partially complete. Matching still needs the bank balance check and validation against the private trial. Transfer detection and statement reconciliation remain open.

Use one aggregation provider for all institutions. Start with SimpleFIN behind the [FeedProvider interface](../src/core/feed.h). Keep authentication, request limits and response parsing in the adapter. Fetch on a worker and pass posted transactions to the shared inbox. Keep external account mappings and sync progress separate for each connection. On a provider switch, confirm links to existing local accounts and review overlapping downloads before creating ledger entries. Different providers may assign different IDs to the same purchase. Keep prior downloads and matches intact.

Finish matching and add background sync and statement reconciliation. Keep credentials in the OS credential store and out of logs and raw inbox records. Disconnecting must stop sync and remove local credentials while preserving local history. Explain that provider-side deletion is separate. Under the [SimpleFIN privacy policy](https://beta-bridge.simplefin.org/info/privacy), MX retains banking data indefinitely while connected and removes associated data within two weeks of account or connection deletion.

Linking feed accounts to your accounts, and the Downloaded panel for accepting, matching and ignoring downloads, are designed in the [database design](DATABASE.md#phase-4-linking-feed-accounts-and-handling-downloads) (decisions 9 and 10, approved). Candidate matches are narrowed to the same amount, or none entered, within the payee's or account's usual delay; everything else is hidden.

Complete and test each step before the next; independent steps may run in parallel.

- [x] 1. **Description cleanup and capitals** (`core/description`), the first two items below. Tested in [tests/description_test.cpp](../tests/description_test.cpp).
- [x] 2. **Migration 7:** `feed_link`, `feed_ignore` and renaming rules (decisions 6, 9 and 10), logged for undo; downloads follow links and start dates. [Link tests](../tests/ledger_integrity_test.cpp) cover constraints, the upgrade, undo and outside changes; [feed tests](../tests/feed_test.cpp) cover links and start dates.
- [x] 3. **SimpleFIN adapter:** credentials in the OS store, fetch on a worker, and the Connect Accounts window, with a notice of new accounts and a remembered ignore (migration 8). Tested in [simplefin tests](../tests/simplefin_test.cpp), [link tests](../tests/link_test.cpp) and the Connect Accounts [shell tests](../tests/shell_test.cpp). The connection lives in the ledger (`feed_connection`). Still to do: offering to move a link when a bank issues new account IDs, and an automated test of the web requests.
- [ ] 4. **Renaming rules and the matcher** in the core (`core/rename`, `core/matcher`). Tested on generated fixtures in [tests/matcher_test.cpp](../tests/matcher_test.cpp); still to do: the private check against the trial data, and the check against the bank's balance (matching rule 4), now that step 3 stores them (`feed_balance`).
- [x] 5. **[Downloaded panel](SHELL.md#reviewing-downloads)** with Accept, Match, Ignore, Restore, Accept All, Unmatch and Renaming Rules. Tested in [download tests](../tests/download_test.cpp), [shell tests](../tests/shell_test.cpp) and the [release speed checks](../tests/download_speed.cpp). [Audit regressions](../tests/audit_test.cpp) cover duplicate and conflicting downloads, undo, matching evidence, amount edits, voids, parsing and the account window.
- [ ] 6. **Detect transfers between two downloaded bank items.** The [QIF importer](DATABASE.md#pairing-qif-transfers) already pairs transfers explicitly identified in an export. Downloaded items still need their own detection and review flow.
- [ ] 7. **OFX, QFX and CSV import.** Deferred until after cutover (2026-12-18); not needed to replace Quicken.
- [ ] 8. **Statement reconciliation.**
- [x] 9. **Background sync and disconnect.** Download Now covers every connection. `hasten-tool fetch` reads the ledger without writing and saves private inbox files; Hasten imports them at startup, reports new downloads and accounts in one notice, and removes each file after storage. Daily scheduling is off by default and uses a current-user Windows task or Linux systemd user timer. Startup catches up connections more than 24 hours stale. Disconnect removes the credential, records migration 11 and stops future fetches while preserving history. Tested in [sync tests](../tests/sync_test.cpp), [feed link tests](../tests/link_test.cpp) and [shell tests](../tests/shell_test.cpp). Completing the full statement cycle for every account remains a Phase 4 goal.

From the review of Quicken's preferences, fixed behavior with no setting:

- [x] **Description cleanup.** Before anything else uses a bank description, a fixed cleanup takes off what never names the payee, so one payee isn't dozens of near-identical names. In order:
  1. A payment processor's prefix: `PAYPAL *`, `PP*`, `SQ *`, `TST*` and the like, from a list kept in the code. Bank wording such as `DEBIT CARD PURCHASE` goes the same way.
  2. Reference codes after `*`: a run of mixed letters and digits, such as `*4K7Q2X9M3`, that changes with every purchase.
  3. Trailing noise that is plainly not a name: phone numbers, authorization and card or virtual-account numbers, date stamps and markers such as `(Cash)`.

  The city and state stay: nothing marks where a merchant's name ends and its city begins, and a renaming rule matching the name's start covers them.

  What's left is what the renaming rules and the matcher see, and what a new payee is named. Nothing is taken that would leave the name empty: then the description is used as it is. The bank's text stays untouched in `feed_item`, and the Downloaded panel shows it on hover. Tests use made-up descriptions in the same shapes, never real ones.
- [x] ALL-CAPS bank descriptions get a capital first letter only, after cleanup and before renaming rules apply.
- [x] Renaming a downloaded payee creates its rule at once; rules are listed and can be edited or removed (decision 6). A rule matches the cleaned name exactly or by its start, so one rule can cover a merchant's several forms (for example, "Shopmart.com" and "Shopmart mktpl" both to Shopmart).
- [ ] Transfer detection: opposite downloads in two of your accounts, a few days apart with no other candidate, are entered as one transfer; less certain pairs wait for you.

Import only posted transactions, and never show pending ones. SimpleFIN returns pending items only when asked, and doesn't promise that one keeps its ID when it posts, so a pending item could vanish or reappear under another ID, with a different amount, without any trail. **Done when** one full statement cycle reconciles for every bank and card account.

**Matching downloads to your entries** can't rely on the amount and a fixed date window. In a test against 20 months of a real checking account's bank history, more than half of the bank's rows shared their amount with another row, because recurring bills repeat. Matching on the amount and nearest date paired many bills with the wrong month. Each payee also has its own delay: direct debits post the same day, mailed bill payments clear 6 to 24 days after the date entered, and some payers take longer still. The matcher works like this:

1. **Learn payee names.** A unique candidate can help rank the current batch. Only a renaming rule or an unambiguous link from previously confirmed matches counts toward high confidence. Refreshing the panel does not turn a guess into a rule.
2. **Learn each payee's delay.** Record the usual gap between your date and the bank's date for each payee, and its direction. The match window for a payee follows its history, not a fixed limit. Without payee history the account window starts at 30 days before through 7 days after posting. It can narrow after five confirmed matches in that account.
3. **Assign as a whole.** Among entries with the same amount, choose the set of pairs with the lowest total cost, rather than taking the nearest match one row at a time. The cost combines the date gap measured against the payee's usual delay, whether the payee names agree, and whether the gap runs in the expected direction.
4. **Check against the balance (pending).** After matching, the account's running balance must equal the bank's on each day the bank reports one, apart from items still in transit. Any difference left over shows up as an unmatched item, never as an adjustment.
5. **Ask when unsure.** A match below the confidence threshold goes on a review list with its candidates, and is never accepted silently.

In the earlier research test, these rules raised payee agreement to 590 of 596 matches. The only rows left over were genuine errors.

### Phase 5: Reports

Build spending by category, payee and tag, income and expense, net worth over time, and a tax-category report. **Done when** two full years of totals match Quicken's.

### Phase 6: Investments

Add holdings, lots, gains, dividends and prices. Start with taxable accounts, because cost basis for tax purposes matters there and not inside retirement accounts. **Done when** shares match every broker statement and taxable gains match a full year's Form 1099-B.

Use the [investment design and provider pilot](INVESTMENTS.md). Verify retention rights and coverage before selecting a default provider. Test lots, price corrections, missing prices and benchmark isolation with generated fixtures.

### Phase 7: Parallel run and cutover

Keep both systems current through three month-ends. **Done when** all three match with no unexplained difference and a backup has been restored successfully. Then archive the Quicken file along with a final QIF export.

Include CSV export, restore verification, the Windows installer and the Linux AppImage in the final readiness review. Automate AppImage launch checks on Ubuntu and Kubuntu.

## Completed milestones

### Phase 1: Database design and review

The [eight decisions](DATABASE.md#the-eight-decisions-from-the-plan) were approved on 2026-12-17. Schema changes now require numbered migrations. The [hard cases](DATABASE.md#hard-cases) cover splits, transfers, investments and duplicate downloads. Migration 3 restored the original reconciliation timestamp in history.

The database tests use synthetic records. [Ledger scenarios](../tests/database_test.cpp) cover the documented hard cases. [Integrity tests](../tests/ledger_integrity_test.cpp) compare generated trades with exact integer calculations, exercise accepted and rejected writes, check the search index and history, and compare a populated file with its upgrade and backup. [Recovery tests](../tests/ledger_crash.cmake) stop a writer before and after commit and reopen the file twice.

After building, run `tools/dev/run ctest --test-dir build/debug -L phase1 --output-on-failure` for the database subset. Use `build/checked` for sanitizers or `build/release` for speed checks.

### Phase 2: Importer

File → New converts a QIF file into a separate ledger. Failed internal checks block saving. Missing reports are skipped and differences require explicit confirmation. The current register stays open until Save. Import never replaces an existing ledger.

The [import tests](../tests/import_test.cpp) exercise repeatability, changed source records, missing account names or shares, shared tickers, revised quotes and unknown symbols. [Shell tests](../tests/shell_test.cpp) cover cancellation, retry, existing destinations and opening the result. Direct GUI simulation of an internal verification failure remains a coverage gap.

[Transfer pairing](DATABASE.md#pairing-qif-transfers) now covers gaps of up to 10 days after exact-date matching. Generated tests cover repeated weekly and monthly payments, ambiguity, split contributions, reconciliation flags, balances, shares, repeatability and validator notes. Reference-file verification is tracked in [Check 3](#check-3-old-data).

Before this change, two private imports reproduced 647,351 rows after excluding import time and file name. Use reports from the same snapshot for the [reference comparison](DATABASE.md#the-validator).

### Phase 3a: Application shell and navigation

The [navigation acceptance checks](SHELL.md#acceptance-checks) passed on Linux Docker, Kubuntu Wayland and Windows 11. The shell tests also cover ambiguous recent filenames and failed opens.

### Phase 3b: Register editing

Use the [register design](SHELL.md#register-editing-phase-3b) for behavior. Complete and test each step before starting the next.

- [x] 1. Save each recorded transaction, lock the ledger and keep ten daily backups per ledger. [Backup tests](../tests/ledger_test.cpp#L315) cover replacement, collisions and unidentified files.
- [x] 2. Enter, edit and delete transactions inline. [Register tests](../tests/shell_test.cpp#L928) cover invalid drafts, correction and the minimum signed split total.
- [x] 3. Complete categories and transfer accounts. Protect matched and reconciled counterparts, preserve distinct dates and payees, and allow edits to imported opening balances. See [transfer tests](../tests/ledger_test.cpp#L430).
- [x] 4. **Editable Split window.** The [Split window](SHELL.md#split-transactions) adds, changes and deletes lines, with amounts as Quicken shows them, and returns them to the register's row to be recorded. [Split tests](../tests/shell_test.cpp) cover keyboard entry, recalculated totals, a transfer line, a new transaction split before its payee, cancellation, a refused change and reopening; [ledger tests](../tests/ledger_test.cpp) cover saving every line, each transfer's other side, and refusals.
- [x] 5. **Payee autofill.** [Payee autofill](SHELL.md#available-now) completes payees used in the last 12 months, fills a new transaction's category and memo, or a split's lines, from the payee's latest transaction or memorized payee, and memorizes new payees; amounts are never filled in. [Autofill tests](../tests/shell_test.cpp) cover completion, the 12-month limit, a simple and a split payee, an imported memorized payee, memorizing and recalling a new payee, and leaving existing transactions alone; [ledger](../tests/ledger_test.cpp) and [import tests](../tests/import_test.cpp) cover recall and memorizing in the core.
- [x] 6. **Undo and redo.** [Edit → Undo and Redo](SHELL.md#available-now) (Ctrl+Z, Ctrl+Y) replay one user action at a time from the edit history (`core/history`), with both sides of transfers, tags, review items and bank matches, and survive a restart (migration 5). [Ledger tests](../tests/ledger_test.cpp) cover ordering, abandoned redo, a refused undo changing nothing and a restart; [shell tests](../tests/shell_test.cpp) cover the keys under both schemes, field typing and drafts first, a transfer from the other account, showing where a change happened, and a restart.
- [x] 7. **Finish register behavior and measure speed.** Complete the checklist below and run the full-data checks on Linux and Windows.

#### Step 7 acceptance

- [x] **Register column widths.** At 200% scaling (Kubuntu, 1920×1080) the Payee column is cut short while Memo stays empty. Share the spare width between Payee and Memo, remember widths the user sets, and check every scaling level on Linux and Windows.
- [x] **Date format in preferences.** The register shows ISO dates (2026-01-02) while Go to Date uses the system's short format. Add a date-format preference (system short format or ISO) used everywhere dates are shown or typed. Until then the current formats stay.
- [x] Apply [fixed register behavior](SHELL.md#preferences-and-fixed-behavior) for reconciled rows, capitalization and warnings about unusual dates, reused check numbers, account moves and reconciled changes. Preserve invalid draft protection. Built, except the account-move warning, which comes with moving a transaction to another account.
- [x] Verify keyboard-only entry, search, editing and transfer navigation. Meet every [speed budget](DESIGN.md#speed) with the full data on both platforms and confirm entry is faster than in Quicken. Accepted on Windows and Kubuntu with the full data (2026-12-18).

Also track [account editing](DATABASE.md#account-details), [category merges and payee renaming](DATABASE.md#renaming) and cross-account search. The seven steps do not assign these to a specific implementation step.

## Risks

| Risk | Response |
| --- | --- |
| A bank connection breaks or is dropped | Keep local history available offline and enter transactions by hand while restoring aggregation |
| SimpleFIN limits | Requests cover at most 90 days and about 24 are allowed per day. One daily sync stays well inside both |
| Cost basis from the feed is wrong | Other apps have [reported mismatched cost basis](https://github.com/we-promise/sure/issues/5679) through SimpleFIN. Use the feed to check share counts only |
| Lot choices missing from QIF | The export doesn't show which lots were sold. Rebuild open lots from the broker's records; keep past gains as Quicken reported them |
| A bug silently corrupts data | Change log, daily snapshots, and a planned daily check that splits, transfers and share counts still add up |
| The project grows without end | Nothing outside the first-release list is added before cutover |

## Open decisions

1. Is use on two computers at once needed? This plan assumes one user on one computer at a time. More would need a small sync service.
2. Is investment performance (rate of return) needed, or only holdings, income and gains? Following benchmarks is decided (phase 6). Comparing them with your own investments needs your rate of return, which suggests yes.
3. When a payee's category changes, offer to recategorize that payee's past uncategorized transactions (as Quicken's "Offer to update past transactions" does)? Only if it's actually used.
4. **App-layer queries:** should the app layer stop running SQL and call the core instead? Today `registermodel`, `mainwindow`, `downloadpanel` and other app files run queries directly, skipping the core's rules and undo grouping. Recommended. Decide before phase 5, because reports would add more queries there.
5. **Core queries:** should the core's SQL move into a separate data-access layer, one class per area (accounts, transactions, feeds, history, imports), each with its own tests? About 230 statements are spread across the core's files. Weigh the cost of moving tested code against clearer boundaries and focused tests. If done, go one area at a time, after the app-layer query decision. Triggers and migrations stay in SQL files.

## Feed references

- [SimpleFIN Bridge](https://beta-bridge.simplefin.org/): price and limits
- [SimpleFIN developer notes](https://beta-bridge.simplefin.org/info/developers): request limits and access URL
- [SimpleFIN protocol](https://www.simplefin.org/protocol.html): transaction IDs and pending items

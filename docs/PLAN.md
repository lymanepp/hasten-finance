# Hasten project plan

## Goal and decision

Build a desktop replacement for Quicken that keeps data private, holds decades of history and never makes you wait. Linux and Windows are both permanent, equal targets. Commit to the full build only after four checks pass: bank coverage, a one-month feed trial, a clean import of the old data, and a register prototype that works well on both systems.

Bank coverage is confirmed, and a first import test of a large real-world file looks good. The register prototype is built and looks good on Windows 11; Linux testing remains. Feed quality is now the main unknown.

**Next implementation milestone:** the [application shell and account navigation](SHELL.md), starting with keyboard travel between linked transfers. The feed trial remains open and live aggregation comes in phase 4.

**In the first release:** registers, splits, transfers, categories, tags, payee autofill, reconciliation, bank feeds, core reports and investment accounts.

**Left out:** bill pay, tax filing, mobile apps, and budgeting or forecasting.

## Name and open-source rules

- **Easy to rename:** The name is defined in one place in the code. The file extension and database name stay neutral.
- **References to Quicken:** Plain comparisons only, with no Quicken logo, colors or lookalike icon.
- **License:** GPLv3 or later, which permits every open-source Qt module and keeps modified versions open when they are distributed.
- **No real financial data in the repository, ever.** Tests, demos and screenshots use a generated 34-year dataset. Speed tests on real data run only on private machines.

## What the importer must handle

The reference case is a QIF export covering more than 30 years, with about 62,000 transactions and 140,000 security prices.

- **Transfers:** QIF writes each transfer twice, once per account. Most pair exactly. The rest go to a review list and are never guessed.
- **Cash-sweep funds:** These show income but no purchase. Treat them as cash.
- **Shares added without a quantity or cost:** Old files contain both. Flag them for review.
- **Old price formats:** Prices from before decimal trading are fractions such as 20 1/4, and some are blank.
- **Possible duplicates:** Some identical transactions are real repeat purchases, so flag them and delete nothing.
- **Dates:** QIF marks years from 2000 on with an apostrophe, as in 1/ 5'04, and pads with spaces.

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

## Architecture

One C++ desktop program with a SQLite file beside it, built from the same source for Linux and Windows. It needs no server and works offline.

| Part | Choice | Why |
| --- | --- | --- |
| Language | Modern C++ (C++20) | Fast, and it gives full access to Qt |
| Interface | Qt 6.12, the current long-term release, with Qt Widgets | Mature editable tables and solid support on both systems. It doesn't depend on the GPU. Both systems use the same Qt release, so they behave the same |
| Compilers | GCC on Linux, MSVC (Build Tools for Visual Studio 2026) on Windows | Each compiler catches mistakes the other misses, and MSVC is Qt's best-supported choice on Windows |
| Look | One custom theme, light and dark, with a custom-drawn register | The app looks equally finished on both systems and doesn't lean on either one's default style |
| Database | SQLite, on the computer's local disk | Fast enough with large headroom. Keep the live file off network shares and cloud-synced folders |
| Bank feed | One replaceable aggregator, initially SimpleFIN, syncing in the background at most once a day | SimpleFIN can request up to 90 days at a time |
| Secrets | Each system's own credential store | The SimpleFIN access URL can read your accounts and must never be stored in plain text |
| Backups | Automatic daily snapshot to a folder the user chooses | Restore is tested, not assumed |

### Why Qt

Ubuntu and Kubuntu now use Wayland for their standard desktops, and Qt supports it well. C# with Avalonia was the runner-up and would be safer and quicker to write. Its Wayland support is [still experimental and off by default](https://avaloniaui.net/blog/release-12-1), which fails the requirement that Linux match Windows. Rust has strong memory safety, but its desktop toolkits have less mature editable tables.

### Keeping C++ safe

1. **Clear ownership.** Use smart pointers and Qt's parent ownership, with no manual `delete`.
2. **Checked builds.** Run the tests with memory and undefined-behavior checkers on every change.
3. **Rules in the database.** The database itself must refuse a transaction whose splits don't add up, so a bug in the interface can't save one. Phase 1 chooses and proves the method.
4. **Separate core.** The accounting code has no Qt interface code in it, so it can be tested thoroughly on its own.

### Supported systems

| System | Role | Standard |
| --- | --- | --- |
| Kubuntu and Ubuntu, on Wayland | Permanent target | Full: function, speed, looks and display scaling |
| Windows 11, native build | Permanent target | Full: the same tests and the same standard |
| WSLg | Development only | Functional: cosmetic flaws found only here are not fixed |

Every change is built and tested automatically on Linux and Windows, and a failure on either one blocks it. Each release ships a Windows installer and a Linux package. Ubuntu's own Qt is older than 6.12 (6.4 in 24.04), so the Linux package bundles its own Qt, as the Windows installer does. The database file is identical on both, so moving between systems means copying one file while the app is closed.

### Development setup

- **Linux:** builds, tests and runs happen in a Docker container (`tools/dev/run`), so the development machine needs only Docker. On WSL2 the app shows through WSLg, at the Windows display scaling.
- **Windows:** `tools/dev/run-windows`, started from WSL, builds and tests natively with MSVC and opens the app on the Windows desktop. Build Tools and Qt are installed on Windows, not in WSL.
- **Windows deploy folder:** `tools/dev/run-windows deploy` makes a folder with the programs, their Qt files and the MSVC runtime that runs on any Windows PC with a double-click. It is the starting point for the installer.

### Data model

This is the starting proposal. Phase 1 tests it, changes it where needed and approves the final design.

- **Transaction:** account, date, payee, number, memo, cleared status. Every transaction has one or more **split** lines, and only splits carry category, tags and amount.
- **Transfer:** one record linking its two sides, so an edit to one side can't leave the other behind.
- **Investment event:** buy, sell, dividend, reinvestment, split, shares in or out. **Lots** are derived from events and can be rebuilt at any time.
- **Feed inbox:** raw bank data is kept untouched and matched to your entries. A feed never overwrites something you typed.
- **Change log:** every edit is recorded, which gives unlimited undo.
- **Original record:** each imported row keeps its source QIF text, so any question about old data can be traced.

The data stays in a standard SQLite file with a one-click CSV export, so you are never locked in again.

## Phases

A phase is never complete until its automated tests are written, registered in the test suite and passing. Record the test command and results with the phase review. Manual checks supplement the automated tests.

The register prototype and the database design can both proceed during the feed trial. The importer starts once the database design is approved.

```mermaid
flowchart TD
    C1["Check 1: Bank coverage (passed)"] --> D{"Go ahead?"}
    C2["Check 2: Feed trial"] --> D
    C3["Check 3: Old data"] --> D
    C4["Check 4: Register prototype"] --> D
    D --> P1["1. Database design"] --> P2["2. Importer"] --> P3["3a. Shell and navigation"] --> R3["3b. Register editing"] --> P4["4. Feeds"]
    P4 --> P5["5. Reports"] --> P6["6. Investments"] --> P7["7. Parallel run"] --> R["First release"]
```

### Check 1: Bank coverage

**Passed.** SimpleFIN supports every institution needed for the trial.

### Check 2: One-month feed trial

- [x] Subscribe for one month ($1.50 plus tax) and connect every institution. **Completed** on 2026-12-17: 6 institutions, 19 accounts (the last added the same day)
- [x] Run a small nightly script that saves the raw responses. **Completed:** `tools/feed/fetch`, run daily at 6:00 AM by Windows Task Scheduler (`tools/feed/schedule`), saves each response to `private/feed/`
- [ ] After 30 days, compare posted transactions with Quicken, account by account
- [ ] Compare share counts with broker statements
- [ ] Log every time a connection needs a new sign-in. *`private/feed/log.txt` records each fetch, its failures and the count of SimpleFIN connection messages; reviewed at the end of the trial*

**Pass:** every posted transaction appears exactly once, and no important connection needs attention more than once in the month.

### Check 3: Old data

- [x] Parse a full QIF export and test splits, transfers and share history
- [x] Compare account balances and share counts with Quicken's own reports for the same date. **Completed** with `hasten-tool validate`: every active account matched to the cent except one whose fund has no ticker, so the QIF carries no current price; with the report's own price it matches too. All share counts matched the Portfolio Value report

**Pass:** all active accounts match to the cent, all share counts match, and every difference in a closed account is explained.

### Check 4: Register prototype

- [ ] Set up a Kubuntu virtual machine for testing
- [x] Build the register in Qt with a 7,600-row generated account: scrolling, inline editing, splits and search. **Completed** in `prototypes/register`, which also has payee autofill, Quicken's date keys and a light and dark theme. Loading every row with running balances takes 10 to 14 ms (budget 100) and saving an edit under 0.1 ms (budget 50), on Linux and Windows, not counting drawing
- [ ] Run it on Kubuntu, Ubuntu and native Windows 11, at 100%, 125%, 150% and 200% display scaling. *Windows 11 at 175% looks good. Kubuntu 26.04 (Plasma 6, Wayland, in a Hyper-V VM via `tools/dev/run-vm`) is sharp at all four levels and follows a scaling change without restarting; at 200% the register's Payee column is cut short. Still to do: Ubuntu, and the four levels on Windows*
- [x] Confirm that it works on WSLg for development. **Completed.** WSLg draws Linux apps at 100%, so the run script passes the Windows display scaling to Qt
- [x] Check appearance and smoothness on real Windows 11 hardware. The prototype looked good at 175% scaling.
- [ ] Check appearance and smoothness on real Linux hardware. A virtual machine can distort both.

**Pass:** it meets the speed budgets, stays sharp at every scaling level, works entirely from the keyboard, and looks good on both Linux and Windows.

### Phase 1: Database design and review

**Status: complete on 2026-12-17.** The [database design](DATABASE.md) was approved, and the automated verification below passes. That verification found that the edit history left out a reconciliation's completion time; migration 3 fixed it the same day.

Settle the database before any permanent code depends on it, because it is the hardest part to change later. This phase can start during the feed trial. The register prototype uses a throwaway version of the database, and what it teaches feeds into the review.

**Decisions to make**

1. **Bookkeeping model:** full double entry, where every transaction balances to zero across accounts and categories, or single entry with linked transfers. Double entry catches more errors. Single entry is closer to how Quicken works.
2. **Where totals live:** calculate each transaction's total from its split lines, or store it and have the database check it. SQLite can't enforce this with a simple rule, so the method must be proven here.
3. **Transfers inside splits:** a paycheck can send money to several accounts in one transaction.
4. **Investments:** how events, lots, stock splits and cash-sweep funds are stored. Shares and prices in the export need up to six decimal places.
5. **Reconciliation and edits:** what happens when someone changes a transaction that has already been reconciled.
6. **Bank feed matching:** how a downloaded item links to your entry, and how a repeated download is recognized.
7. **History and undo:** what the change log records and how long it is kept.
8. **Upgrades:** how a newer app version safely converts an older file, with an automatic backup first.

**Review steps**

- [x] Write the design as a short document with a table diagram, the rules each table enforces, and the reason for each decision. **Completed** in [DATABASE.md](DATABASE.md)
- [x] Walk through hard cases on paper: a 19-line split, a transfer inside a split, a credit card payment, a reinvested dividend, a stock split, an unmatched 1990s transfer, and a duplicate download. **Completed** in DATABASE.md, "Hard cases", and in the tests
- [x] Load the full Quicken export into the draft database on a private machine and check the totals. **Completed** with the importer and validator
- [x] Rerun the speed tests on the draft, including the 10× copy. *Passed on an idle machine on 2026-12-17, on Linux and Windows 11. Category totals were over at 10× (798 ms against 600) until they read each table straight through instead of looking up every line's transaction: now 111 ms, with identical totals. See the speed table.*
- [x] Try to break it: save unbalanced splits, orphaned transfers and half-finished edits, and confirm that the database refuses them. **Completed** in `tests/ledger_test.cpp`
- [x] Get an independent review from someone, or a second AI model, that didn't write the design. **Completed:** [DESIGN_REVIEW.md](DESIGN_REVIEW.md)
- [x] Fix the findings and record the approval. **Completed:** all eight findings fixed and tested (responses in [DESIGN_REVIEW.md](DESIGN_REVIEW.md)); the design was approved on 2026-12-17
- [x] Preserve the original reconciliation completion time in the change log through a numbered migration. Verify the before and after images with `ledger_images`. **Completed:** migration 3 (`0003-reconciliation-history.sql`)
- [x] Pass the database tests in debug, checked and release builds, including the release speed budgets. **Completed** on Linux and Windows 11

**Automated verification**

Run `tools/dev/run test debug`, `tools/dev/run test checked` and `tools/dev/run test release`. To repeat only the Phase 1 tests after a build, run `tools/dev/run ctest --test-dir build/debug -L phase1 --output-on-failure`. Use `build/checked` for AddressSanitizer and UndefinedBehaviorSanitizer or `build/release` for both speed tests.

On 2026-12-17, before migration 3, the Linux runs passed 21 of 22 Phase 1 tests in debug and checked builds and 23 of 24 in release; only `ledger_images` failed. After it, every test passed: 31 of 31 in debug and checked builds with no sanitizer diagnostics, and 33 of 33 in release on Linux and on Windows 11 (`tools/dev/run-windows test`), speed budgets included.

The database tests use synthetic records. [Ledger scenarios](../tests/database_test.cpp) cover the documented hard cases. [Integrity tests](../tests/ledger_integrity_test.cpp) compare generated trades with exact integer calculations, exercise accepted and rejected writes, check the search index and history, and compare a populated file with its upgrade and backup. [Recovery tests](../tests/ledger_crash.cmake) stop a writer before and after commit and reopen the file twice.

**Done when** every decision is written down, every hard case has a correct result, the bad data is refused, the speed budgets are met, and the design is approved. After that, changes are made only through numbered, tested upgrades.

### Phase 2: Importer

**Goal.** Rerun the import from a fresh export with the same result, list exceptions and automatically compare the supplied Quicken reports as in Check 3.

- [x] Import a QIF export into a new ledger through **File → New…**, starting from Quicken data. Keep the current register open until the user saves. (File → Import is for bringing transactions into the open ledger, with Phase 4.)
- [x] Check source identity, transaction records and ledger rules before enabling save. Run balance and holdings checks when the corresponding reports are supplied. Identify skipped checks.
- [x] Show review items and report differences before saving. Allow cancellation and refuse to overwrite existing ledgers.
- [x] Automate repeat imports, report comparisons, cancellation, error recovery and opening the new register in `tests/import_test.cpp` and `tests/shell_test.cpp`. A repeat import must give the same ledger row for row in every table, apart from the import's own time and file name. The dialog tests also cover an existing destination, an export with nothing in it, Back and importing again, and the current register staying open until Save. Not automated: a failed internal check blocking Save, which correct imports can't produce.

**Verification on 2026-12-17.** Linux Docker passed 31/31 tests in both `tools/dev/run test debug` and `tools/dev/run test checked`, and 33/33 in `tools/dev/run test release`. The desktop tests use synthetic exports. A fresh command-line import of the reference export reproduced the [documented comparison](DATABASE.md#the-validator), including the missing price, and two imports of it were identical in all 647,351 rows. A later export changed two account balances, including a linked cash balance. Use reports from the same snapshot when comparing that export.

**Reopened and fixed on 2026-12-17** after the [steps 1–3 review](PHASE_3B_STEPS_1_3_REVIEW.md), with a permanent test for each case in `tests/import_test.cpp`. The checks had passed what was wrong or failed what was right. A false failure matters too, because the import dialog won't save a ledger whose checks fail. Now:
- A second security that shares a ticker needs its own price.
- A quote revised the same day is checked as its latest price.
- A quote for a symbol no security has must be on the review list.
- A balance report row with an amount and no account name is refused, and so is a portfolio row with a value and no shares.
- Each record's original text is compared with the file, line by line.

The reference export and reports give the same results as before.

### Phase 3a: Application shell and navigation

Build the account list and read-only register first. Follow linked transfers in either direction and restore the original selection with Back. The [shell design](SHELL.md) covers split transfers, keyboard profiles and acceptance checks. **Done when** those checks pass on Linux and Windows.

**Complete on 2026-12-17.** The shell design's three acceptance checks are automated (`acceptanceChecks` in the shell tests) on a generated ledger, by keyboard: scroll positions, lines and focus survive a transfer, Back and Forward; both legs of a split, a cancelled choice, an unpaired transfer and an ordinary expense; both keyboard profiles across a restart, with Ctrl+X cutting text in the Find bar; and the ledger file is byte-for-byte unchanged. They pass on Linux (Docker, offscreen), Windows 11, and the Kubuntu 26.04 desktop on Wayland (`tools/dev/run-vm test`, with the VM unlocked). Closing it fixed two gaps: following an unpaired transfer now explains that it's on the review list instead of being unavailable, and Back restores focus to the account list when that's where it was.

### Phase 3b: Register editing

Build entry, editing, splits, transfers, search, payee autofill and undo, all usable without a mouse. Quicken-style date entry (the one-key shortcuts and short typed dates such as "5" or "12/5") is **completed** in the core library, with tests, ready for the real register. **Done when** every speed budget is met on Linux and Windows with the full data, and entering transactions is faster than in Quicken.

Built in this order, each step usable and committed before the next (the [shell design](SHELL.md#register-editing-phase-3b) has the details):

- [x] 1. Writable ledgers: saved as each transaction is recorded, one copy of Hasten per ledger, a daily backup keeping the newest 10. **Completed:** ledgers open for editing (the register stays read-only until step 2), a `.lock` file beside the ledger keeps a second copy out, and a missing file is refused rather than created. The backup of a 30 MB ledger takes about 150 ms.
- [x] 2. Entering, editing and deleting a transaction inline, with Payment and Deposit or one Amount column, and the column chooser. **Completed:** a blank row at the bottom (Ctrl+N) takes a new transaction; the current field is always open for typing (a click or the arrow keys put the cursor in it), Tab and Shift+Tab stay within the transaction, Enter records it and Escape abandons its changes. Moving off a changed row asks to record, discard or stay. Ctrl+D deletes after asking. An unknown category is refused with the reason, keeping what was typed. Until step 4, a split's lines aren't changed in the register; its date, number, payee and memo are.
- [x] 3. Categories and transfers, with the other side kept in step. **Completed:** the category field completes over categories and `[Account]` transfers to open accounts, and spells what's typed as the list does. An unknown category offers to create it, with any missing parent, as income for a deposit and an expense for a payment. A transfer creates its other side with the opposite amount, and the other side follows its date, payee and amount; moving it to another account moves the other side, making it a category removes it, and deleting it deletes both. When the other side is a line of a split, or an investment action, the amount, date and category change there instead. An unpaired transfer from the import can be given a category or another account, which takes it off the review list.
- [ ] 4. An editable Split window.
- [ ] 5. Payee autofill: category and memo, never the amount.
- [ ] 6. Undo and redo.
- [ ] 7. The items below, then a speed check with the full data.

Deferred to this phase, found while testing Check 4:

- [ ] **Register column widths.** At 200% scaling (Kubuntu, 1920×1080) the Payee column is cut short while Memo stays empty. Share the spare width between Payee and Memo, remember widths the user sets, and check every scaling level on Linux and Windows.
- [ ] **Date format in preferences.** The register shows ISO dates (2026-01-02) while Go to Date uses the system's short format. Add a date-format preference (system short format or ISO) used everywhere dates are shown or typed. Until then the current formats stay.

From the review of Quicken's preferences (the [shell design](SHELL.md#preferences-and-fixed-behavior) has the full list), fixed behavior with no setting:

- [ ] Reconciled transactions shown grey.
- [x] Enter records the transaction, Tab moves between fields; typing 12 means 12.00.
- [ ] Capital first letter on payees and categories as typed.
- [ ] Payee autofill from previous entries and memorized payees, memorizing new payees automatically and suggesting only payees used in the last 12 months. It fills the category and memo, never the amount.
- [ ] Warnings: a date more than a year back or a few months ahead, a reused check number, moving a transaction to another account, changing a reconciled transaction, and leaving an edited row unsaved.

### Phase 4: Feeds and reconciliation

Automatic aggregation is a first-release requirement. Users can work offline without connecting an account. File imports remain a fallback. Avoid maintaining separate integrations for individual banks.

The [core feed interface](../src/core/feed.h) and [inbox tests](../tests/feed_test.cpp) exist. The live adapter, connection management, scheduling and matching remain to be built.

Use one aggregation provider for all institutions. Start with SimpleFIN behind the [FeedProvider interface](../src/core/feed.h). Keep authentication, request limits and response parsing in the adapter. Fetch on a worker and pass posted transactions to the shared inbox. Keep external account mappings and sync progress separate for each connection. On a provider switch, confirm links to existing local accounts and review overlapping downloads before creating ledger entries. Different providers may assign different IDs to the same purchase. Keep prior downloads and matches intact.

Add the background sync, matching to your entries, OFX/QFX/CSV import, and statement reconciliation. Keep credentials in the OS credential store and out of logs and raw inbox records. Disconnecting must stop sync and remove local credentials while preserving local history. Explain that provider-side deletion is separate. Under the [SimpleFIN privacy policy](https://beta-bridge.simplefin.org/info/privacy), MX retains banking data indefinitely while connected and removes associated data within two weeks of account or connection deletion.

Linking feed accounts to your accounts, and the Downloaded panel for accepting, matching and ignoring downloads, are designed in the [database design](DATABASE.md#phase-4-linking-feed-accounts-and-handling-downloads) (decisions 9 and 10, approved). Candidate matches are narrowed to the same amount, or none entered, within the payee's or account's usual delay; everything else is hidden.

From the review of Quicken's preferences, fixed behavior with no setting:

- [ ] ALL-CAPS bank descriptions get a capital first letter only, before renaming rules apply.
- [ ] Renaming a downloaded payee creates its rule at once; rules are listed and can be edited or removed (decision 6).
- [ ] Transfer detection: opposite downloads in two of your accounts, a few days apart with no other candidate, are entered as one transfer; less certain pairs wait for you.

Import only posted transactions, and never show pending ones. SimpleFIN returns pending items only when asked, and doesn't promise that one keeps its ID when it posts, so a pending item could vanish or reappear under another ID, with a different amount, without any trail. **Done when** one full statement cycle reconciles for every bank and card account.

**Matching downloads to your entries** can't rely on the amount and a fixed date window. In a test against 20 months of a real checking account's bank history, more than half of the bank's rows shared their amount with another row, because recurring bills repeat. Matching on the amount and nearest date paired many bills with the wrong month. Each payee also has its own delay: direct debits post the same day, mailed bill payments clear 6 to 24 days after the date entered, and some payers take longer still. The matcher works like this:

1. **Learn payee names.** Pairs with only one possible match teach which bank description goes with which payee. Keep that link and use it from then on.
2. **Learn each payee's delay.** Record the usual gap between your date and the bank's date for each payee, and its direction. The match window for a payee follows its history, not a fixed limit. A payee with no history gets a wide window and low confidence.
3. **Assign as a whole.** Among entries with the same amount, choose the set of pairs with the lowest total cost, rather than taking the nearest match one row at a time. The cost combines the date gap measured against the payee's usual delay, whether the payee names agree, and whether the gap runs in the expected direction.
4. **Check against the balance.** After matching, the account's running balance must equal the bank's on each day the bank reports one, apart from items still in transit. Any difference left over shows up as an unmatched item, never as an adjustment.
5. **Ask when unsure.** A match below the confidence threshold goes on a review list with its candidates, and is never accepted silently.

In that test, these rules raised payee agreement to 590 of 596 matches. The only rows left over were genuine errors.

### Phase 5: Reports

Build spending by category, payee and tag, income and expense, net worth over time, and a tax-category report. **Done when** two full years of totals match Quicken's.

### Phase 6: Investments

Add holdings, lots, gains, dividends and prices. Start with taxable accounts, because cost basis for tax purposes matters there and not inside retirement accounts. **Done when** shares match every broker statement and taxable gains match a full year's Form 1099-B.

**Status: design finalized on 2026-12-17 and revised the same day for the price provider and benchmarks ([provider review](QUOTE_PROVIDER_REVIEW.md)). Review it again before starting.**

**Lots** are stored the way Quicken keeps them ([decision 4](DATABASE.md#the-eight-decisions-from-the-plan)):

- A lot for each acquisition (a purchase, reinvestment, shares moved in, grant or vest), with its shares, cost and original acquisition date. Shares moved in from another account keep their original date and cost.
- Each sale or removal records which lots it took shares from. You can pick specific lots; otherwise the account's method picks them (first in, first out by default, or average cost), with an override per security. Either way the choice is stored and never silently re-worked.
- The database refuses a sale whose lot shares don't add up to the shares sold, a lot giving more than it has left, and a lot from another security or account. A stock split adjusts each open lot's shares and cost per share.
- Quicken's lot choices aren't in its QIF export. The importer assigns lots first in, first out and lists taxable sales on the review page, to check against Quicken's lots or the 1099-B.

**Values** come from one shared calculation used by registers, account lists, reports and the validator:

- A holding with no price is never valued at zero. The total shows what is known and is marked incomplete, listing the unpriced holdings. A price of zero entered on purpose is kept apart from a missing one.
- Each holding shows the date and source of the price used, and a price older than a stock split is flagged until a newer one arrives.
- Prices are unadjusted closes. Transactions already record splits and dividends, so adjusted prices would count them twice.

**Prices may only come from a provider whose terms let them be kept forever** for private use, including in backups, after the subscription ends. A ledger lasts decades and outlives providers; cancelling must never mean deleting price history. That rules out Tiingo, Massive, Twelve Data and Finnhub, whose terms all require deleting data when a plan ends. EODHD's published policy allows keeping data after cancelling; read its full terms before building.

**Prices** come from four places, in this order:

1. **History from Quicken.** Quicken's QIF export includes price history only for securities that have a ticker symbol, so 43 securities in the reference export came across with none. Before the final export, give each of them a placeholder symbol starting with `_` and turn off online quotes for them; the importer drops those placeholders.
2. **EODHD's free plan, one request per security,** for stocks, ETFs, mutual funds and benchmark indices. The request names the ticker symbol, which is acceptable; share counts, balances and accounts are never sent. The plan allows 20 requests a day and one year of history. A request asks for a date range, so a symbol skipped one day gets every missed day the next: going over the limit makes a price a day old, never loses one. The requests go to held securities first, then benchmarks, then catch-up, rotating when there are more symbols than requests; the price status shows the day's usage ("14 of 20 requests used today"). Today's need is about 9 held securities plus the chosen benchmarks.
3. **A paid plan, only if the free one runs short,** or to fill history older than a year, such as a benchmark's past. The preferred one is **Marketstack Basic** ($8.99 a month billed yearly, $9.99 monthly: 10,000 requests a month, 10 years of history, indices), once Marketstack confirms in writing that prices may be kept after cancelling and that it covers US mutual funds; its published terms don't say. Otherwise EODHD's All-World plan ($19.99 a month, $16.58 billed yearly), whose downloads stay usable after cancelling. EODHD lists mutual funds only under a $49.99 plan while its API documentation says they're covered, so fund coverage is checked first for both.
4. **Statements and bank-feed files** for funds with no public ticker, such as many 401(k) plan funds, or the price entered by hand.

Online prices are optional, and Hasten works fully offline. Yahoo Finance is left out: its usable endpoints are unofficial and against its terms. Fidelity has no API for individual investors. The EODHD key is kept in the system credential store and out of logs. Downloaded data isn't redistributed.

**Benchmarks** are indices you choose to follow, such as the S&P 500, for comparing with your investments. Add the ones that matter to you, and remove them, from a list in Hasten; each is a security marked as followed, with its own prices, held in no account, so it never changes net worth. Choose the price index or a total-return version where the provider offers one: a price index leaves out dividends, so it understates what a fund that reinvests them earned. A benchmark's history comes from Quicken where it was tracked there, otherwise from EODHD.

**Updating prices:**

- One morning download, after EODHD's overnight update (finished around 6 AM Eastern), brings both the previous day's stock closes and mutual fund prices, which are published later. On startup Hasten fetches any trading days missed while a security was held or followed, skipping weekends and market holidays. It respects each provider's limits, waits and retries after a temporary failure, and tells a price not yet published apart from a bad key or an unavailable plan. Until then it shows the previous price with its date.
- It rechecks the last few trading days for corrections. Prices are saved in one short write after the download finishes. Downloading the same data again changes nothing, and a partial download leaves the missing securities to retry.
- Prices entered by hand or imported from Quicken are protected by default. A download can correct an earlier download from the same provider, and the preferred provider can replace a fallback one, never the reverse. Automatic corrections are recorded with the old value, separately from undo.

**Database changes,** in one numbered migration: the `lot` and `lot_use` tables; the cost-basis method on each account, with an override per security; on each price, the provider, the time it was fetched and a lock (keeping the existing `source`: entered by hand, imported or downloaded); each provider's symbol for a security, since providers spell some differently; a switch per security to turn online prices off; a mark for benchmarks you follow; and the record of automatic price corrections.

**Tests before the default provider is chosen:** a `hasten-tool quotes-test` command reports coverage, differences from Quicken's and statement prices, request counts, download size, memory and time, without saving any prices. Cases: a normal month end, a holiday week, a stock split, a late fund price, a price of zero, a missing price, a month offline, an interrupted download, rate limiting, a corrected close and locked prices. Further cases: a benchmark's prices never change net worth, and checking the outgoing requests proves nothing but symbols and dates is sent. The pilot also checks that EODHD's closes and fund prices match Quicken and statements for every current holding and chosen benchmark, on the free plan. The [provider review](QUOTE_PROVIDER_REVIEW.md) has the evidence; the earlier [price proposal](QUOTE_DESIGN_REVIEW.md) is superseded where they differ.

### Phase 7: Parallel run and cutover

Keep both systems current through three month-ends. **Done when** all three match with no unexplained difference and a backup has been restored successfully. Then archive the Quicken file along with a final QIF export.

## Risks

| Risk | Response |
| --- | --- |
| A bank connection breaks or is dropped | Keep local history available offline and offer file import while restoring aggregation |
| SimpleFIN limits | Requests cover at most 90 days and about 24 are allowed per day. One daily sync stays well inside both |
| Cost basis from the feed is wrong | Other apps have [reported mismatched cost basis](https://github.com/we-promise/sure/issues/5679) through SimpleFIN. Use the feed to check share counts only |
| Lot choices missing from QIF | The export doesn't show which lots were sold. Rebuild open lots from the broker's records; keep past gains as Quicken reported them |
| A bug silently corrupts data | Change log, daily snapshots, and a daily check that splits, transfers and share counts still add up |
| The project grows without end | Nothing outside the first-release list is added before cutover |

## Open decisions

1. Is use on two computers at once needed? This plan assumes one user on one computer at a time. More would need a small sync service.
2. Is investment performance (rate of return) needed, or only holdings, income and gains? Following benchmarks is decided (phase 6). Comparing them with your own investments needs your rate of return, which suggests yes.
3. Which Linux package format: AppImage or Flatpak? Either can bundle Qt 6.12.
4. When a payee's category changes, offer to recategorize that payee's past uncategorized transactions (as Quicken's "Offer to update past transactions" does)? Only if it's actually used.

## Sources

- [SimpleFIN Bridge](https://beta-bridge.simplefin.org/): price and limits
- [EODHD pricing](https://eodhd.com/pricing), [keeping data after cancelling](https://eodhd.com/help/storage) and [terms](https://eodhd.com/financial-apis/terms-conditions)
- [Marketstack pricing](https://marketstack.com/pricing) and [APILayer's marketplace terms](https://www.ideracorp.com/Legal/APILayer/Marketplace-Terms-of-Use), which defer to Marketstack's own
- Terms that rule out keeping prices: [Tiingo, section 1.6](https://www.tiingo.com/tos/), [Massive, section 8](https://massive.com/legal/market-data-terms-of-service), [Twelve Data, section 16.2](https://twelvedata.com/terms) and [Finnhub](https://finnhub.io/terms-of-service)
- [Quicken Community: prices for securities with no ticker](https://community.quicken.com/discussion/comment/20404103)
- [Fidelity: real-time quotes](https://fidelity.com/customer-service/how-to-get-real-time-quotes)
- [SimpleFIN developer notes](https://beta-bridge.simplefin.org/info/developers): request limits and access URL
- [SimpleFIN protocol](https://www.simplefin.org/protocol.html): transaction IDs and pending items
- [Avalonia 12.1 release notes](https://avaloniaui.net/blog/release-12-1): Wayland status
- [Qt supported platforms](https://doc.qt.io/qt-6/supported-platforms.html): compilers and systems for Qt 6.12

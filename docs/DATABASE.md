# Database design

**Status: approved on 2026-12-17** (the principles and the enforcement, reconciliation and precision choices on 2026-12-16). From here the schema changes only through numbered, tested migrations; migration 1 is frozen.

## Principles

- **It works like Quicken.** Every transaction belongs to one account. Its split lines each carry a category, a transfer to another account, or neither. Categories are a list, not accounts; there are no debits or credits anywhere. This is single entry with linked transfers.
- **Nothing that can be computed is stored.** Transaction totals, account balances and holdings are all computed. Lots are the exception: which shares a sale used is a choice, and shares moved in keep an original date and cost that no transaction shows, so lots are stored (decision 4). Computing them is fast enough (see the speed table in the plan), and stored totals are a common source of wrong balances.
- **Exact numbers.** Money is whole cents. Share quantities and prices are whole millionths (6 decimal places, the most the reference export uses). All are 64-bit integers.
- **Dates are ISO text,** `YYYY-MM-DD`, which sort correctly and stay readable in any SQLite tool.
- **Imported rows keep their source.** Each one points to the original QIF text.

## Tables

```mermaid
erDiagram
    account ||--o{ txn : holds
    txn ||--|{ split : "has 1 or more"
    split }o--o| category : "category"
    split |o--o| split : "transfer partner"
    split }o--o{ tag : "split_tag"
    txn ||--o| invest : "investment detail"
    invest }o--o| security : "of"
    security ||--o{ price : "priced"
    account ||--o{ reconciliation : "reconciled"
    txn }o--o| source_line : "imported from"
    source_line }o--|| import_file : "in"
    account ||--o{ feed_item : "downloaded"
    feed_item |o--o| txn : "matched"
```

| Table | Holds | Rules the database enforces |
| --- | --- | --- |
| `account` | Name, kind (bank, cash, credit card, asset, liability, investment), tax treatment, description, closed flag | Name unique; kind from the list. Tax treatment is an option on investment accounts (taxable, tax-deferred or tax-free) and is taxable for every other kind |
| `category` | Name, parent (for `Auto:Fuel`), income or expense, tax line, hidden flag | Name unique under its parent; a child has the parent's income or expense kind, and changing a category's kind changes its subcategories with it; no category is its own parent or sits under its own subcategory |
| `tag` | Name, description | Name unique |
| `txn` | Account, date, number, payee, memo, cleared status (none, cleared, reconciled), void flag, source line | A real date (every date column is checked with `date(x) IS x`, because `date()` gives NULL for an impossible date and a CHECK that comes out NULL passes); cleared status from the list; at least one split line |
| `split` | Transaction, order, category *or* transfer partner, memo, amount in cents | Not both a category and a transfer. A transfer's partner line is in a different transaction, points back, and has the opposite amount |
| `split_tag` | Split line, tag | Each pair once |
| `invest` | For investment transactions: action, security, quantity, price, commission, split ratio | Action from the list; quantity and security present when the action needs them (see below); a ratio only on a stock split. The list of actions can't be changed except by a migration, because every transaction's rules depend on it |
| `security` | Name, symbol, kind, goal, cash-equivalent flag | Symbol unique when present |
| `price` | Security, date, price, source (entered by hand, imported or downloaded) | One price per security per day. Prices entered or corrected by hand, and every deleted price, are in the edit history |
| `reconciliation` | Account, statement date, statement ending balance | Checking that the ending balance still adds up is decided in phase 4, with the rule for transactions dated after the statement |
| `memorized_payee`, `memorized_line`, `memorized_line_tag` | For autofill: a payee and its memo; its usual lines, each with a category *or* transfer account and a memo; each line's tags. No amounts, since a payee's amount differs from one time to the next | Payee unique. Lines link to categories, accounts and tags by id, like a transaction's, so a rename carries through and deleting one in use is refused |
| `import_file`, `source_line` | Each import: file name, SHA-256 and time; each record's original text and line number. Permanent (see below) | Same file can't be imported twice by accident |
| `review` | The importer's exception list: kind, transaction, line and the line's state when listed, detail, resolved flag | An open item excuses the matching violation. For a rule about one line (a transfer), it names the line and excuses it only while the line's account and amount are unchanged, so a new problem in the same transaction is still refused |
| `feed_item`, `feed_match` | Phase 4: raw bank-feed data, untouched, and its link to your transaction | One row per local account, provider and provider transaction ID; each item matches at most one transaction |
| `change_log` | Every insert, update and delete of what you enter (accounts, categories, tags, transactions, lines, tag assignments, investment details, securities, memorized payees with their lines and tags, reconciliations), as before-and-after JSON, grouped by user action | Written by triggers, so no edit is missed. Since migration 2 it also logs review items, confirmed bank matches, each transaction's link to its import record and every deleted price, so undoing a deletion brings back what was deleted with it (architecture review, finding 4). Not logged: imports (bulk writes), bank-feed items, import records, and prices added or corrected automatically |
| `txn_search` | Full-text index of payees and memos (SQLite FTS5) | Kept in step by triggers; rebuilt once after a bulk write |

**Import records are permanent** (approved 2026-12-17, to revisit if the size ever matters). `import_file` and `source_line` stay after the import, so a question about any old transaction can be answered from its original text years later, even if the QIF file is gone. The bank-file imports of phase 4 (OFX, QFX, CSV) use the same two tables. The cost is at most the size of the imported files, about 13 MB for the reference export. A later "forget import sources" command can remove the text if that ever matters.

**Indexes for the real screens:** `txn(account, date, id)` for registers, `split(category)` with the transaction date for reports, `split(transfer partner)`, `price(security, date)`, and the full-text index.

## Investments

An investment transaction is an ordinary `txn` with split lines for its cash, plus one `invest` row for the security side. So an investment account's cash balance is the sum of its split lines, exactly like a bank account, and holdings are the sum of `invest` quantities.

| Quicken action | Cash lines | Shares |
| --- | --- | --- |
| `Buy`, `BuyX` | minus the cost (`BuyX`: a transfer from another account pays it) | plus quantity |
| `Sell`, `SellX` | plus the proceeds | minus quantity |
| `Div`, `IntInc`, `CGLong`, `CGShort`, `CGMid` (and `…X`) | plus, to the income category | none |
| `ReinvDiv`, `ReinvInt`, `ReinvLg`, `ReinvSh`, `ReinvMd` | income line plus an equal purchase line: net zero | plus quantity |
| `ShrsIn`, `ShrsOut` | none | plus or minus quantity, at the given cost |
| `StkSplit` | none | multiplied by the ratio (stored as two whole numbers, new over old) |
| `XIn`, `XOut`, `ContribX`, `WithdrwX`, `Cash` | transfer or category line | none |
| `Grant`, `Vest`, `Exercise`, `Expire` | as their cash fields say | as their quantity fields say; detail kept in `invest` |

**Lots are stored,** as Quicken keeps them (decision 4). **Cash-sweep funds** have the cash-equivalent flag, so their income counts as cash and they need no purchase.

## How the rules are enforced

SQLite can check one row at a time (constraints and triggers), but it can't check a rule across several rows at commit time. A transfer needs that, because its two sides are written one after the other. The design uses three layers:

1. **Row rules as constraints and triggers:** types, allowed values, real dates, foreign keys, "not both a category and a transfer", category trees without cycles, and the fixed list of investment actions. Reconciled lines are *not* locked here: decision 5 allows editing them after a warning, which the register (phase 3) gives, and the reconciliation check (phase 4) shows which statement no longer adds up.
2. **Cross-row rules as one view, `violations`.** Each row of the view is one broken rule: a transfer whose partner doesn't point back or doesn't have the opposite amount, a transaction with no lines, an investment event missing its quantity, a reconciliation that no longer adds up.
3. **One write path.** All changes go through the core library's write function. It runs the change inside a transaction, checks `violations` for the rows it touched, and rolls everything back if anything is listed. The validator and the daily health check read the same view.

   "The rows it touched" are noted by temporary triggers (`connection.sql`), so every table a rule reads needs one: transactions, lines and investment details (insert, update and delete), review items, and an account's kind, which decides a rule for all its transactions. A table a rule reads but ordinary writes must not change, the list of investment actions, refuses changes instead. The ledger tests check after every accepted change that the whole file, not only the touched rows, has no violation.

   A **bulk write**, such as an import, skips the edit history and the search index's row-by-row updates, then rebuilds the index once. It turns both off and back on inside its own transaction, so a failure or a crash can't leave them off.

This means a bug in the interface can't save a bad transaction. A different program writing to the file directly (such as an SQLite browser) could; the daily check would then report it. The alternative is to route every write through `INSTEAD OF` triggers on views that take a whole change as JSON, so even outside programs are refused. That is stricter, but it is much more SQL and is harder to change. **Approved:** the view plus the single write path. Phase 1 proves it by trying to save unbalanced, orphaned and half-finished changes in tests.

## Schema files and upgrades

The schema lives in plain SQL files, not in C++:

- `src/core/sql/migrations/0001-initial.sql`, `0002-….sql` and so on. A new file runs every migration from the first; an older file runs the ones it is missing, after a backup is saved beside it. `PRAGMA user_version` records how many have run. A released migration never changes.
- `src/core/sql/connection.sql`: temporary triggers that every connection sets up for the write path. Not part of the saved file.
- `src/core/sql/schema.sql`: the resulting schema, for reading and review. It is generated, and a test fails when it no longer matches the migrations.

The build turns the SQL files into data inside the program (`cmake/embed_sql.cmake`), and checks that migrations are numbered from 0001 with none missing.

Migration 1 was changed in place until the design was approved on 2026-12-17, while no file outside testing used it. It is now frozen.

**Telling Hasten files apart.** Migration 2 sets SQLite's `application_id` to `Hstn` (0x4873746e). A version 1 file, from before the mark, is recognized by its tables and views. Any other SQLite file, an empty file or one from a newer Hasten is refused before anything in it changes, even the journal mode.

**Migration 3** adds a reconciliation's completion time to its edit history, so undoing a deleted reconciliation restores the original time. History written before the upgrade keeps its rows as they were.

**Opening files safely** ([architecture review](ARCHITECTURE_REVIEW.md), findings 1 and 2):

- **Checking** (`validate`, `report`) opens the file read-only and reads one consistent snapshot. It never upgrades, so a version 1 file can be checked as it is.
- **Editing** upgrades an older file, after saving a backup beside it.
- **Importing** builds the new file in a hidden folder beside the destination and moves it into place only when complete and closed, without replacing an existing file. A refused or failed import leaves nothing behind. Moving it into place uses a hard link, so the destination's disk must support them (most do; some USB sticks and network drives don't).
- **A report** is written to a temporary file and replaces the old one only when complete. It refuses to write over any of its inputs or the database's SQLite companion files (`-wal`, `-shm`, `-journal`), including through links.

**To change the schema:** add the next numbered migration file, run `tools/dev/run build/debug/tests/schema_test src/core/sql/schema.sql --update`, and commit both. The diff of `schema.sql` shows exactly what changed.

## The eight decisions from the plan

| # | Decision | Proposal |
| --- | --- | --- |
| 1 | Bookkeeping model | **Decided:** like Quicken, single entry with linked transfers |
| 2 | Where totals live | **Approved:** computed from split lines, never stored. Nothing can disagree. On the reference file, every account's balance takes about 50 ms and the largest register with running balances about 20 ms (see the plan's speed table). If ten times the data needs it, a summary per account and month kept by triggers, which the daily check compares with a fresh calculation |
| 3 | Transfers inside splits | **Approved:** a split line can be a transfer, and every transfer line has its own partner line on the other side, paired one to one. Unlike Quicken, lines are never combined: a paycheck sending an employee contribution and an employer match to a 401(k) gives the 401(k) one transaction with two lines. The importer splits Quicken's combined lines to match |
| 4 | Investments | Ordinary transactions plus an `invest` row (above). **Approved:** shares and prices in millionths, and lots stored as Quicken keeps them (phase 6 migration). A `lot` row for each acquisition (purchase, reinvestment, shares moved in, grant or vest) holds its transaction, security, shares, cost and original acquisition date, which can be earlier than the transaction for shares moved from another account. A `lot_use` row records how many shares each sale or removal took from which lot: your specific-lot choice, or else filled in by the account's method (first in, first out by default, or average cost) and kept. Rules: a sale's lot shares add up to the shares sold, no lot gives more than it has left, and a lot belongs to the sale's security and account. A stock split adjusts each open lot's shares and per-share cost. Quicken's lot choices aren't in its QIF export, so the importer assigns lots first in, first out and lists taxable sales for checking against Quicken or the 1099-B |
| 5 | Editing reconciled transactions | **Approved:** allowed after a warning. The edit is logged, and the reconciliation check shows which statement no longer adds up |
| 6 | Bank-feed matching | **Approved:** raw items kept untouched in `feed_item`, unique by local account, provider and provider transaction ID. A match links an item to a transaction and never changes what you typed. Renaming rules (phase 4) turn a bank description into the payee shown in the register, and can set the category; the raw description stays in `feed_item`. Payee names learned while matching, as in the plan's matching rules, become suggested rules |
| 7 | History and undo | **Approved:** triggers write every change to what you enter to `change_log`, grouped by user action; undo replays a group backwards, newest change first, so a line is restored before its tag assignments. A tag assignment's log row names the line in `row_id` and both keys in its JSON. Kept forever, so undo and redo go back without limit, in order, and survive closing the app. Undoing one old change while keeping later ones is left for later: it is safe only when nothing later touched the same rows |
| 8 | Upgrades | **Approved:** `PRAGMA user_version` holds the schema number. Numbered upgrade scripts run in order, after an automatic backup with `VACUUM INTO` |

## Phase 4: linking feed accounts and handling downloads

**Approved** (decisions 9 and 10), with the candidate rules in decision 10 added. Both arrive in one new migration, before feeds are built. Decision 6 is unchanged: downloaded items stay as received.

**9. Linking a feed account to a Hasten account.** A `feed_link` row says which Hasten account a provider's account feeds:

| Column | Meaning |
| --- | --- |
| `provider`, `external_account_id` | The provider's own account ID, such as SimpleFIN's. Together they are the key: a feed account feeds at most one Hasten account |
| `account_id` | The Hasten account. Unique with `provider`: an account takes at most one feed account from each provider |
| `start_date` | Items posted before it are skipped, because the history already holds them. Defaults to the day after the account's newest transaction |

- **Choosing.** A Connect Accounts window lists every unlinked feed account with its institution, name, last four digits and balance. Each can go to an existing Hasten account, a new account, or not be downloaded. Nothing is linked without your choice, however strong the evidence. Names alone are too easily confused across many accounts, so the suggestion weighs, strongest first:
  - **Recent transactions:** the feed account's last few weeks of items have the same amounts, on nearby dates, as entries in the Hasten account. This works even when names and balances don't help.
  - **Last four digits:** SimpleFIN has no account-number field, so they come from the feed account's name, and agree if they appear in the Hasten account's name or number.
  - **Balance:** the Hasten balance on the provider's balance date equals the provider's. Items still in transit can make them differ, so this only supports the others.
  - **Institution:** only accounts that look like they belong to the same institution are suggested.
- **Unlinked accounts** are not stored. When one is linked, the next download reaches back to its start date, up to the provider's limit (SimpleFIN: 90 days, fetched in requests of at most 45).
- **Relinking.** A provider can issue new account IDs when an institution is reconnected. When a new feed account's institution, last four digits and balance agree with a linked one that has stopped reporting, the window offers to move the link. Items that come back under new transaction IDs are recognized by the matcher (the plan's phase 4) rather than entered twice.
- Changes to links are logged and can be undone, like any other change.

**10. Entering, matching and ignoring downloads.** A Downloaded panel under each register lists the account's items that are neither matched nor ignored, with the date, the bank's description, the amount, and a suggestion from the matcher:

- **Accept** creates a transaction from the item: the posted date and the amount, the payee from the renaming rules, and the category from the memorized payee. It is linked through `feed_match`.
- **Match** links the item to a transaction you entered, through `feed_match`. A match never changes what you typed, with one exception: a transaction entered without an amount takes the item's. Candidates come from the matcher; you can choose a different one, but only among them (below).
- **Ignore** hides the item. A `feed_ignore` row (the item's ID) records it, and the item itself stays, so the next download doesn't bring it back as new. Show Ignored lists them to restore.
- **Accept all** takes every suggestion above the matcher's confidence threshold. Anything below it waits for you, never accepted silently.
- **Unmatch**, from a register transaction, returns its item to the panel.
- Accepting or matching marks the transaction cleared, as in Quicken. The register marks transactions linked to a download.
- Every action is one undoable step in `change_log`.

**Candidates.** Matching hides every transaction that can't be the item, or obviously isn't, rather than ranking it low. A transaction is offered only when all of these hold:

- It is in the item's account, not void, not reconciled, and not already matched to another item.
- Its amount equals the item's, or it has none yet (entered with a zero amount).
- Its date is within the window for that payee and account. The window comes from the [plan's matching rules](PLAN.md#phase-4-feeds-and-reconciliation): the payee's usual delay between your date and the bank's, and its direction, once there is history. Without payee history, the widest delay seen in the account, plus a margin. Without any history, from 7 days after the item's posted date back to 30 days before it.

What remains is ranked by the matcher: the date gap against the expected delay, then the payee. With nothing left, the item offers Accept only. A transaction with a mistyped amount is corrected first, then matched. Renaming rules (decision 6) will make the payee comparison stronger and, later, narrow candidates by payee as well.

## Proposed: account details

**11. Account details. Awaiting approval.** The account Details window (right-click an account, Details…) shows what the ledger already holds: name, type, description, status, balance, transactions and the last reconciliation. It is read-only until account editing (phase 3b). Proposed columns, added to `account` by one migration, all optional:

| Column | Meaning |
| --- | --- |
| `subtype` | Finer than `kind`, as Quicken offers: checking, savings, money market, CD; brokerage, IRA, Roth IRA, 401(k) or 403(b), HSA, 529; house, vehicle; mortgage, loan. QIF exports don't carry it, so imported accounts start blank |
| `institution` | The bank or brokerage's name. Once the account is linked to a feed (decision 9), it comes from the feed and is shown read-only; typed only for unlinked accounts |
| `account_number` | Shown masked except the last four digits, with a button to reveal. Its last four help link feed accounts (decision 9) |
| `routing_number` | Bank accounts |
| `credit_limit` | Cents. Credit cards and lines of credit. QIF's `L` field fills it on import |
| `interest_rate` | Annual percentage rate, in millionths of a percent |
| `opened` | Date the account was opened |
| `website` | The institution's site for this account, opened by a Go button beside it |
| `notes` | Free text, such as contacts and phone numbers |
| `separate` | 0 or 1. The account is kept out of net worth, reports, budgets and other totals, as with Quicken's "Keep this account separate": a parent's account or a small business in the same file |
| `hide_in_lists` | 0 or 1. Left out of the account lists offered while entering transactions, such as transfer targets. Existing transfers to it still show |
| `hide_in_bar` | 0 or 1. Left out of the account bar, for accounts never opened directly, such as escrow. Still reachable by following a transfer, and listed under View → Show Hidden Accounts |

Changes are logged and undoable like any other edit.

Not added, from Quicken's Account Details: a customer ID (a sign-in name, which shouldn't sit beside financial data), a contact name and phone (notes covers them), and second and third web pages. Considered for later:

- **Account intent**, overriding which account bar group an account appears in, such as an HSA under Retirement.
- **Minimum and maximum balance alerts**, once there are alerts or a cash-flow forecast to show them.

## Importing QIF

What the reference export contains, and how each part maps:

| QIF | Becomes |
| --- | --- |
| `!Account` (types `Bank`, `CCard`, `Cash`, `Oth A`, `Oth L`, `Invst`, `Port`, `401(k)/403(b)`) | `account`, with the kind mapped; every investment type becomes `investment`. QIF doesn't say which accounts are tax-deferred, so all are imported as taxable and marked afterwards |
| `!Type:Cat` | `category`; `Parent:Child` names become the tree |
| `!Type:Tag` | `tag`. `Category/Tag` in transactions gives the line's tag |
| `!Type:Bank`, `CCard`, `Oth A`, `Oth L` records | `txn` and `split`. `S`, `E` and `$` lines are split lines; otherwise `L` and `T` make one line |
| `!Type:Invst` records | `txn`, `split` and `invest`, per the action table |
| `!Type:Security`, `!Type:Prices` | `security`, `price` |
| `!Type:Memorized` | `memorized_payee` and its lines, linked by id; amounts dropped. A category, account or tag that no longer exists is left empty and listed in `review` |

**Reading the text:** the file is Windows-1252 with CRLF line ends. Dates like `1/ 5'04` (apostrophe means 2000 or later) and `1/5/99`. Amounts with thousands commas. Prices as decimals, fractions such as `20 1/4`, or blank (skipped, and counted). Cleared `*` or `c` means cleared, `X` or `R` reconciled.

**Transfers:** QIF writes each transfer twice, once in each account. The importer pairs them by account pair, opposite amount and date, then by payee when several match. A transfer to the account itself (an opening balance, or cash moving inside an investment account) needs no partner. When one transaction sends several lines to the same account, as a paycheck with an employee contribution and an employer match both going to a 401(k), Quicken writes the other side as one combined line; partners are line to line, so that line is split to match, keeping its total, but only when the match on that date is unique. Anything that doesn't pair exactly goes to `review`; nothing is guessed.

**Investment rules learned from the reference export,** each confirmed against Quicken's own balances:

- `Exercise` brings cash in (the `Buy` that follows spends it).
- A negative share quantity keeps its sign: a `ShrsOut` of -10 adds 10 shares.
- `StkSplit` writes the ratio times ten: a 2-for-1 split is `20`.
- A holding that ends below zero, such as shares removed from a cash-sweep fund that only ever paid dividends, is worth nothing in Quicken's balances. Each is listed in `review`.
- Market value adds the holdings' exact values and rounds the total to the cent once.
- A security with no symbol has no price lines in the QIF, so its value uses its latest transaction price, which can be out of date.
- Two securities can share a symbol. The schema keeps symbols unique, so the second keeps none, but both get the prices written under that symbol.

**Review list,** never silently fixed: unpaired transfers, shares added without a quantity or cost, negative share quantities and holdings, possible duplicates, balance adjustments, blank prices, shared symbols, repeated memorized payees, and anything the importer can't read.

- **Possible duplicates** are transactions in one account with the same date, payee and amount that nothing else tells apart: the same check number, memo and lines, no transfer partner of their own, and not every copy reconciled. In the reference export 256 groups share date, payee and amount, but 255 were reconciled against statements in full, so they are genuine (several airline tickets, two purchases at one shop); one is listed.
- **Balance adjustments** are amounts that force a balance: Quicken's "Balance Adjustment", "Update Cash Balance", or a transfer of an account to itself other than its opening balance. Outside asset accounts each is listed; in asset accounts they are value estimates, such as a home's, and are grouped by account for a check that each account is one where estimates belong.

**Running it:** `hasten-tool import <file.qif> <new.hasten>` imports into a new file in one bulk change through the write path and prints counts only. The reference export (62,459 transactions, 140,482 prices) imports in about 7 seconds into a 29 MB file, on a machine busy with other work.

## The validator

The desktop import dialog runs the checks on a closed, staged database reopened for inspection. It requires the first three checks to pass before saving. It runs the last two when the user selects the corresponding reports and shows any differences before publication. The command-line validator uses the same checks.

1. **It's the same file:** the QIF's SHA-256 equals the one recorded at import. A different export is reported as such, and the other checks still run, so two exports can be compared on purpose.
2. **Every record is accounted for:** each QIF transaction, price and security was imported or is on the review list. Each transaction appears exactly once, with the same account, date, payee, memo, number, cleared status and void flag, and for investments the same action, security, shares, price, commission and split ratio. Its lines (amounts, categories, transfer accounts and partners, memos and tags, in order) must equal those of a fresh import of the same file in memory. The fresh import catches a line moved between categories that keeps every total, but not a mistake the importer makes every time; the checks against Quicken's reports below do.
3. **The database's own rules hold:** `violations` is empty.
4. **Balances match Quicken:** account balances on a given date equal Quicken's Account Balances report, saved as CSV. Investment balances there are market value, so they also need the security prices on that date. Every account in the report must match to the cent, and every other account must be zero.
5. **Shares and cash match Quicken:** each investment account's share counts (to the 4 decimals Quicken shows) and cash equal the Portfolio Value report, saved as tab-separated text, and investment accounts not in it hold nothing. Older Quicken versions can keep an investment account's cash in a linked bank account and report that account's balance as the cash; QIF doesn't record the link, so a cash figure that equals exactly one other account's balance is accepted and listed. Prices that differ are listed but don't fail the check, since they come from Quicken's price history rather than the import.

Run it with `hasten-tool validate <file.qif> <file.hasten> --balances <report.csv> --portfolio <report.txt>`. It prints counts only; `--details` lists each failure or note by account and amount.

On the reference export, checks 1, 2, 3 and 5 pass: every record is accounted for, no rule is broken, and all 6 holdings, 12 cash balances and 21 empty investment accounts match. For check 4, 121 of 122 accounts match to the cent. The one left holds a security with no symbol, so the QIF has no price lines for it and its latest price is from a February 2026 transaction; with the price the Portfolio Value report shows, it matches too.

## Renaming

Everything that has a name (accounts, categories, tags, securities) is referred to by id everywhere else, including memorized payees. Renaming changes one row; every transaction shows the new name at once, and the edit history keeps the old one for undo. Names must be unique ignoring case, among accounts, tags and securities, and among categories under the same parent, so renaming to a name already in use is refused. Moving a category is a change of its parent, with the cycle and income-or-expense rules above.

Two operations build on this, planned for the register (phase 3), each one undoable write:

- **Merge,** what Quicken does when you rename a category to an existing name: move every line, subcategory and memorized line to the other one, then delete the first.
- **Rename a payee everywhere:** payees are text on each transaction, as in Quicken, so this updates every matching transaction, and the memorized payee. The search index follows.

## Hard cases

| Case | Result |
| --- | --- |
| A 19-line split | One `txn`, 19 `split` rows; the total is their sum |
| A transfer inside a split (paycheck to 401(k)) | A paycheck line with a transfer partner, which is a one-line transaction in the 401(k) |
| A credit card payment | A checking transaction whose line transfers to the card; the card's partner transaction has the opposite amount |
| A reinvested dividend | An income line and an equal purchase line (net zero cash), and an `invest` row adding shares |
| A stock split | An `invest` row with the ratio; no cash lines. A ratio on any other action is refused, and holdings apply a ratio only to a stock split |
| An unmatched 1990s transfer | Imported with its transfer line unpaired and listed in `review` for that line. Editing the transaction's memo is fine; adding a second unpaired line, changing the listed line, or resolving the item without pairing the line is refused |
| A duplicate download | `feed_item` is unique by local account, provider and provider transaction ID, so the second copy is refused |

## Library

The core library uses the SQLite C library directly, so the database code has no Qt in it, like the rest of core. The build downloads a pinned SQLite release with a checked hash, the same version on Linux and Windows.

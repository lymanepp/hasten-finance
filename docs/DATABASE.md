# Database design

[Implementation plan](PLAN.md) · [System design](DESIGN.md) · [Current schema](../src/core/sql/schema.sql)

The ledger design was approved on 2026-12-17. Change the schema only through numbered, tested migrations. The schema snapshot describes current storage. Decisions below also cover future work on undo, account editing, feeds and lots.

## Principles

- **It works like Quicken.** Every transaction belongs to one account. Its split lines each carry a category, a transfer to another account, or neither. Categories are a list, not accounts; there are no debits or credits anywhere. This is single entry with linked transfers.
- **Nothing that can be computed is stored.** Transaction totals, account balances and holdings are all computed. Lots are the exception: which shares a sale used is a choice, and shares moved in keep an original date and cost that no transaction shows, so Phase 6 will store lots (decision 4). Computing them is fast enough (see the [speed table](DESIGN.md#speed)), and stored totals are a common source of wrong balances.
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
| `split` | Transaction, order, category *or* transfer partner, memo, amount in cents | Not both a category and a transfer. A transfer's partner line is in a different transaction, points back, and has the opposite amount. The dates may differ |
| `split_tag` | Split line, tag | Each pair once |
| `invest` | For investment transactions: action, security, quantity, price, commission, split ratio | Action from the list; quantity and security present when the action needs them (see below); a ratio only on a stock split. The list of actions can't be changed except by a migration, because every transaction's rules depend on it |
| `security` | Name, symbol, kind, goal, cash-equivalent flag | Symbol unique when present |
| `price` | Security, date, price, source (entered by hand, imported or downloaded) | One price per security per day. Prices entered or corrected by hand, and every deleted price, are in the edit history |
| `reconciliation` | Account, statement date, statement ending balance, completion time | The newest completed statement must equal the sum of reconciled non-void cash transactions; see decision 5 |
| `memorized_payee`, `memorized_line`, `memorized_line_tag` | For autofill: a payee and its memo; its usual lines, each with a category *or* transfer account and a memo; each line's tags. No amounts, since a payee's amount differs from one time to the next | Payee unique. Lines link to categories, accounts and tags by id, like a transaction's, so a rename carries through and deleting one in use is refused |
| `import_file`, `source_line` | Each import: file name, SHA-256 and time; each record's original text and line number. Permanent (see below) | Same file can't be imported twice by accident |
| `review` | Import exceptions and informational notices: kind, transaction, line and the line's state when listed, detail, resolved flag | Only an open item corresponding to a rule violation excuses it. For a rule about one line (a transfer), it names the line and excuses it only while the line's account and amount are unchanged, so a new problem in the same transaction is still refused |
| `feed_item`, `feed_match` | Phase 4: raw bank-feed data, untouched, and its link to your transaction | One row per local account, provider and provider transaction ID; each item matches at most one transaction. Migration 10 records the external account ID on new items. Older rows keep NULL |
| `feed_conflict` | Distinct incoming versions of an existing item, including source account ID, raw transaction, arrival time and a per-version resolved marker (migration 14) | Changes to amount, date, description or known source account appear for review. Identical retries add nothing. The original stays intact |
| `feed_link` | Which Hasten account a provider's account feeds, and the start date before which items are skipped | Migration 7; migration 17 retains replaced provider IDs for scoped pending-item moves. Key: provider and the provider's account ID; an account takes one feed account per provider; real start date. In the edit history |
| `feed_match_state` | Migration 9 stores the previous cleared status and whether Accept created the transaction | One row per new match. Deleted with the match and logged for undo |
| `feed_ignore` | Feed items the person ignored (the item stays, so the next download doesn't return it as new) | Migration 7. One row per item; goes with the item. In the edit history |
| `rename_rule` | Bank description pattern (exact or start), the payee to use, optional category | Migration 7. Pattern unique ignoring case per match kind; pattern and payee not empty. In the edit history |
| `undo_state` | Each action in the edit history that is undone (can be redone) or abandoned (undone, then followed by a new change) | Migration 5. Not itself logged |
| `outside_delete` | Each row of a logged table a bulk write (an import, a download) deleted, and when | Migration 6. Written by triggers; not itself logged |
| `ledger_identity` | One random identity per ledger, made when the ledger is created or upgraded (migration 4); a copy of the file keeps it | One row. Tells a ledger's daily backups from another ledger's with the same name, such as one created in its place |
| `change_log` | Every insert, update and delete of what you enter (accounts, categories, tags, transactions, lines, tag assignments, investment details, securities, memorized payees with their lines and tags, reconciliations), as before-and-after JSON, grouped by user action | Written by triggers, so no edit is missed. Since migration 2 it also logs review items, confirmed bank matches, each transaction's link to its import record and every deleted price, so undoing a deletion brings back what was deleted with it. Not logged: imports (bulk writes), bank-feed items, import records, and prices added or corrected automatically |
| `txn_search` | Full-text index of payees and memos (SQLite FTS5) | Kept in step by triggers; rebuilt once after a bulk write |

**Import records are permanent** (approved 2026-12-17, to revisit if the size ever matters). `import_file` and `source_line` stay after the import, so a question about any old transaction can be answered from its original text years later, even if the QIF file is gone. Bank-file imports (OFX, QFX, CSV), planned for after cutover, will use the same two tables. The cost is at most the size of the imported files, about 13 MB for the reference export. A later "forget import sources" command can remove the text if that ever matters.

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

**Lot storage** is planned for [Phase 6](INVESTMENTS.md#lots-and-cost-basis). **Cash-sweep funds** have the cash-equivalent flag, so their income counts as cash and they need no purchase.

## How the rules are enforced

SQLite can check one row at a time (constraints and triggers), but it can't check a rule across several rows at commit time. A transfer needs that, because its two sides are written one after the other. The design uses three layers:

1. **Row rules as constraints and triggers:** types, allowed values, real dates, foreign keys, "not both a category and a transfer", category trees without cycles, and the fixed list of investment actions. Reconciled lines are *not* locked here: decision 5 allows editing them after a warning, which the register (phase 3) gives, and the reconciliation check (phase 4) shows which statement no longer adds up.
2. **Cross-row rules as one view, `violations`.** Each row of the view is one broken rule: a transfer whose partner doesn't point back or doesn't have the opposite amount, a transaction with no lines, an investment event missing its quantity. Statement discrepancies are reported separately by the validator so edits to reconciled transactions remain allowed.
3. **One write path.** All changes go through the core library's write function. It runs the change inside a transaction, checks `violations` for the rows it touched, and rolls everything back if anything is listed. The validator and the daily health check read the same view.

   "The rows it touched" are noted by temporary triggers (`connection.sql`), so every table a rule reads needs one: transactions, lines and investment details (insert, update and delete), review items, and an account's kind, which decides a rule for all its transactions. A table a rule reads but ordinary writes must not change, the list of investment actions, refuses changes instead. The ledger tests check after every accepted change that the whole file, not only the touched rows, has no violation.

   A **bulk write**, such as an import, skips the edit history and the search index's row-by-row updates, then rebuilds the index once. It turns both off and back on inside its own transaction, so a failure or a crash can't leave them off.

This means a bug in the interface can't save a bad transaction. A different program writing to the file directly (such as an SQLite browser) could; the daily check would then report it. The alternative is to route every write through `INSTEAD OF` triggers on views that take a whole change as JSON, so even outside programs are refused. That is stricter, but it is much more SQL and is harder to change. **Approved:** the view plus the single write path. Phase 1 tests prove it by trying to save unbalanced, orphaned and half-finished changes.

## Schema files and upgrades

The schema lives in plain SQL files, not in C++:

- `src/core/sql/migrations/0001-initial.sql`, `0002-….sql` and so on. A new file runs every migration from the first; an older file runs the ones it is missing, after a backup is saved beside it. `PRAGMA user_version` records how many have run. A released migration never changes.
- `src/core/sql/connection.sql`: temporary triggers that every connection sets up for the write path. Not part of the saved file.
- `src/core/sql/schema.sql`: the resulting schema, for reading and review. It is generated, and a test fails when it no longer matches the migrations.

The build turns the SQL files into data inside the program (`cmake/embed_sql.cmake`), and checks that migrations are numbered from 0001 with none missing.

Migration 1 was changed in place until the design was approved on 2026-12-17, while no file outside testing used it. It is now frozen.

**Telling Hasten files apart.** Migration 2 sets SQLite's `application_id` to `Hstn` (0x4873746e). A version 1 file, from before the mark, is recognized by its tables and views. Any other SQLite file, an empty file or one from a newer Hasten is refused before anything in it changes, even the journal mode.

**Migration 3** adds a reconciliation's completion time to its edit history, so undoing a deleted reconciliation restores the original time. History written before the upgrade keeps its rows as they were.

**Migration 4** assigns a random ledger identity. Daily backups inherit that identity. Hasten counts and rotates copies only when the identity matches and is nonempty.

**Migration 5** adds `undo_state`: which actions in the edit history are undone, so undo and redo carry on after the program closes. An undone action can be redone until a new change is logged; it is then abandoned, its changes stay taken back, and undo passes over it. The table isn't in the edit history itself.

**Migration 6** adds `outside_delete`: the rows a bulk write deleted, outside the edit history, and the write that did it. A row put back with the same ID may look just like the one an action changed and still be another, as a transaction with other lines; undo and redo of an older action are refused for it, until a replay of the history itself puts the row back. Rows are recorded by their whole primary key, so a price or a tag on a line is told from another on the same security or line. A bulk write is told from a replay by having indexing off too. Each connection turns on `recursive_triggers`, so a row an `INSERT OR REPLACE` removes is recorded (and logged) as deleted too.

An early development build of version 6 kept each row by one key column (`row_id`). Opening such a ledger backs it up, as an upgrade does, and converts the table in place, keeping its records; one of a price or a tag, whose second key column is lost, covers every row with the first (`[9,"*"]`), so undo stays refused for them all.

**Migrations 7–10** implement [feed storage and matching](#phase-4-linking-feed-accounts-and-handling-downloads). The QIF pairing change needs no schema upgrade. It runs when creating a ledger from an export.

### Opening files safely

- **Checking** (`validate`, `report`) opens the file read-only and reads one consistent snapshot. It never upgrades, so a version 1 file can be checked as it is.
- **Editing** saves a separate `<ledger>.before-upgrade-<version>` snapshot with `VACUUM INTO` before migrating an older ledger. If the name is taken, the new snapshot gets a distinct suffix. Upgrade snapshots remain outside daily rotation.
- **Importing** builds the new file in a hidden folder beside the destination and moves it into place only when complete and closed, without replacing an existing file. A refused or failed import leaves nothing behind. Moving it into place uses a hard link, so the destination's disk must support them (most do; some USB sticks and network drives don't).
- **A report** is written to a temporary file and replaces the old one only when complete. It refuses to write over any of its inputs or the database's SQLite companion files (`-wal`, `-shm`, `-journal`), including through links.

**To change the schema:** add the next numbered migration file, run `tools/dev/run build/debug/tests/schema_test src/core/sql/schema.sql --update`, and commit both. The diff of `schema.sql` shows exactly what changed.

## The eight decisions from the plan

| # | Decision | Approved behavior |
| --- | --- | --- |
| 1 | Bookkeeping model | Like Quicken, single entry with linked transfers |
| 2 | Where totals live | Compute totals from split lines. Void entries retain their amounts and contribute zero to balances and holdings. See [speed measurements and budgets](DESIGN.md#speed) before considering stored summaries. |
| 3 | Transfers inside splits | A split line can be a transfer, and every transfer line has its own partner line on the other side, paired one to one. Unlike Quicken, lines are never combined: a paycheck sending an employee contribution and an employer match to a 401(k) gives the 401(k) one transaction with two lines. The importer splits Quicken's combined lines to match |
| 4 | Investments | Use an ordinary transaction plus an `invest` row. Store shares and prices in millionths. The [Phase 6 lot design](INVESTMENTS.md#lots-and-cost-basis) adds explicit acquisitions and sale allocations. |
| 5 | Editing reconciled transactions | Step 7 of Phase 3b adds a warning before editing. The edit is logged. Phase 4 identifies statements that no longer balance (see below). |
| 6 | Bank-feed matching | Raw items kept untouched in `feed_item`, unique by local account, provider and provider transaction ID. A match links an item to a transaction. Decision 10 describes when a blank amount can be filled. A fixed cleanup (phase 4) first takes off processor prefixes, reference codes and trailing number noise (the city and state stay); renaming rules then turn the cleaned description into the payee shown in the register, matching it exactly or by its start, and can set the category; the raw description stays in `feed_item`. Renaming a downloaded payee creates its rule at once, without a confirmation; rules are listed and can be edited or removed. A pairing inferred in the current run can rank candidates but cannot create a permanent rule or justify Accept All |
| 7 | History and undo | Triggers write every change to what you enter to `change_log`, grouped by user action; undo replays a group backwards, newest change first, and redo forwards, each as one checked write that isn't logged again (`core::undo`, `core::redo`), so a line and its tag assignments, both sides of a transfer, review items and bank matches go together. Each change is checked against the row first and writes only the columns it changed: a row changed since outside the history (an import, a download), gone, or replaced by another under the same ID (every other column must be as logged, but a transaction's cleared status), refuses the whole replay, which keeps its place. So does a deletion that would cascade to a row added since, such as a bank match or a tag, and any change to a row a bulk write deleted after the action (migration 6). A change the schema refuses at its turn, such as a subcategory's kind before its parent's, waits for the rest of the group. A new change abandons what was undone. A tag assignment's log row names the line in `row_id` and both keys in its JSON. Kept forever, so undo and redo go back without limit, in order, and survive closing the app. Undoing one old change while keeping later ones is left for later: it is safe only when nothing later touched the same rows |
| 8 | Upgrades | `PRAGMA user_version` holds the schema number. Numbered upgrade scripts run in order, after an automatic backup with `VACUUM INTO` |

**Decision 5 — Statement reconciliation.** The opening balance is the sum of all reconciled, non-void transaction cash lines, including QIF-imported reconciled transactions. There is no link from a transaction to a particular statement. The newest reconciliation is the last completed (completion time, then ID); its ending balance must equal the reconciled balance. A difference warns in the account bar and register, lists subsequent changes to reconciled transactions in Account Details from the change log, and fails the validator's rules check. Accounts reconciled only in Quicken have no statement to check.

The statement's candidates are non-void transactions that have not been reconciled; cleared candidates start checked. Later-dated transactions can be checked too. Cancel makes no write. Finish Later marks checked transactions cleared. Finish requires zero difference, marks checked transactions reconciled and records a statement in one undoable write. Finish with adjustment explicitly confirms the difference and adds an uncategorized, reconciled Balance Adjustment dated the statement date in the same write. Reconciliation never changes the other side of a transfer.

## Phase 4: linking feed accounts and handling downloads

**Approved** (decisions 9 and 10), with the candidate rules in decision 10 added. Migrations 7–10 cover account links and rules (7), connections and sync (8), match state (9), and source account IDs and conflicting versions (10). Decision 6 is unchanged: downloaded items stay as received.

**9. Linking a feed account to a Hasten account.** A `feed_link` row says which Hasten account a provider's account feeds:

| Column | Meaning |
| --- | --- |
| `provider`, `external_account_id` | The provider's own account ID, such as SimpleFIN's. Together they are the key: a feed account feeds at most one Hasten account |
| `account_id` | The Hasten account. Unique with `provider`: an account takes at most one feed account from each provider |
| `start_date` | Items posted before it are skipped. A new link defaults to the later of provider reach and the day after its newest reconciled point |

- **Connections.** The `provider` value in `feed_item`, `feed_link`, `feed_account_ignore`, `feed_balance` and `feed_sync` is a connection ID, made when a connection is claimed ("simplefin:" and a random part), never derived from the access URL. Connections are rows of `feed_connection` (`id`, `kind`, `credential_name`, `created`; migration 8), in the edit history like links, because the app's settings hold only preferences, never data; the feed tables can't reference it (migration 7's can't be rebuilt), so storing a download or a link refuses an unknown ID. Migration 12 adds a user-editable connection `name` to this same history. Migration 15 makes names unique after trimming spaces and ignoring case; old duplicates are numbered oldest first, and new connections take the first free name in the `SimpleFIN`, `SimpleFIN 2`, … sequence. Undoing a rename is refused if another connection has since taken its old name. `credential_name` is the OS credential store target. Each new connection uses `Hasten/SimpleFIN/<connection id>` across all ledgers. Existing connections keep their stored target, including the trial’s `Hasten/SimpleFIN`. Migration 12 also adds operational snapshots of feed account names/balances and a safe failure category per connection; migration 16 records the generation and completeness of the latest successful account-list response. A link is marked stale only after a complete, non-empty list omits its ID; failed, incomplete and empty responses never mark links stale. Complete account lists prune snapshots for accounts that are neither linked nor ignored; links and ignore decisions are retained. These tables are not edit history and contain neither credential material nor provider URLs. Links are therefore per connection: two connections whose accounts reuse an external ID stay apart, and replacing a token keeps the connection ID and its links.
- **Choosing.** See [Connections and bank accounts](SHELL.md#connections-and-bank-accounts). An ignored account is remembered in `feed_account_ignore` (`provider`, `external_account_id`, together the key), so it isn't new again. "Show ignored" lists them too, so one can be linked later; linking it removes its ignore in the same undoable change. Nothing is linked without your choice, however strong the evidence. The pane infers bank, credit-card or investment kind from the feed name and never suggests a different known kind. Within investments it also filters known-mismatched HSA, IRA, 401(k) and 403(b) subtypes. Among compatible accounts, evidence is ranked in this order:
  - **Last four digits:** SimpleFIN has no account-number field, so they come from the feed account's name, and agree if they appear in the Hasten account's name or description. A unique suffix match can stand on its own.
  - **Name words:** compare useful words in the two names, ignoring generic words and account numbers. Small spelling differences within a word can still match. An exact, distinctive same-kind name can stand on its own; partial name matches need supporting evidence.
  - **Recent transactions and balance:** count nearby equal amounts and compare balances on the provider's balance date. These support a name match but never suggest an account by themselves. Institution words can also support a name match.
  - **Ambiguity and elimination:** when equally good accounts remain, show "Decide later" and the evidence. Assign clearer one-to-one matches first, then reconsider unresolved rows against the accounts still available; elimination can distinguish candidates that already meet the suggestion threshold, but cannot make weak amount, balance or institution evidence sufficient. Unknown kinds require a suffix match. No Hasten account is suggested for two feed accounts, and suggestions are never preselected or saved without the person's choice.
- **Unlinked accounts.** Hasten stores bank items only for linked accounts. Linking can save items from the current download. A new link starts at the later of the provider's reach (90 days for SimpleFIN) and the day after the newest reconciled statement date, or, if there is no statement, the newest reconciled non-void transaction on or before today. Future, uncleared and cleared entries do not move the cutoff, so overlapping items remain available for matching. Items before an existing link's start date are reported with their count and earliest date; the link can be moved back within the provider's reach to recover them. SimpleFIN requests are limited to 45 days each.
- **Changing links** ([#11](https://github.com/lymanepp/hasten-finance/issues/11), [#16](https://github.com/lymanepp/hasten-finance/issues/16), [#10](https://github.com/lymanepp/hasten-finance/issues/10)). A person can move or remove an existing link after reviewing its effect. Stored items follow the new link, including when an unlinked ID is later linked elsewhere; matched items and their transactions stay together, and ignored items remain ignored while following the link. Closed accounts and accounts used by another connection are valid repair destinations; one provider connection still cannot feed two links into the same Hasten account. Moving a link with unresolved conflicts is refused. If a provider replaces an account ID, the pane offers a replacement only for explicit review; it never changes a link automatically. Migration 13 records the original account for pending rows so relinking, undo and redo restore them correctly. Migration 17 limits moves to the changed link's current and replaced provider IDs, so unrelated accounts from the same provider stay put; replaced IDs remain in the logged `feed_link` row so later moves and undo/redo retain the full chain. Origin rows persist through Accept and Ignore so undoing those actions and then the move restores the original account; unlink removes them. The unlink trigger checks `session_state.logging=0` to distinguish undo/redo from an ordinary unlink; changes to undo application must preserve and rerun the link-maintenance undo tests. Older downloaded IDs remain part of the current provider/account inbox and matching history.
- Changes to links and ignores are logged for undo. Undoing a link that created an account removes the link. If downloads exist, Hasten keeps the account and its downloaded items and tells you why. Redo restores the link even after a restart.
- **SimpleFIN validation.** A response must contain an accounts array, which may be empty. A pending flag must be a JSON boolean. Malformed responses leave `feed_sync` unchanged. Skip accounts with an explicit currency other than USD, including URL currencies, and name them in a notice. An omitted currency defaults to USD.

**10. Entering, matching and ignoring downloads.** A Downloaded panel under each register lists the account's items that are neither matched nor ignored, with the date, the bank's description, the amount, and a suggestion from the matcher. It can be sorted and filtered; selection is retained by download ID when it refreshes. Status is written as text, and the unresolved count excludes ignored items. The vertical splitter keeps the register and the Downloaded Transactions table independently usable. Ctrl+Enter accepts, Ctrl+M matches, Ctrl+I ignores or restores, Ctrl+Shift+A accepts all eligible rows, and Alt+R opens conflict review. Finish Later hides the panel without changing its rows; View → Downloaded reopens it, including when only ignored rows remain.

- **Accept** opens an editor for date, payee, amount and memo. Enter confirms. The transaction and `feed_match` are then written as one undoable change; the category comes from the rule or, if absent, the first memorized line. Focus advances to the next unresolved download. Transfers remain paired. Accept All previews the eligible count and accepts clear matches and transfers in one undoable change; ambiguous and review rows are excluded.
- **Possible duplicate** identifies an existing matched entry with the same amount and a bank date within three days when there are no candidates. Accept asks before adding a second entry. A conflicting retry of the same ID appears separately for review and preserves the original.
- **Conflicting versions** (`feed_conflict`, migration 10) are compared against the effective values in `effective_feed_item`: the user's override in `feed_item_review` when present, otherwise the original `feed_item`. The conflict insert stays insert-or-ignore on its unique version key. **Keep current** marks each displayed version resolved without deleting it, so the same provider retry stays quiet. **Use latest** chooses the greatest `received`, breaking ties by greatest version ID; it overrides only posted date, amount and description, leaves the source account ID unchanged, and resolves the displayed versions. A later Use latest replaces the existing override as a logged update. Both choices are one undo step, and their actions reject a stale set of displayed version IDs so newly arrived versions must be reviewed.
- If a conflicting item is matched, Use latest warns, keeps the ledger transaction unchanged, releases the match and restores its prior cleared state so the updated download can be reviewed again. It refuses to change an item matched to a reconciled transaction. The transaction amount may therefore differ from the updated download after the match is released.
- **Match** links the item to a transaction you entered, through `feed_match`. A match never changes what you typed, with one exception: a transaction entered without an amount takes the item's. Candidates come from the matcher; you can choose a different one, but only among them (below).
- **Ignore** hides the item. A `feed_ignore` row (the item's ID) records it, and the item itself stays, so the next download doesn't bring it back as new. Show Ignored lists them to restore.
- **Transfers between downloads.** Use only pending, conflict-free downloads from distinct currently linked accounts that have no transaction candidate or duplicate warning. Exclude a matching reconciled transfer line within five days. Opposite nonzero amounts within five calendar days must have exactly one possible partner each across the ledger. The [shared pairing code](../src/core/transfer_pairing.cpp) also handles [QIF transfers](#pairing-qif-transfers). Ambiguity on either side leaves all affected items for review.
- **Accepting a transfer** creates two cleared transactions with reciprocal split partners and separate matches in one edit. Each keeps its posted date and amount. Its payee comes from its own renaming rule or the opposite account name. Rejecting the suggestion records a resolved `not_transfer` review for each item, with its ID in `state`, so both proceed independently.
- **Accept All** takes unambiguous transfers and transaction suggestions with at least 75% confidence. Anything below it waits for you, never accepted silently.
- **Unmatch**, from a register transaction, returns its item to the panel. The transaction keeps its current amount and gets its former cleared status back. Older links without a saved status keep the current status. Reconciled matches are protected during direct edits, undo and redo. Voiding, deleting or changing the total of a transaction releases the download. Unlinking an account stops future downloads and leaves earlier inbox items available.
- Accepting or matching marks the transaction cleared, as in Quicken. The register marks transactions linked to a download.
- Every action is one undoable step in `change_log`.

**Candidates.** Matching hides every transaction that can't be the item, or obviously isn't, rather than ranking it low. A transaction is offered only when all of these hold:

- It is in the item's account, not void, not reconciled, and not already matched to another item.
- Its amount equals the item's, or it has none yet (entered with a zero amount).
- Its date is within the window for that payee and account. The window comes from the [matching rules](#matching-downloads-to-your-entries): the payee's usual delay between your date and the bank's, and its direction, once there is history. Without payee history, the account window runs from 30 days before the item's posted date through 7 days after. Only after at least five confirmed matches in that account can its observed delays plus a margin narrow the account window.

Rank candidates by date relative to the expected delay and by payee agreement. Only a renaming rule or an unambiguous prior confirmed description-to-payee link can support high confidence. A blank description or a first-time guess stays for review. Without candidates, Match is unavailable. Correct a mistyped amount in the register before trying again.

### Download cleanup and renaming

From the review of Quicken's preferences, fixed behavior with no setting:

- **Description cleanup.** Before anything else uses a bank description, a fixed cleanup takes off what never names the payee, so one payee isn't dozens of near-identical names. In order:
  1. A payment processor's prefix: `PAYPAL *`, `PP*`, `SQ *`, `TST*` and the like, from a list kept in the code. Bank wording such as `DEBIT CARD PURCHASE` goes the same way.
  2. Reference codes after `*`: a run of mixed letters and digits, such as `*4K7Q2X9M3`, that changes with every purchase.
  3. Trailing noise that is plainly not a name: phone numbers, authorization and card or virtual-account numbers, date stamps and markers such as `(Cash)`.

  For example, "PP*CORNER CAFE*X7Q2 SPRINGFIELD IL" becomes "CORNER CAFE SPRINGFIELD IL" before capitalization. The city and state stay: nothing marks where a merchant's name ends and its city begins, and a renaming rule matching the name's start covers them.

  What's left is what the renaming rules and the matcher see, and what a new payee is named. Nothing is taken that would leave the name empty: then the description is used as it is. The bank's text stays untouched in `feed_item`, and the Downloaded panel shows it on hover. Tests use made-up descriptions in the same shapes, never real ones.
- ALL-CAPS bank descriptions get a capital first letter only, after cleanup and before renaming rules apply.
- Renaming a downloaded payee creates its rule at once; rules are listed and can be edited or removed (decision 6). A rule matches the cleaned name exactly or by its start, so one rule can cover a merchant's several forms (for example, "Shopmart.com" and "Shopmart mktpl" both to Shopmart).

Import only posted transactions, and never show pending ones. SimpleFIN returns pending items only when asked, and doesn't promise that one keeps its ID when it posts, so a pending item could vanish or reappear under another ID, with a different amount, without any trail.

### Matching downloads to your entries

Matching can't rely on the amount and a fixed date window. In a test against 20 months of a real checking account's bank history, more than half of the bank's rows shared their amount with another row, because recurring bills repeat. Matching on the amount and nearest date paired many bills with the wrong month. Each payee also has its own delay: direct debits post the same day, mailed bill payments clear 6 to 24 days after the date entered, and some payers take longer still. The matcher works like this:

1. **Learn payee names.** A unique candidate can help rank the current batch. Only a renaming rule or an unambiguous link from previously confirmed matches counts toward high confidence. Refreshing the panel does not turn a guess into a rule.
2. **Learn each payee's delay.** Record the usual gap between your date and the bank's date for each payee, and its direction. The match window for a payee follows its history, not a fixed limit. Without payee history the account window starts at 30 days before through 7 days after posting. It can narrow after five confirmed matches in that account.
3. **Assign as a whole.** Among entries with the same amount, choose the set of pairs with the lowest total cost, rather than taking the nearest match one row at a time. The cost combines the date gap measured against the payee's usual delay, whether the payee names agree, and whether the gap runs in the expected direction.
4. **Check against the balance.** For each linked account and stored bank balance date, report the bank balance, the sum of all non-void entries through that date, the cleared balance, and the uncleared entries. Entries dated within five days on either side of the bank date can explain timing differences when their matching download is dated on the other side. If the full register balance agrees, say so and show uncleared entries as information; if timing differences account for the gap, say that; otherwise report the register-to-bank difference. Details also show pending downloads and cleared entries without a matched download in the linked feed window (from the link start date through the balance date). This check is informational and creates no adjustment or status change.
5. **Ask when unsure.** A match below the confidence threshold goes on a review list with its candidates, and is never accepted silently.

In the earlier research test, these rules raised payee agreement to 590 of 596 matches. The only rows left over were genuine errors.

The [matcher](../src/core/matcher.cpp) leaves interchangeable candidates for review, skips repeated confidence calculations above 50 competing items and uses a review-only greedy assignment above 150 items or candidates.

## Account details

**11. Account details. Approved.** The account Details window (right-click an account, Details…) shows what the ledger already holds: name, type, description, status, balance, transactions and the last reconciliation. It is read-only until account editing (phase 3b). Only fields in actual use are added: these columns, added to `account` by one migration, all optional:

| Column | Meaning |
| --- | --- |
| `institution` | The bank or brokerage's name. Once the account is linked to a feed (decision 9), it comes from the feed and is shown read-only; typed only for unlinked accounts |
| `account_number` | Shown masked except the last four digits, with a button to reveal. Its last four help link feed accounts (decision 9) |
| `website` | The institution's site for this account, opened by a Go button beside it |
| `notes` | Free text |
| `separate` | 0 or 1. The account is kept out of net worth, reports and other totals: a parent's account or a small business in the same file |
| `hide_in_lists` | 0 or 1. Left out of the account lists offered while entering transactions, such as transfer targets. Existing transfers to it still show |
| `hide_in_bar` | 0 or 1. Left out of the account bar, for accounts never opened directly, such as escrow. Still reachable by following a transfer |

The account's type stays the existing `kind` and tax treatment, which already decide the account bar groups. Changes are logged and undoable like any other edit.

Hasten replaces the uses of Quicken that matter here, not all of Quicken. Its other account details (finer account types, routing number, interest rate, credit limit, opening date, customer ID, contacts, extra web pages, account intent and balance alerts) are left out until a real use calls for one.

## Importing QIF

The reference export spans more than 30 years, about 62,000 transactions and 140,000 prices. Preserve fractional quotes such as `20 1/4`, blank prices and space-padded dates with an apostrophe for years from 2000. Flag ambiguous transfers, incomplete share additions and possible duplicates for review.

What the reference export contains, and how each part maps:

| QIF | Becomes |
| --- | --- |
| `!Account` (types `Bank`, `CCard`, `Cash`, `Oth A`, `Oth L`, `Invst`, `Port`, `401(k)/403(b)`) | `account`, with the kind mapped; every investment type becomes `investment`. The explicit `401(k)/403(b)` type is imported as `tax_deferred`. Other types default to `taxable` |
| `!Type:Cat` | `category`; `Parent:Child` names become the tree |
| `!Type:Tag` | `tag`. `Category/Tag` in transactions gives the line's tag |
| `!Type:Bank`, `CCard`, `Oth A`, `Oth L` records | `txn` and `split`. `S`, `E` and `$` lines are split lines; otherwise `L` and `T` make one line |
| `!Type:Invst` records | `txn`, `split` and `invest`, per the action table |
| `!Type:Security`, `!Type:Prices` | `security`, `price` |
| `!Type:Memorized` | `memorized_payee` and its lines, linked by id; amounts dropped. A category, account or tag that no longer exists is left empty and listed in `review` |

**Reading the text:** the file is Windows-1252 with CRLF line ends. Dates like `1/ 5'04` (apostrophe means 2000 or later) and `1/5/99`. Amounts with thousands commas. Prices as decimals, fractions such as `20 1/4`, or blank (skipped, and counted). Cleared `*` or `c` means cleared, `X` or `R` reconciled.

### Pairing QIF transfers

A transfer between two accounts has a line in each account. Each line keeps its original date, payee and cleared or reconciled status. Transfers within one account, including opening balances and investment cash movements, need no partner.

1. **Exact dates first.** Match reciprocal accounts and opposite amounts on the same date. Prefer the same payee, then the first candidate in file order. Try exact-date combined lines before considering other dates.
2. **Up to 10 calendar days apart.** Group the remaining lines by account pair and signed amount. Sort each side by date, keeping file order within a date. Choose the largest set of pairs that preserves this order, then minimize the sum of the gaps. This keeps a weekly payment from slipping into the following week when it posts four days late. Different payees are allowed.
3. **Ambiguity.** Leave ties for review. Also drop a proposed pair if either side has a closer unpaired alternative. Repeat until dropping a pair frees no further competing candidates.
4. **Combined lines.** A paycheck may send several contributions to one retirement account that records a single receipt. Split a unique combined line into matching pieces, preserving the total, memo and tags. In the final 10-day pass, require a single fitting receipt and a single group claiming it.

Each different-date pair gets an informational `transfer_date_differs` item with both accounts, dates, line numbers and gap. A split receipt gets one item per pair. Each `unpaired_transfer` item explains the ambiguity or missing partner. It gives the nearest opposite amount's date and gap if outside the window, otherwise the nearest return transfer's date and amount or a statement that no transfer back exists. A destination missing from the export gets an `unknown_account` item.

### Investment conversion

**Investment rules learned from the reference export,** each confirmed against Quicken's own balances:

- `Exercise` brings cash in (the `Buy` that follows spends it).
- A negative share quantity keeps its sign: a `ShrsOut` of -10 adds 10 shares.
- `StkSplit` writes the ratio times ten: a 2-for-1 split is `20`.
- A holding that ends below zero, such as shares removed from a cash-sweep fund that only ever paid dividends, is worth nothing in Quicken's balances. Each is listed in `review`.
- Market value adds the holdings' exact values and rounds the total to the cent once.
- A security with no symbol has no price lines in the QIF, so its value uses its latest transaction price, which can be out of date.
- Two securities can share a symbol. The schema keeps symbols unique, so the second keeps none, but both get the prices written under that symbol.

### Import review

The review list covers transfer date differences, unpaired transfers, shares added without a quantity or cost, negative share quantities and holdings, possible duplicates, balance adjustments, blank prices, shared symbols, repeated memorized payees, and anything the importer can't read.

- **Possible duplicates** are transactions in one account with the same date, payee and amount that nothing else tells apart: the same check number, memo and lines, no transfer partner of their own, and not every copy reconciled. In the reference export 256 groups share date, payee and amount, but 255 were reconciled against statements in full, so they are genuine (several airline tickets, two purchases at one shop); one is listed.
- **Balance adjustments** are amounts that force a balance: Quicken's "Balance Adjustment", "Update Cash Balance", or a transfer of an account to itself other than its opening balance. Outside asset accounts each is listed; in asset accounts they are value estimates, such as a home's, and are grouped by account for a check that each account is one where estimates belong.

**Running it:** `hasten-tool import <file.qif> <new.hasten>` imports into a new file in one bulk change through the write path and prints counts only. The reference export (62,459 transactions, 140,482 prices) imports in about 7 seconds into a 29 MB file, on a machine busy with other work.

## The validator

The desktop import dialog runs the checks on a closed, staged database reopened for inspection. It requires the first three checks to pass before saving. It runs the last two when the user selects the corresponding reports and shows any differences before publication. The command-line validator uses the same checks.

1. **It's the same file:** the QIF's SHA-256 equals the one recorded at import. A different export is reported as such, and the other checks still run, so two exports can be compared on purpose.
2. **Every record is accounted for:** each QIF transaction, price and security was imported or is on the review list. Each transaction appears exactly once, with the same account, date, payee, memo, number, cleared status and void flag, and for investments the same action, security, shares, price, commission and split ratio. Its lines (amounts, categories, transfer accounts and partners, memos and tags, in order) must equal those of a fresh import of the same file in memory. The fresh import catches a line moved between categories that keeps every total, but not a mistake the importer makes every time; the checks against Quicken's reports below do. Source line numbers and text must match the export. Check the latest price for each date on every security sharing a ticker. Unknown symbols must appear on the review list.
3. **The database's own rules hold:** `violations` is empty.
4. **Balances match Quicken:** account balances on a given date equal Quicken's Account Balances report, saved as CSV. Investment balances there are market value, so they also need the security prices on that date. Every account in the report must match to the cent, and every other account must be zero.
5. **Shares and cash match Quicken:** each investment account's share counts (to the 4 decimals Quicken shows) and cash equal the Portfolio Value report, saved as tab-separated text, and investment accounts not in it hold nothing. Older Quicken versions can keep an investment account's cash in a linked bank account and report that account's balance as the cash; QIF doesn't record the link, so a cash figure that equals exactly one other account's balance is accepted and listed. Prices that differ are listed but don't fail the check, since they come from Quicken's price history rather than the import.

Run it with `hasten-tool validate <file.qif> <file.hasten> --balances <report.csv> --portfolio <report.txt>`. It prints counts only; `--details` lists each failure or note by account and amount.

The validator counts all transfer pairs and pairs with different dates separately. Use `--details` for the transfer notes, or generate a local HTML report with `hasten-tool report <file.hasten> --qif <file.qif> -o <review.html>`. Both outputs contain financial details. Use a freshly imported ledger for comparison because the record check replays the current pairing rules.

**Reference results before the 10-day pairing change.** Checks 1, 2, 3 and 5 passed on the earlier import. Every record is accounted for, no rule is broken, and all 6 holdings, 12 cash balances and 21 empty investment accounts match. For check 4, 121 of 122 accounts match to the cent. The remaining account holds a security with no symbol, so the QIF has no price lines for it and its latest price is from a February 2026 transaction; with the price the Portfolio Value report shows, it matches too.

## Renaming

Everything that has a name (accounts, categories, tags, securities) is referred to by id everywhere else, including memorized payees. Renaming changes one row; every transaction shows the new name at once, and the edit history keeps the old one for undo. Names must be unique ignoring case, among accounts, tags and securities, and among categories under the same parent, so renaming to a name already in use is refused. Moving a category is a change of its parent, with the cycle and income-or-expense rules above.

Two operations build on this ([#29](https://github.com/lymanepp/hasten-finance/issues/29), not built yet), each one undoable write:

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

# Application shell and account navigation

[Implementation plan](PLAN.md#phases) · [System design](DESIGN.md) · [Ledger rules](DATABASE.md)

The register supports keyboard navigation, inline edits, split lines, linked transfers, payee autofill, undo and redo, warnings before unusual changes, a date-format preference and column widths that follow display scaling. These features work offline.

## Workspace

The Accounts dock can be dragged, floated, hidden or placed on either side from View. Its layout persists between launches. Use the File menu for ledgers. Creating one is rare; switching between them is common. All accounts use a register for now. The account bar shows current total value including holdings. The register shows one row per transaction with a running cash balance, as in Quicken; a split transaction shows "--Split--" and its total. A void row retains its original amount and leaves the running balance unchanged. A dedicated investments view is planned later.

Use Ctrl+N for a new transaction. File → New creates a ledger and has no keyboard shortcut.

## Ledger files

The File menu holds:

- **New…**: a name and folder (`Documents/Hasten` by default), starting from an empty ledger or from Quicken data. A Quicken start imports a QIF export, checks it and, given Quicken's reports, compares balances and holdings, all before anything is saved. An existing file is never replaced.
- **Open…** (Ctrl+O) opens an existing ledger for editing and checks whether it needs a [daily backup](#register-editing-phase-3b).
- **Import…**: Bank-file import (OFX, QFX and CSV) is deferred until after cutover ([#32](https://github.com/lymanepp/hasten-finance/issues/32)). Converting from Quicken belongs to New.
- Online → **Download Now** (Ctrl+Shift+D) fetches every active connection in turn, stores the posted items and gives one status-bar summary; a failed connection does not stop the others. **Connections…** manages each connection and its accounts. Add takes a setup token and keeps the resulting credential in the system credential store, never the ledger. You can rename a connection, replace its token while keeping its links, download it individually, review linked/ignored/undecided accounts, or disconnect it. Disconnect removes its local credential and stops downloads, while keeping downloaded history, links and matches. It cannot be undone; reconnecting requires a new setup token. The confirmation explains that provider-side data remains until the connection is deleted on SimpleFIN's site and links to its privacy policy.
- **Background downloads…** in Connections: optional daily fetch, off by default. Windows registers a Task Scheduler job that runs only while the current user is logged on; Linux uses a systemd user timer and does not enable lingering. Fetching never writes to the ledger: it saves private response files beside the ledger for Hasten to import when opened. On opening a ledger, Hasten imports pending files and catches up connections whose last successful download is more than 24 hours old. The preference window shows the registered schedule and the time and result of the last background run. If the OS credential store is locked, the job logs that condition without saving a response; the next open or scheduled run retries.
- **Recent ledgers**: up to nine, newest first, numbered for Alt+F then a digit. Names show without ".hasten", with the folder added when two share a name (as much of it as tells them apart, such as `Old/Family`); the open ledger is ticked, and stays ticked when another fails to open; the full path is the tip. Choosing a missing one offers to remove it from the list.
- **Exit**: Ctrl+Q on Linux, Alt+F4 on Windows.

At launch the most recent ledger reopens, on the account last viewed in it. A file named on the command line opens instead. With neither, as on the first run, the sample accounts show.

When importing Quicken data, **File → New…** shows [transfer review notes](DATABASE.md#pairing-qif-transfers) with the validation results. Different dates are informational. Follow a linked transfer with **Go to Matching Transfer** even when the two sides have different dates.

## Account details

Right-click an account in the account bar, or press the Menu key on it, and choose **Details…**. The window shows the account's name, type, description and status, its balance today, how many transactions it has and their date range, and its last reconciliation. It is read-only for now; the details you'd enter, such as institution and account number, are in the [database design](DATABASE.md#account-details) (decision 11, approved).

## Statement reconciliation

Open **Account → Reconcile…** (Ctrl+R in both keyboard schemes), or choose Reconcile… from the account bar menu. Enter the statement date and ending balance; the opening balance is read-only. The suggested date is a month after the last completed statement, or today. If a bank balance exists on the statement date, **Use bank balance** offers it explicitly. The signed-amount list starts with cleared entries checked and groups later-dated entries under **After statement date**.

Use Tab and Shift+Tab between controls, arrows to move through the list and Space to toggle checks or activate a focused button. The cleared balance and difference update as checks change. **Edit in register** selects the transaction; Ctrl+R returns to the Reconcile window and refreshes the list and totals. An arriving download refreshes the bank balance offer. Finish is available at zero difference. Finish Later keeps checked items cleared, and Finish with adjustment asks before adding the difference as a Balance Adjustment. Escape or Cancel discards the checks. Each finish is one Undo or Redo. Reconciled register rows stay grey.

If the reconciled balance differs from the last completed statement, the account bar and register show the difference. Account Details lists changes to reconciled transactions since the statement. Its **Downloads** section says **Not linked** for an account without a feed link. Linked accounts show the connection and status, provider account name with all but its last four digits masked, link start date, and the connection's last successful download. If the provider account name isn't available yet, it says **Provider account (not yet downloaded)**. **Open in Connections…** opens that connection with the matching provider account selected; disconnected links remain visible with a **Disconnected** status.

## Connections and bank accounts

**New accounts.** The status bar reports accounts that are neither linked nor ignored. Review opens Connections with the list filtered to those accounts. The accounts pane groups feed accounts by institution and shows names, balances, suggestions and their evidence. Uncertain rows say **Decide later** with the reason. Suggestions are never preselected; each account can be linked to an existing Hasten account, linked to a new account, or ignored, and until you choose it stays new. Existing links and ignored accounts can also be reviewed there. Connection names are unique ignoring case and surrounding whitespace; a new connection uses the first available name from **SimpleFIN**, **SimpleFIN 2**, and so on. Renaming to another connection's name is refused. Undo also refuses to restore an old name that another connection has since taken. See [linking rules](DATABASE.md#phase-4-linking-feed-accounts-and-handling-downloads).

**Stale links.** After a successful complete account-list response omits a linked provider account, Hasten asks whether to review its link in Connections. It does not change the link on its own. The row is marked **no longer reported** and offers any supported replacement suggestion, moving the link to another Hasten account, or removing it. Choosing No leaves all links unchanged; incomplete, failed and empty responses do not prompt. Complete account lists also remove saved details for accounts that are no longer reported and have not been linked or ignored. Linked accounts and ignored-account decisions are retained.

Before the first complete account-list response for a connection, its undecided count is shown as **not downloaded yet**. A complete empty response establishes a known count of zero.

## Reviewing downloads

The **Downloaded** panel appears below the register when the account has pending items, ignored items or conflicting bank records. In both keyboard schemes, use **View → Downloaded** to focus the list. Move with the arrow keys, Tab or Shift+Tab between controls, and press Space to activate a button or toggle **Show Ignored**. Escape returns to the register. Hover over a downloaded name for the bank's original wording.

- **Accept** creates a cleared transaction. The suggestion shows the payee for a new entry or a possible match and its confidence.
- **Possible duplicate** shows the existing matched entry if there are no candidates and another download in this account has the same amount and a posting date within three days. Accept asks before adding another entry. Choose **No** to leave it pending. Accept All skips it.
- **Needs review** shows a changed version of a bank item alongside its original details. The original is preserved. These rows are read-only and excluded from Accept All.
- **Match…** opens the candidate list. Use the arrow keys and Enter to link the selected transaction. Escape cancels. An empty amount on a single ordinary line takes the downloaded amount.
- **Transfer to** or **Transfer from** shows the other account, posting date and description in both registers. **Accept** records both sides together. **Not a transfer** remembers that the downloads should be handled separately. Multiple possible transfers wait for individual review.
- **Accept All** includes [unambiguous transfer pairs](DATABASE.md#phase-4-linking-feed-accounts-and-handling-downloads) and high-confidence matches (at least 75%). Review the remaining items individually. The whole batch takes one Undo.
- **Ignore** hides the item. Toggle **Show Ignored** to select hidden items and **Restore** one.
- A down arrow in **Clr** marks a linked transaction. Use **Edit → Unmatch Download** to return the download to the list and keep the transaction. A reconciled match stays protected during undo and redo too.
- Recording a different total releases the match and returns the item to Downloaded. This also applies when editing the opposite side of a transfer. The previous cleared status is restored when recorded. Changing split lines while keeping the same total preserves the match.
- Undoing a link that created an account keeps the account if it has downloads. The status bar explains why. Redo restores the link.
- Changing an accepted payee teaches a rule when you record the row. **Edit → Renaming Rules…** lists them. Select a rule, then edit its match, payee or category and save, or choose **Remove**.

The register footer compares the latest stored bank balance with the full register balance on that date. It says **Matches the bank on [date]** when they agree, adding the count and total of entries not yet cleared as information. If five-day timing differences explain a gap, it says **Matches the bank on [date] after timing differences**. Otherwise it reports the register-to-bank difference. **Bank balance details** lists the bank, register, cleared and uncleared balances, the uncleared entries, timing differences, and likely causes (pending downloads and cleared transactions without a matched download in the feed window). The check never changes transactions or their cleared status.

## Moving between accounts

- Show a persistent account list beside the active register. Show the account name and balance using the shared balance calculation. Keep the active account highlighted even when focus moves into the register.
- Focus the list with Ctrl+A from the register. Arrow keys move through names, typing finds an account, Enter opens it and focuses its register, and Escape returns without changing accounts. Clicking an account opens it directly.
- Remember the selected transaction, split and scroll position per account. Back and Forward (Alt+Left and Alt+Right) restore specific visits, including the focused pane. Record completed jumps only. A new jump after Back clears Forward.
- Use stable ledger IDs for navigation. Sorting and renaming must preserve the target. If a saved target has disappeared, open the account and explain that the original selection is unavailable.

## Go to Matching Transfer

Expose the same command in the transaction menu, row context menu and keyboard map. Follow the selected split's partner to its transaction and owning account. Select and reveal the partner line, expanding splits as needed. Never infer a match from amount, date, payee or provider IDs.

If a row has one transfer, jump directly. With several, let the user choose a transfer line by keyboard, showing destination, amount and memo. Cancel leaves the original selection and history intact. On a specific split, follow only that line. Disable the command for ordinary entries. For an unresolved transfer, explain that the partner needs review and stay put.

Back must restore the original view even after several jumps. (If register filters are ever added, a filter that hides the target is lifted for the jump, visibly.) When editing arrives, resolve unsaved changes before leaving and allow cancellation.

## Split transactions

A split transaction is one register row, showing "--Split--" in the category column and the transaction's total, as in Quicken. **Split (Ctrl+S)**, the context menu or a double-click opens the Split window: each line's category or transfer account, memo and amount, and the total, on any transaction that isn't an investment action, including a new one in the blank row.

- **Amounts as in Quicken:** by the way the transaction goes. In a payment's split an expense is positive and a refund negative; in a deposit's, income is positive. Lines alternate in shade, as in the register.
- **Totals as in Quicken:** the split total, the transaction total and the remainder between them, as the lines are typed. The transaction total is the register's amount when the window opens, the amount being divided up; with none typed yet it follows the lines. **Adjust** makes it the split total. A remainder left at OK stays in the transaction on a line with no category, so the amount never changes unseen; one too large to keep as a line is refused, with the reason.
- **Editing:** the current field is open for typing, and the category field completes as the register's does, ":" included. Tab moves along a line and on to the next. Typing in the blank line at the bottom adds another; Ctrl+D deletes the current line.
- **OK and Cancel:** Enter or OK puts the lines in the register's row as unrecorded changes, shown as "--Split--" (or the one line's category) and the new total; Enter in the register records them with the rest of the transaction, and Escape there abandons it all. Escape or Cancel in the Split window leaves the row as it was. Go to Transfer is off once a line is changed, added or deleted, until OK or Cancel. While the row holds lines from the Split window, its category and amount change only there.
- **Transfers:** each line keeps its own transfer in step, as a simple transaction does. A line whose other side is part of a split or an investment action keeps its category and amount, and can't be deleted, from here; recording is refused, with the reason, if a change would remove or move an other side that's cleared, reconciled or matched to a download. One line left makes a simple transaction again.

Go to Matching Transfer on a split with one transfer line jumps straight to the other side. With several, it opens the Split window on the first transfer line; arrow keys pick one, and Enter, Ctrl+X or Go to Transfer follows it, while Escape cancels. Arriving at a split from the other side selects the transaction, and the status bar names the line, such as "Line 2 of 2 in this split".

## Find and Go to Date

- **Find (Ctrl+F)** opens a find bar under the register. It searches the open account's date (as shown, or as ISO), payee, category, memo and amount, ignoring case and thousands separators, and jumps to the first match as you type, showing "3 of 17". Enter or F3 finds the next match and Shift+Enter or Shift+F3 the previous one, wrapping at either end. Escape closes the bar and returns to the register. Searching every account at once, with a list of results, comes later; the full-text index of payees and memos is ready for it.
- **Go to Date (Ctrl+G)** asks for a date and selects the first line on or after it, or the last line if none is. Its date field works as in a transaction: it starts at the selected line's date, the one-key shortcuts (t, m, h, y, r, + and -, [ and ], { and }) change the date shown at once, short forms such as "5" and "12/5" are filled in from it, a year-first date is read as such in any locale, and F4 or Alt+Down opens a calendar. The jump is a visit, so Back returns.

## Keyboard preferences

Use **Windows Standard** by default, so Ctrl+Z, X, C and V work as in other apps, and offer **Quicken Standard** (View → Keyboard shortcuts) for long-time Quicken users. Save the choice locally. Route shortcuts through shared actions so menus and shortcut hints change with the preference. A focused text editor retains ordinary editing shortcuts, including Select All, with two exceptions in the register, where a field is always open: Ctrl+A goes to the account list (a field's text is already selected when it opens), and with Quicken Standard Ctrl+X goes to the transfer, as in Quicken. Quicken Standard's clipboard keys there are the alternatives Quicken uses: Shift+Del cut, Ctrl+Ins copy, Shift+Ins paste; they work in every text field with either profile. Never dispatch a second command after the editor consumes a key.

| Context | Quicken Standard | Windows Standard |
| --- | --- | --- |
| Selected transfer | Ctrl+X or Ctrl+Shift+X | Ctrl+Shift+X |
| Reconcile | Ctrl+R | Same |
| Account list and history | Ctrl+A, Alt+Left, Alt+Right | Same |
| Register commands as features arrive | Ctrl+C categories, Ctrl+Y securities, Ctrl+V void | Ctrl+C copy, Ctrl+V paste, Ctrl+X cut where supported |
| Undo and redo | Ctrl+Z undo, Ctrl+Y or Ctrl+Shift+Z redo (chosen 2026-12-17; revisit if report QuickZoom needs Ctrl+Z) | Same |

The shell milestone covers account and transfer navigation and switching profiles. Leave unsupported commands inactive. Verify the remaining bindings against the user's Quicken version before implementing them, especially Ctrl+V and Ctrl+Y. Quicken's [setup preferences](https://info.quicken.com/win/setup-preferences) and [shortcut reference](https://info.quicken.com/win/keyboard-shortcuts-in-quicken) disagree on the paste key. Its [transfer instructions](https://info.quicken.com/win/how-do-i-transfer-money-between-accounts) document Ctrl+Shift+X and selecting a split line.

## Register editing (phase 3b)

### Available now

Changes go through the [ledger write path](DATABASE.md#how-the-rules-are-enforced), which checks the rules and records edit history.

- **Saving.** A ledger opens for editing. Each recorded transaction is saved at once; there is no File → Save. Only one copy of Hasten can have a ledger open: a second is told the ledger is in use. A `.lock` file beside the ledger marks it, and is cleared automatically if that copy of Hasten has crashed.
- **Backups.** The first time a ledger opens each day, a copy goes to a `Backups` folder beside it, named for the ledger and the date, such as `Personal 2026-12-17.hasten`. The newest 10 are kept. Copies are told apart by an identity stored in each ledger, so another ledger with the same name, such as one created in its place, gets its own (`Personal 2026-12-17 (2).hasten`) and keeps its own 10. A file whose ledger can't be told, such as another database or a copy from before identities, is never counted or deleted.
- **Columns.** Date, Num, Payee, Category, Memo, Clr, Payment, Deposit and Balance. Right-clicking the header ticks Num, Memo, Clr and Balance on or off, and chooses one Amount column instead of Payment and Deposit. The choice is remembered on that computer.
- **Column widths.** The fixed columns are as wide as what they show in the font in use, so they follow the display's scaling; Payee and Memo share the rest. Short of room, Category gives way first, then the register scrolls. A row is one line, and text that doesn't fit ends in "…". Widths the user drags are remembered on that computer (for Payee and Memo, their share); **Reset Column Widths** in the header menu forgets them.
- **Entry.** Inline in the row, with a blank row at the bottom for a new transaction (Ctrl+N). The current field is always open for typing, as in Quicken: clicking a field, or moving to it with the arrow keys, puts the cursor there with its text selected. Tab and Shift+Tab move between the transaction's fields, Enter records, Escape abandons the edit, and leaving an edited row asks to record it, discard it or stay. Ctrl+D deletes, after asking. Typing 12 in an amount means 12.00. Dates use Quicken's keys. A field that refuses what was typed, such as an amount that isn't one, beeps and stays open with the text to correct; until it's corrected the transaction can't be recorded, and leaving the row offers only to discard the changes or stay.
- **Payee autofill.** The payee field completes from payees used in the last 12 months up to today, in any account, and opens a list of up to 10 matches, as the category field does; a payee used before is spelled as it was. Leaving the payee of a new transaction fills its category and memo from that payee's most recent transaction, in this account if it has one there and dated up to today if it has one then, or else from its memorized payee, as imported from Quicken. **Amounts are never filled in.** A payee whose transaction was a split fills its lines, categories and memos, with no amounts: type the amount in the register as usual, and Enter opens the Split window with it as the remainder to divide among the lines; Enter there, then in the register, records it. Only a transfer you could type is filled in: not one to a closed account, nor back to this account itself. Only a new transaction is filled, and only fields still empty. Changing the payee takes back what the previous one filled in and you haven't changed, including lines not yet divided, and fills in for the new one; what you typed, and the amount, stay. A payee recorded for the first time is memorized with its memo and lines, never amounts, as part of the same change; a payee already memorized is kept as it is. Older payees are never deleted, only not offered.
- **Undo and redo.** Edit → Undo (Ctrl+Z) takes back the last recorded change, and Redo (Ctrl+Y or Ctrl+Shift+Z) puts it back, one at a time, without limit and after a restart (decision 7). The menu names it, such as "Undo new transaction Market, 2026-12-01". One change is everything one action did: both sides of a transfer, a split's lines, tags, review items, bank matches and a newly memorized payee. While a field has typing in it, Ctrl+Z and Ctrl+Y work on that first; then the first Undo abandons the row's unrecorded changes, as Escape does, and Redo asks about them, typing not yet left included, as leaving the row does; a field that still isn't valid asks to be corrected or discarded. Recording them there is a new change, so nothing is redone. Afterwards the register shows the transaction changed, opening its account if needed. A new change means what was undone can't be redone. Undo and redo put back only what the change itself changed, so a later change to something else, such as a reconciliation, stays. One that would overwrite a later change made outside the history (by an import or a download), find its row gone, taken by another or deleted and put back since, take with it something added since (a bank match or a tag), or break a rule, is refused with the reason and changes nothing; it stays next to undo or redo. Imports aren't undone this way.
- **Categories and transfers.** The category field completes over categories and then accounts, which become `[Account]` transfers; as in Quicken the bracket is never needed, and a category wins when names collide. ":" accepts the completed name, so C, h, a, r, :, C, a reaches "Charity:Cash Contrib". A light list of up to 10 matches opens as you type: Up and Down move through it, Tab or Enter takes an item, and Escape closes only the list. An unknown category offers to create it, as income for money coming in and an expense for money going out, judged by its own line in a split: a paycheck's withholding is an expense. A split naming several offers each in turn. A transfer creates its other side and keeps it in step: the amount always; a changed date or payee only where the two sides agreed, so a bank that posted it a day later or named it its own way keeps its record; and deletion. Moving a transfer to another account moves the other side, keeping its number, memo and tags. When the other side is cleared, reconciled or matched to a download, moving it, making the line a category or deleting the transfer is refused until it's changed in that account, so its statement record isn't lost. There's no warning that lets it go ahead: it stays refused. Changing a transfer whose other side is reconciled, moving the other side to another account, or deleting it warns first (see Warnings). A new transfer to the account itself is refused; Quicken's opening balances, imported that way, stay editable. When the other side is one line of a split, or an investment action, the amount, date and category change there; from this side only the number, payee and memo do.
- **Splits.** Lines are added, changed and deleted in the [Split window](#split-transactions).
- **Investments.** Investment actions stay read-only until phase 6; plain cash lines in investment accounts can be edited.

## Preferences and fixed behavior

Hasten replaces the user's own uses of Quicken, not all of Quicken. Reviewing Quicken's preferences against the user's settings, almost everything they rely on becomes how Hasten always behaves, so Preferences stays small:

- **Keyboard shortcuts:** Windows Standard or Quicken Standard (above).
- **Date format:** the system's short format (with a four-digit year) or ISO, under View → Date Format. The system's is the default; it falls back to ISO where the system's wouldn't read back. Used wherever dates are shown or typed: the register, its date field, Go to Date, account details, warnings and the status bar.

Preferences are kept per user on each computer: `~/.config/Hasten/Hasten.conf` on Linux and `HKEY_CURRENT_USER\Software\Hasten\Hasten` on Windows. That store also keeps the window layout, the recent ledgers and each ledger's last account. Everything about the money, such as memorized payees and renaming rules, lives in the ledger.

Fixed behavior, with no setting:

| Area | Behavior | Phase |
| --- | --- | --- |
| Starting up | Reopen the last ledger on the account last viewed (built) | 3a |
| Account bar | Either side, position kept; balances show cents (built) | 3a |
| Register | Reconciled transactions are grey, in the system's disabled text color, until they're being changed (built) | 3b |
| Entry | Enter records the transaction; Tab moves between fields. Typing 12 means 12.00 | 3b |
| Entry | Payees and categories get a capital first letter as typed, and each subcategory's after ":" (built) | 3b |
| Payee autofill | Completes from previous entries and recalls the memorized payee's category and memo, never the amount. New payees are memorized automatically. Only payees used in the last 12 months are suggested; nothing is deleted | 3b |
| Warnings | Before recording a date more than a year back or more than three months ahead; a check number (digits only) already used in the account; changing or deleting a reconciled transaction, or a transfer whose other side the change reaches is reconciled, naming that account (decision 5); moving the other side of a transfer to another account, or deleting it, naming both; leaving an edited row unsaved (save or discard). Only what the row changes is checked; Cancel keeps the changes to correct (built). Moving a transaction to another account warns when moving is built | 3b |
| Downloads | Never added to a register without you (decision 10). Categorized from the memorized payee. Your date is kept when matching | 4 |
| Downloads | Show the [cleaned name](DATABASE.md#download-cleanup-and-renaming) and the original on hover | 4 |
| Renaming rules | Renaming a downloaded payee creates its rule at once, without a confirmation. Rules are listed and can be edited or removed | 4 |
| Transfers | Downloads in two of your accounts with opposite amounts, a few days apart and no other candidate, are entered as one transfer. Anything less certain waits in the Downloaded panel | 4 |

Not carried over: Quicken's display choices (classic menus, tabs, toolbar, sidebar, sounds, animation, pop-up registers, row height, fonts and colors, which follow the system), a startup password, automatic split data, the automatic decimal point, remembered register filters, Quicken's suggested payee names, calendar and address book payee lists, money market funds as cash, and investment download options (lot assignment, split detection and portfolio comparison, to reconsider in phase 6).

Only [posted transactions](DATABASE.md#download-cleanup-and-renaming) appear. Whether to offer recategorizing past uncategorized transactions when a payee's category changes is open: [#37](https://github.com/lymanepp/hasten-finance/issues/37).

## Acceptance checks

Use generated accounts on Linux and Windows. Complete each path without a mouse. All three are automated in `acceptanceChecks` in [the shell tests](../tests/shell_test.cpp), on a generated ledger of about 400 transactions. They run on Linux and Windows with every test run, and on the Kubuntu desktop with `tools/dev/run-vm test`.

1. Open checking, scroll, follow a transfer to a credit card register, then go Back and Forward. Verify the exact lines, focus and scroll position.
2. Follow each leg of a split with two equal payments to different accounts. Check cancellation, an unpaired import and an ordinary expense. No navigation action changes the ledger.
3. Switch profiles, restart and check the menu hints and both transfer shortcuts. Confirm Ctrl+X cuts selected text in an editor and never navigates while editing.

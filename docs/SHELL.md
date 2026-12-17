# Application shell and account navigation

The next milestone is a keyboard-usable shell with an account list and a read-only register. The first end-to-end task is to follow a transfer from checking to a credit card and return to the original line. Full editing and live bank sync come later. Use the local ledger throughout, including when offline.

## First read-only preview

The Accounts dock can be dragged, floated, hidden or placed on either side from View. Its layout persists between launches. Use the File menu for ledgers. Creating one is rare; switching between them is common. All accounts use a register for now. The account bar shows current total value including holdings. The register shows one row per transaction with a running cash balance, as in Quicken; a split transaction shows "--Split--" and its total. A dedicated investments view is planned later.

The following sections describe the target behavior. Filtering, editing and full shortcut coverage remain future work.

## Ledger files

The File menu holds:

- **New…** (Ctrl+N): a name and folder (`Documents/Hasten` by default), starting from an empty ledger or from Quicken data. A Quicken start imports a QIF export, checks it and, given Quicken's reports, compares balances and holdings, all before anything is saved. An existing file is never replaced.
- **Open…** (Ctrl+O): any ledger, read-only for now.
- **Import…**: transactions into the open ledger, from files and downloads. Inactive until Phase 4. Converting from Quicken belongs to New.
- **Recent ledgers**: up to nine, newest first, numbered for Alt+F then a digit. Names show without ".hasten", with the folder added when two share a name; the open ledger is ticked and the full path is the tip. Choosing a missing one offers to remove it from the list.
- **Exit**: Ctrl+Q on Linux, Alt+F4 on Windows.

At launch the most recent ledger reopens, on the account last viewed in it. A file named on the command line opens instead. With neither, as on the first run, the sample accounts show.

## Account details

Right-click an account in the account bar, or press the Menu key on it, and choose **Details…**. The window shows the account's name, type, description and status, its balance today, how many transactions it has and their date range, and its last reconciliation. It is read-only for now; the details you'd enter, such as institution and account number, are in the [database design](DATABASE.md#account-details) (decision 11, approved).

## Moving between accounts

- Show a persistent account list beside the active register. Show the account name and balance using the shared balance calculation. Keep the active account highlighted even when focus moves into the register.
- Focus the list with Ctrl+A from the register. Arrow keys move through names, typing finds an account, Enter opens it and focuses its register, and Escape returns without changing accounts. Clicking an account opens it directly.
- Remember the selected transaction, split, scroll position and filters per account. Back and Forward (Alt+Left and Alt+Right) restore specific visits, including the focused pane. Record completed jumps only. A new jump after Back clears Forward.
- Use stable ledger IDs for navigation. Sorting and renaming must preserve the target. If a saved target has disappeared, open the account and explain that the original selection is unavailable.

## Go to Matching Transfer

Expose the same command in the transaction menu, row context menu and keyboard map. Follow the selected split's partner to its transaction and owning account. Select and reveal the partner line, expanding splits as needed. Never infer a match from amount, date, payee or provider IDs.

If a row has one transfer, jump directly. With several, let the user choose a transfer line by keyboard, showing destination, amount and memo. Cancel leaves the original selection and history intact. On a specific split, follow only that line. Disable the command for ordinary entries. For an unresolved transfer, explain that the partner needs review and stay put.

If a filter hides the target, temporarily reveal it with a visible indication and preserve the saved filter. Back must restore the original view even after several jumps. When editing arrives, resolve unsaved changes before leaving and allow cancellation.

## Split transactions

A split transaction is one register row, showing "--Split--" in the category column and the transaction's total, as in Quicken. **Split (Ctrl+S)**, the context menu or a double-click opens the Split window: each line's category or transfer account, memo and amount, and the total. It is read-only until editing arrives (phase 3b), when it becomes where lines are added and changed.

Go to Matching Transfer on a split with one transfer line jumps straight to the other side. With several, it opens the Split window on the first transfer line; arrow keys pick one, and Enter, Ctrl+X or Go to Transfer follows it, while Escape cancels. Arriving at a split from the other side selects the transaction, and the status bar names the line, such as "Line 2 of 2 in this split".

## Find and Go to Date

- **Find (Ctrl+F)** opens a find bar under the register. It searches the open account's date, payee, category, memo and amount, ignoring case and thousands separators, and jumps to the first match as you type, showing "3 of 17". Enter or F3 finds the next match and Shift+Enter or Shift+F3 the previous one, wrapping at either end. Escape closes the bar and returns to the register. Searching every account at once, with a list of results, comes later; the full-text index of payees and memos is ready for it.
- **Go to Date (Ctrl+G)** asks for a date and selects the first line on or after it, or the last line if none is. Its date field works as in a transaction: it starts at the selected line's date, the one-key shortcuts (t, m, h, y, r, + and -, [ and ], { and }) change the date shown at once, short forms such as "5" and "12/5" are filled in from it, a year-first date is read as such in any locale, and F4 or Alt+Down opens a calendar. The jump is a visit, so Back returns.

## Keyboard preferences

Use **Windows Standard** by default, so Ctrl+Z, X, C and V work as in other apps, and offer **Quicken Standard** (View → Keyboard shortcuts) for long-time Quicken users. Save the choice locally. Route shortcuts through shared actions so menus and shortcut hints change with the preference. A focused text editor retains ordinary editing shortcuts, including Select All. Never dispatch a second command after the editor consumes a key.

| Context | Quicken Standard | Windows Standard |
| --- | --- | --- |
| Selected transfer | Ctrl+X or Ctrl+Shift+X | Ctrl+Shift+X |
| Account list and history | Ctrl+A, Alt+Left, Alt+Right | Same |
| Register commands as features arrive | Ctrl+C categories, Ctrl+Y securities, Ctrl+V void | Ctrl+C copy, Ctrl+V paste, Ctrl+X cut where supported |
| Undo and report navigation | Reserve Ctrl+Z for report QuickZoom pending verification | Ctrl+Z undo |

The shell milestone covers account and transfer navigation and switching profiles. Leave unsupported commands inactive. Verify the remaining bindings against the user's Quicken version before implementing them, especially Ctrl+V and Ctrl+Y. Quicken's [setup preferences](https://info.quicken.com/win/setup-preferences) and [shortcut reference](https://info.quicken.com/win/keyboard-shortcuts-in-quicken) disagree on the paste key. Its [transfer instructions](https://info.quicken.com/win/how-do-i-transfer-money-between-accounts) document Ctrl+Shift+X and selecting a split line.

## Acceptance checks

Use generated accounts on Linux and Windows. Complete each path without a mouse.

1. Open checking, scroll, follow a transfer to a filtered credit card register, then go Back and Forward. Verify the exact lines, focus, scroll position and saved filters.
2. Follow each leg of a split with two equal payments to different accounts. Check cancellation, an unpaired import and an ordinary expense. No navigation action changes the ledger.
3. Switch profiles, restart and check the menu hints and both transfer shortcuts. Confirm Ctrl+X cuts selected text in an editor and never navigates while editing.

# Temporary review of Phase 3b step 7

Reviewed 27b5daf. Column sizing was still changing during review.

## High — A transfer can change a reconciled statement without warning

`src/app/registermodel.cpp:613` checks the edited row alone. In an in-memory ledger I transferred $1 from Home to Savings, reconciled only Savings, and edited Home's payment to $25. The warning list was empty. Recording changed the reconciled split from 100 to 2500 cents (`src/core/entry.cpp:125`).

Check each partner the write will change, including split lines and propagated dates and payees. Name the affected account. Test Cancel preserves both stored rows and the draft, confirmation updates both, and a local memo edit leaves the partner alone without a warning.

## High — Capitalization can recurse until the app crashes

`src/app/categoryfield.cpp:50–51` sends a new key event synchronously through the same filter. Qt treats ĸ (U+0138) as lowercase but uppercasing returns ĸ. One key press in an empty payee reached ten deliveries before my guard stopped it.

Pass the original event through when uppercasing leaves the text unchanged. Test one insertion with a bounded event counter in Payee, Category and after a category separator.

## Medium — Transfer moves bypass the planned confirmation

With both sides uncleared, changing [Savings] to [Other] produced zero warnings and moved the existing counterpart to Other (`src/core/entry.cpp:132`). Although SHELL.md line 112 defers the general move warning until moves exist, this path already moves a transaction. Test Cancel and Record with both account names visible, including split transfers.

Separately, SHELL.md line 86 promises a Step 7 override for protected partners. The core still refuses those moves and removals at lines 65–80. Resolve the scope explicitly and keep the refusal until a confirmed path is implemented and tested.

## Verification

The offscreen debug shell tests reconciledGrey, recordWarnings and capitalsAsTyped passed in 349 ms combined. Separate temporary Qt probes reproduced the cases above. Add permanent regression tests before closing the step. The full suite, live column changes and platform timing were outside this run.

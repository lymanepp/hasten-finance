# Phase 4 Step 5 review

The Downloaded panel shows pending items, bank wording on hover, ranked candidates and confidence. The register marks links. Edit opens Renaming Rules and Unmatch Download. Each action, including an entire Accept All batch, is one undo group.

## Core API

All calls take `Ledger&` first. IDs are `std::int64_t`.

- `accept(ledger, item) → transaction ID`
- `acceptAll(ledger, account) → std::size_t`
- `match(ledger, item, txn)`, `unmatch(ledger, txn)`, `ignore(ledger, item)`, `restore(ledger, item)`, `editRule(ledger, id, const RenameRule&)` and `removeRule(ledger, id)` return void.

## Decisions and probes

Migration 9 remembers prior clearing and Accept provenance. Legacy unmatches preserve clearing. Unlinked accounts retain their inbox. Rule categories override the first memorized line. A shorter replacement becomes the pattern only when it literally starts the cleaned name. Otherwise the cleaned name supplies the pattern.

Tests verify that ordinary edits preserve links, deletion and voiding release them, and undo restores them. Competing items cannot share a transaction. Conflicting outside writes block undo atomically. Reconciled entries are protected. Only ordinary single-line zero amounts can be filled, protecting transfers and offsetting splits.

## Verification

Local Docker checked passed 37 tests and release passed 40. The release panel opened in 16 ms with 7,600 transactions and 200 pending downloads (100 ms budget).

[CI for ba43b5f](https://github.com/lymanepp/hasten-finance/actions/runs/50346339357) passed all four jobs. Linux checked and release each passed 37 tests. All Linux runs skipped the OS credential test. Windows passed 38 tests and deployed Qt6Network.dll without the Network configuration warning. The financial data check passed.

No Step 5 tasks deferred. Steps 1–4 review fixes remain separate.

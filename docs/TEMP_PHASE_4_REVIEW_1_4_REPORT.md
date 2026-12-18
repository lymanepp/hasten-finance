# Phase 4 review fixes

All four regressions failed on corrected main `d391a6f` before the production fixes and passed on `782f398`.

1. **Credentials.** Two ledgers overwrote a shared fake store entry. New names include the connection ID. Legacy targets still work.
2. **Ledger switching.** A delayed claim from A wrote to B. Opening, creating or closing a ledger now waits for the job to finish. Forced database failure confirmed that the worker removes the unused credential.
3. **Empty downloads.** With and without a notice, an empty response caused a second request. Tracking the fetched date separately stops after one fetch and preserves notices.
4. **First batch.** The first linked transaction was missing. Links now save cached items and balances atomically, then fetch only missing earlier dates within the provider limit. Tests cover cutoff, rollback, ignored accounts, repeat downloads and immediate suggestions without acceptance.

Cancelling left no link. Closing during a job was blocked. Two Download Now presses started one job. Missing credentials failed before network access. Panel actions stayed disabled during backfill.

Local Docker checked passed 37 tests and release passed 40. [CI for 782f398](https://github.com/lymanepp/hasten-finance/actions/runs/50349244577) passed all four jobs. Linux checked and release each passed 37 tests. All Linux runs skipped the OS credential test. Windows passed all 38 tests. The financial data check passed.

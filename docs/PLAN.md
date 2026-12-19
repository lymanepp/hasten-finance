# Hasten implementation plan

The release scope, the phases with their exit criteria, and the risks. **All remaining work, open decisions and checks are [GitHub issues](https://github.com/lymanepp/hasten-finance/issues)**; this file links to them instead of listing tasks.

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

See [platform and delivery](DESIGN.md#platform-and-delivery) for Linux packaging.

**Left out:** bank-file import (OFX, QFX, CSV) until after cutover, bill pay, tax filing, mobile apps, and budgeting or forecasting.

## Phases

| Phase | Status | Exit criterion | Issues |
| --- | --- | --- | --- |
| 1. Ledger | Complete | Approved schema, integrity, recovery and speed tests | |
| 2. Import | Complete | Repeatable conversion and comparison against source reports | [#19](https://github.com/lymanepp/hasten-finance/issues/19), [#27](https://github.com/lymanepp/hasten-finance/issues/27) |
| 3a. Navigation | Complete | Keyboard acceptance checks on Linux and Windows | [#20](https://github.com/lymanepp/hasten-finance/issues/20) |
| 3b. Register | Complete | Full-data entry and speed accepted on Windows and Kubuntu | [#28](https://github.com/lymanepp/hasten-finance/issues/28), [#29](https://github.com/lymanepp/hasten-finance/issues/29), [#30](https://github.com/lymanepp/hasten-finance/issues/30), [#40](https://github.com/lymanepp/hasten-finance/issues/40) |
| 4. Feeds and reconciliation | Built; checks against real data remain | One full statement cycle reconciles for every bank and card account | [#18](https://github.com/lymanepp/hasten-finance/issues/18), [#21](https://github.com/lymanepp/hasten-finance/issues/21), [#6](https://github.com/lymanepp/hasten-finance/issues/6), [#7](https://github.com/lymanepp/hasten-finance/issues/7), [#8](https://github.com/lymanepp/hasten-finance/issues/8), [#9](https://github.com/lymanepp/hasten-finance/issues/9), [#10](https://github.com/lymanepp/hasten-finance/issues/10), [#11](https://github.com/lymanepp/hasten-finance/issues/11), [#12](https://github.com/lymanepp/hasten-finance/issues/12), [#14](https://github.com/lymanepp/hasten-finance/issues/14), [#15](https://github.com/lymanepp/hasten-finance/issues/15), [#16](https://github.com/lymanepp/hasten-finance/issues/16), [#38](https://github.com/lymanepp/hasten-finance/issues/38); bank-file import after cutover [#32](https://github.com/lymanepp/hasten-finance/issues/32) |
| 5. Reports | Planned | Two full years of totals match Quicken's | [#22](https://github.com/lymanepp/hasten-finance/issues/22); first move the app layer's SQL into the core [#33](https://github.com/lymanepp/hasten-finance/issues/33) |
| 6. Investments | Designed ([INVESTMENTS.md](INVESTMENTS.md)) | Shares match every broker statement, taxable gains match a full year's Form 1099-B, and returns match Quicken's | [#23](https://github.com/lymanepp/hasten-finance/issues/23), [#24](https://github.com/lymanepp/hasten-finance/issues/24), [#36](https://github.com/lymanepp/hasten-finance/issues/36) |
| 7. Parallel run and cutover | Planned | Three matching month-ends and a successful restore; then archive the Quicken file with a final QIF export | [#25](https://github.com/lymanepp/hasten-finance/issues/25), [#26](https://github.com/lymanepp/hasten-finance/issues/26), [#39](https://github.com/lymanepp/hasten-finance/issues/39) |

Open decisions not tied to one phase: [#34](https://github.com/lymanepp/hasten-finance/issues/34), [#37](https://github.com/lymanepp/hasten-finance/issues/37).

## Risks

| Risk | Response |
| --- | --- |
| A bank connection breaks or is dropped | Keep local history available offline and enter transactions by hand while restoring aggregation |
| SimpleFIN limits | Requests cover at most 90 days and about 24 are allowed per day. One daily sync stays well inside both |
| Cost basis from the feed is wrong | Other apps have [reported mismatched cost basis](https://github.com/we-promise/sure/issues/5679) through SimpleFIN. Use the feed to check share counts only |
| Lot choices missing from QIF | The export doesn't show which lots were sold. Rebuild open lots from the broker's records; keep past gains as Quicken reported them |
| Use on two computers | Not supported, as in Quicken; the ledger lock refuses a second open |
| A bug silently corrupts data | Change log, daily snapshots, and a daily integrity check ([#39](https://github.com/lymanepp/hasten-finance/issues/39)) |
| The project grows without end | Nothing outside the first-release list is added before cutover |

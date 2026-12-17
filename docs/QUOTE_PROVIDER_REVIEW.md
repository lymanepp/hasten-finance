# Quote providers for stocks, mutual funds and benchmarks

December 17, 2026 · Adopted into [Phase 6](PLAN.md#phase-6-investments) the same day · Supersedes the provider choice in the [daily price proposal](QUOTE_DESIGN_REVIEW.md)

## Decision

Use **EOD Historical Data (EODHD)**, one request per security, on its free plan. Drop Tiingo and Massive: both require deleting stored prices when a plan ends, and a ledger keeps its price history for decades.

- Requests name the ticker symbol. That is acceptable; share counts, balances and accounts are never sent.
- Benchmarks matter: you choose the indices to follow, and they get prices like any security without affecting net worth.
- History comes from Quicken first. One paid month of EODHD fills older gaps only if the import leaves meaningful ones.
- Statements and hand-entered prices remain for plan funds with no ticker. Hasten still works fully offline.

## The rule: prices must be kept forever

A provider qualifies only if its terms let a personal user keep downloaded prices, with where they came from, in local databases and backups indefinitely after cancelling. Checked on 2026-12-17:

| Provider | Terms | Result |
| --- | --- | --- |
| [Tiingo, section 1.6](https://www.tiingo.com/tos/), updated December 3, 2026 | Free and trial plans may not store data "in any persistent or durable storage". When a paid plan ends or is downgraded, all data must be deleted, including "archives, backups, disaster-recovery systems" | Ruled out |
| [Massive, section 8](https://massive.com/legal/market-data-terms-of-service), updated November 3, 2026 | Data must be deleted "within thirty (30) days" after the license ends; an unused automatic backup may last at most 90 days | Ruled out |
| [EODHD storage policy](https://eodhd.com/help/storage) | Personal users may keep data "for private, non-commercial purposes", including "databases, encrypted backups", after cancelling: "no deletion requirement and no deadline". Redistribution stays forbidden | Qualifies, subject to reading the [full terms](https://eodhd.com/financial-apis/terms-conditions), which that page calls the governing document |

Hasten is open source and each user brings their own key and keeps data on their own computer. Confirm before release that EODHD permits that, and never bundle downloaded prices.

## EODHD on the free plan

[Pricing](https://eodhd.com/pricing), checked 2026-12-17: the free plan allows 20 requests a day with one year of history; All-World costs $19.99 a month (30+ years of history, 100,000 requests a day).

- **Daily update:** one request per held or followed symbol. The SimpleFIN trial's 16 positions have 4 distinct ticker symbols; with a handful of benchmarks that is well under 20.
- **Catch-up after time offline:** one request per symbol with a date range, not one per day.
- **Timing:** EODHD's [update schedule](https://eodhd.com/financial-apis/api-for-historical-data-and-volumes) finishes US mutual funds and some indices the next morning, around 5–6 AM Eastern. One morning download covers stocks and funds. Store the price's date apart from when it was fetched.
- **Raw prices:** EODHD returns raw and adjusted closes separately. Hasten uses raw closes, because transactions already record splits and dividends: ten shares at a split-adjusted $50 would show $500 instead of $1,000.
- **Cost:** $0 a month, plus $19.99 once if a history backfill is needed. SimpleFIN is a separate subscription.

## Benchmarks

Follow any index EODHD covers, such as the S&P 500, Dow Jones Industrial Average, NASDAQ Composite or Russell 2000, added and removed by the user. A price index leaves out dividends; where a total-return version exists, offer it, since that is the fair comparison with a fund that reinvests them. [FRED](https://fred.stlouisfed.org/) also publishes some indices (its S&P 500 and Dow Jones series keep only ten years) and is a fallback for history, subject to each series' rights.

Comparing a benchmark with your own investments needs your rate of return: see the plan's open decision 2.

## The pilot

`hasten-tool quotes-test` on a disposable copy, saving nothing:

- [ ] Read EODHD's full terms; confirm keeping data after cancelling and use from a distributed desktop app with the user's own key.
- [ ] Coverage of every current public holding, the exact mutual fund share class, and every chosen benchmark, on the free plan.
- [ ] Same-day closes and fund prices against Quicken and statements; explain every difference.
- [ ] Month end, holidays, a stock split, a late fund price, a missing price, a price of zero and a corrected close.
- [ ] A month offline, an interrupted download, rate limiting and a bad key: retries are bounded and catch-up completes within 20 requests a day.
- [ ] Outgoing requests carry only symbols, dates and the key.
- [ ] Repeat downloads change nothing; hand-entered and imported prices are protected; corrections keep the old value and source.
- [ ] Automated tests use made-up fixtures. Pilot results with real holdings stay out of the repository.

If EODHD fails the pilot, look next at Alpha Vantage (free for verified open-source projects, by its own account), checking the same retention rule first.

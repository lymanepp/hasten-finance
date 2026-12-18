# Investments and daily prices

[Phase 6](PLAN.md#phase-6-investments) is planned. The current ledger already imports investment activity and price history. The [schema snapshot](../src/core/sql/schema.sql) describes what exists. The following lot tracking, valuation changes and online pilot remain to be implemented.

## Lots and cost basis

**Lots** are stored the way Quicken keeps them ([decision 4](DATABASE.md#the-eight-decisions-from-the-plan)):

- A lot for each acquisition (a purchase, reinvestment, shares moved in, grant or vest), with its shares, cost and original acquisition date. Shares moved in from another account keep their original date and cost.
- Each sale or removal records which lots it took shares from. You can pick specific lots; otherwise the account's method picks them (first in, first out by default, or average cost), with an override per security. Either way the choice is stored and never silently re-worked.
- The database refuses a sale whose lot shares don't add up to the shares sold, a lot giving more than it has left, and a lot from another security or account. A stock split adjusts each open lot's shares and cost per share.
- Quicken's lot choices aren't in its QIF export. The importer assigns lots first in, first out and lists taxable sales on the review page, to check against Quicken's lots or the 1099-B.

## Valuation and history

**Values** come from one shared calculation used by registers, account lists, reports and the validator:

- A holding with no price is never valued at zero. The total shows what is known and is marked incomplete, listing the unpriced holdings. A price of zero entered on purpose is kept apart from a missing one.
- Each holding shows the date and source of the price used, and a price older than a stock split is flagged until a newer one arrives.
- Prices are unadjusted closes. Transactions already record splits and dividends, so adjusted prices would count them twice.

Use Quicken history first. The reference export omitted prices for 43 securities without tickers. Before final export, give these securities temporary symbols beginning with `_` and verify that import removes the placeholders. Disable online prices for these holdings. Keep statement, feed and manual prices available for private funds.

Benchmarks are followed securities without positions. They must never affect net worth. Use imported history where available and request only missing dates.

## Storage and downloads

**Database changes,** in one numbered migration: the `lot` and `lot_use` tables; the cost-basis method on each account, with an override per security; on each price, the provider, the time it was fetched and a lock (keeping the existing `source`: entered by hand, imported or downloaded); each provider's symbol for a security, since providers spell some differently; a switch per security to turn online prices off; a mark for benchmarks you follow; and the record of automatic price corrections.

Keep the existing security and date key and integer millionths. Keep the API key in the system credential store and out of logs. Online updates are optional. Validate instrument, currency, trading date and price before accepting a row.

- One morning download, after EODHD's overnight update (finished around 6 AM Eastern), brings both the previous day's stock closes and mutual fund prices, which are published later. On startup Hasten fetches any trading days missed while a security was held or followed, skipping weekends and market holidays. It respects each provider's limits, waits and retries after a temporary failure, and tells a price not yet published apart from a bad key or an unavailable plan. Until then it shows the previous price with its date.
- It rechecks the last few trading days for corrections. Prices are saved in one short write after the download finishes. Downloading the same data again changes nothing, and a partial download leaves the missing securities to retry.
- Prices entered by hand or imported from Quicken are protected by default. A download can correct an earlier download from the same provider, and the preferred provider can replace a fallback one, never the reverse. Automatic corrections are recorded with the old value, separately from undo.

## Provider decision

The research below records the December 17, 2026 assessment. Recheck terms, coverage and prices during the pilot. No provider is approved for production yet.

Start with **EOD Historical Data (EODHD)**, one request per security, on its free plan, within a 20-request daily budget. If that runs short, the preferred paid plan is **Marketstack Basic** at $8.99 a month, once Marketstack confirms two things in writing; otherwise EODHD's paid plan. Tiingo, Massive, Twelve Data and Finnhub are ruled out: all require deleting stored prices when a plan ends, and a ledger keeps its price history for decades.

## The rule: prices must be kept forever

A provider qualifies only if its terms let a personal user keep downloaded prices, with where they came from, in local databases and backups indefinitely after cancelling. Checked on 2026-12-17:

| Provider | Terms | Result |
| --- | --- | --- |
| [Tiingo, section 1.6](https://www.tiingo.com/tos/), updated December 3, 2026 | Free and trial plans may not store data "in any persistent or durable storage". When a paid plan ends or is downgraded, all data must be deleted, including "archives, backups, disaster-recovery systems" | Ruled out |
| [Massive, section 8](https://massive.com/legal/market-data-terms-of-service), updated November 3, 2026 | Data must be deleted "within thirty (30) days" after the license ends; an unused automatic backup may last at most 90 days | Ruled out |
| [Twelve Data, section 16.2](https://twelvedata.com/terms), updated November 28, 2026 | "All Data must be deleted within 30 days" after termination or expiry, despite a free plan of 800 requests a day | Ruled out |
| [Finnhub](https://finnhub.io/terms-of-service), undated | "All data must be deleted should your subscription to that data ends"; sharing data or derived results needs written approval | Ruled out |
| Marketstack: [APILayer's marketplace terms](https://www.ideracorp.com/Legal/APILayer/Marketplace-Terms-of-Use), effective May 31, 2022 | No clause on keeping or deleting downloaded data. Sections 3.1 and 7.3 defer to the vendor's own terms, which aren't published, and the page covers marketplace purchases only | Unknown: ask Marketstack in writing |
| Alpha Vantage | Terms are a PDF that couldn't be read in full | Unknown |
| [EODHD storage policy](https://eodhd.com/help/storage) | Personal users may keep data "for private, non-commercial purposes", including "databases, encrypted backups", after cancelling: "no deletion requirement and no deadline". Redistribution stays forbidden | Qualifies, subject to reading the [full terms](https://eodhd.com/financial-apis/terms-conditions), which that page calls the governing document |

Hasten is open source and each user brings their own key and keeps data on their own computer. Confirm before release that EODHD permits that, and never bundle downloaded prices.

## EODHD on the free plan

[Pricing](https://eodhd.com/pricing), checked 2026-12-17: the free plan allows 20 requests a day with one year of history. Paid plans start at $19.99 a month ($16.58 billed yearly) with 100,000 requests a day and 30+ years; nothing sits between.

- **Need:** about 9 securities held today (Quicken's Portfolio Value report; the SimpleFIN trial's 16 positions have 4 distinct ticker symbols), plus the chosen benchmarks. Sold securities need nothing.
- **Budget:** held securities first, then benchmarks, then catch-up; rotate when there are more symbols than requests, and show the day's usage. Each request takes a date range, so a skipped symbol gets every missed day the next time: going over makes prices a day old, never loses them.
- **Timing:** EODHD's [update schedule](https://eodhd.com/financial-apis/api-for-historical-data-and-volumes) finishes US mutual funds and some indices the next morning, around 5–6 AM Eastern. One morning download covers stocks and funds. Store the price's date apart from when it was fetched.
- **Raw prices:** EODHD returns raw and adjusted closes separately. Hasten uses raw closes, because transactions already record splits and dividends: ten shares at a split-adjusted $50 would show $500 instead of $1,000.
- **Mutual funds:** the pricing page lists stocks, ETFs and indices for its price plans and funds only under its $49.99 Fundamentals plan, while the API documentation says funds are covered. Check the actual fund symbols first.

## Marketstack Basic, if a paid plan is needed

[Pricing](https://marketstack.com/pricing), checked 2026-12-17: Basic is $9.99 a month or $8.99 billed yearly, with 10,000 requests a month, 10 years of history and 750+ indices including the S&P 500. Each symbol costs one request and a date range costs nothing extra, so about 15 symbols a day use under 5% of it. The free plan (100 a month) is too small.

Two questions for Marketstack, in writing, before choosing it: may a personal user keep Basic-plan prices in a local database and backups after cancelling, and does the end-of-day endpoint cover US mutual fund prices? Neither its pricing page, FAQ nor documentation says, and its FAQ (30+ years) and pricing page (10 years for Basic) disagree on history depth.

## Benchmarks

Follow any index EODHD covers, such as the S&P 500, Dow Jones Industrial Average, NASDAQ Composite or Russell 2000, added and removed by the user. A price index leaves out dividends; where a total-return version exists, offer it, since that is the fair comparison with a fund that reinvests them. [FRED](https://fred.stlouisfed.org/) also publishes some indices (its S&P 500 and Dow Jones series keep only ten years) and is a fallback for history, subject to each series' rights.

Comparing a benchmark with your own investments needs your rate of return: see [open decisions](PLAN.md#open-decisions).

## The pilot

Build `hasten-tool quotes-test` to run on a disposable copy without saving prices. Report coverage by asset class, discrepancies, request count, download size, memory use and elapsed time.

- [ ] Read EODHD's full terms; confirm keeping data after cancelling and use from a distributed desktop app with the user's own key.
- [ ] Coverage of every current public holding, the exact mutual fund share class, and every chosen benchmark, on the free plan.
- [ ] Same-day closes and fund prices against Quicken and statements; explain every difference.
- [ ] Month end, holidays, a stock split, a late fund price, a missing price, a price of zero and a corrected close.
- [ ] A month offline, an interrupted download, rate limiting and a bad key: retries are bounded and catch-up completes within 20 requests a day.
- [ ] Outgoing requests carry only symbols, dates and the key.
- [ ] Repeat downloads change nothing; hand-entered and imported prices are protected; corrections keep the old value and source.
- [ ] Automated tests use made-up fixtures. Pilot results with real holdings stay out of the repository.
- [ ] Check fresh and migrated ledgers for identical historical values, visible missing prices and unchanged net worth when benchmarks are added.
- [ ] Marketstack's written answers on keeping data and mutual funds, before any paid plan.

If neither EODHD nor Marketstack works, look next at Alpha Vantage (free for verified open-source projects, by its own account), checking the same retention rule first.

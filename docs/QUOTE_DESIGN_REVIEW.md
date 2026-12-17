# Follow-up design review — Daily investment prices

December 16, 2026 · Adopted into [Phase 6](PLAN.md#phase-6-investments) on 2026-12-17. **Its provider choice is superseded** by the [provider review](QUOTE_PROVIDER_REVIEW.md): Massive and Tiingo require deleting stored prices when a plan ends. The rest still applies · Follow-up to the [design and database review](DESIGN_REVIEW.md)

## Recommendation

Pilot Massive's daily US market download as the default online source for stocks and covered ETFs. Filter the response locally. Offer Tiingo separately for mutual fund net asset values (NAVs), historical backfill and coverage gaps. Keep Quicken history, brokerage imports and manual prices usable offline. Leave Yahoo Finance out of the first release because the planned integration relies on an unofficial endpoint.

The main benefit is privacy. With the market download, the provider sees the user's API key, network address and requested dates, but the request contains no portfolio symbols. The tradeoff is downloading thousands of unused quotes every trading day. Measure the cost before changing the Phase 6 default.

## Provider evidence and limits

| Source | What the documentation supports | What to verify in the pilot |
| --- | --- | --- |
| [Massive daily market summary](https://massive.com/docs/rest/stocks/aggregates/daily-market-summary) | One request per date for US stocks, available on Stocks Basic at end of day. [Basic availability](https://massive.com/knowledge-base/article/on-the-free-basic-plan-when-can-i-pull-the-previous-trading-days-data) begins at 8:15 PM Eastern. | Actual ETF coverage, agreement with broker closing prices, historical access, compressed transfer size and peak memory |
| [Tiingo end-of-day data](https://www.tiingo.com/products/end-of-day-stock-price-data) | Stocks, ETFs and mutual funds, raw and adjusted prices, fund NAV publication around midnight Eastern. The individual free tier lists 50 requests per hour and 1,000 per day. | Exact share classes, historical depth per fund, publication delays and the number of requests needed for catch-up |
| Brokerage records | A dated statement or CSV can supply private plan fund prices. Use SimpleFIN only where the connected account supplies a reliable dated unit price. | Fund identity, unit scale, currency and valuation date |

Before release, verify each provider's terms for use with individual keys in a distributed desktop application, local retention and display. Keep credentials in the system credential store. Exclude keys, request URLs containing secrets and portfolio details from logs. Do not redistribute downloaded data.

## Download and recovery

1. Keep network access opt-in. Offer a market-only mode. Require separate consent before sending any symbols to Tiingo, including from diagnostics or automatic fallback. Never send quantities or account identifiers.
2. After 8:15 PM in America/New_York, request `GET /v2/aggs/grouped/locale/us/market/stocks/{date}?adjusted=false`. Stream the response, retain matches for enabled holdings and discard the rest. Use the trading date as the price date. Fetch mutual fund NAVs the following morning.
3. On startup or resume, check missing trading sessions while a position was held. Skip weekends and market holidays, stop routine updates after sale and preserve historical gaps for backfill. Bound work per run and show pending dates. Recheck the last few sessions for corrections.
4. Respect provider limits and retry instructions. Back off on transient failures. Distinguish a pending publication from invalid credentials or an unavailable plan. Keep the previous price visible with its date. No always-running service is needed.
5. Validate the response date, instrument, currency and price before writing. Apply accepted rows in a short ledger transaction after network activity completes. A retry of identical data should produce no new history. A partial response must leave missing symbols eligible for retry.

Use **unadjusted closes**. Hasten records splits and dividends separately. For a 2-for-1 split, ten shares at $100 before the split and twenty at $50 afterward should both value at $1,000. An adjusted $50 historical close would halve the earlier valuation.

## Database and valuation changes

Keep the existing [price table](../src/core/sql/schema.sql) keyed by security and trading date, with integer millionths and one selected price per day. The following changes are proposed for a numbered migration.

| Change | Rule |
| --- | --- |
| Keep price.source and add provider, retrieved_at and locked | Preserve manual, import and download as source types. Record provider separately when known. Store retrieval time in UTC and constrain the lock to 0 or 1. Protect manual and imported rows by default. |
| Add quote_symbol(security_id, provider, symbol) | Reference security with cascading deletion. Use (security_id, provider) as the primary key. Keep provider spellings separate from the display symbol. Confirm ambiguous mappings and ticker changes before historical backfill. |
| Add security.quotes_enabled | Constrain to 0 or 1. Allow users to exclude private funds and placeholder symbols from requests. |

Protect manual corrections and QIF imports by default. For unlocked rows, allow corrections from the same source and let the preferred source replace a fallback. Never let a late fallback overwrite the preferred quote. Record the old value and source when replacing a price. A single selected row keeps reads simple but discards competing observations unless separately recorded.

[holdingsValue](../src/core/balances.cpp) currently uses zero when priceOn returns no price. Return the known subtotal alongside missing security IDs and stale or transaction-derived prices. Label affected account and portfolio totals as incomplete when a holding has no price. Show the actual valuation date and source for each holding. Distinguish a confirmed zero from missing data.

## Pilot and acceptance criteria

Proposed local diagnostic, using a disposable copy of the portfolio and leaving saved prices unchanged:

```sh
hasten-tool quotes-test portfolio.hasten
```

Start with market-only requests. Run symbol-based comparisons only with explicit consent. Report coverage by asset class, unmatched securities, price age, differences from same-date QIF or broker prices, request counts, bytes, peak memory and elapsed time. Keep security-level details local and optional.

- Compare a normal month-end, a holiday week, a split and a fund with a late NAV. Investigate every unexplained difference against the statement.
- Simulate a month offline, an interrupted response, throttling and a corrected close. Verify eventual catch-up, unchanged locked prices and identical results on repeat runs.
- Inspect outbound requests in market-only mode. Verify that no symbols leave the device even when a holding is missing.
- Check fresh and migrated databases for unchanged historical valuations and visible gaps where prices are missing.

Adopt Massive as the default online source only if the pilot confirms coverage, acceptable download costs and permitted use. If the full-market download is too expensive, keep Tiingo available to users who consent to symbol requests and preserve the offline workflow for everyone else.

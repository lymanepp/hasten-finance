# C++ code review

December 17, 2026

**Release recommendation — Fix investment valuation before release.** Both balance functions returned $10 for a portfolio worth $30. The existing Docker suite passed all 11 tests, including the ledger and import tests.

The repository inventory covered 63 C++ source and header files totaling 9,801 lines across the core library, importer, database layer, desktop application, CLI, register prototype and tests. The review focused on financial correctness and data integrity. It did not include an exhaustive line-by-line audit or a sanitizer run.

I reproduced findings 1 and 2 independently. Findings 3 through 9 come from source inspection.

## Findings

| Severity | Finding | Location |
|---|---|---|
| Critical | Investment balances omit securities after the first price lookup | [balances.cpp](../src/core/balances.cpp#L119) |
| High | Failed input reads can produce successful empty imports | [files.h](../src/tool/files.h#L11) |
| High | Unchecked integer arithmetic can corrupt monetary calculations | [qif_import.cpp](../src/core/qif_import.cpp#L376) |
| High | Stock split calculations can overflow | [balances.cpp](../src/core/balances.cpp#L41) |
| Medium | Import failures leave the database cache allowance enlarged | [qif_import.cpp](../src/core/qif_import.cpp#L826) |
| Medium | Duplicate detection ignores transaction tags | [qif_import.cpp](../src/core/qif_import.cpp#L639) |
| Medium | Validation silently skips malformed monetary values | [validate.cpp](../src/core/validate.cpp#L134) |
| Medium | Prototype database transactions ignore failure to begin | [registermodel.cpp](../prototypes/register/registermodel.cpp#L404) |
| Low | Locale-specific date formatting can produce unreadable dates | [dateedit.cpp](../src/app/dateedit.cpp#L47) |

### 1. Critical — Incorrect investment balances

[Prices](../src/core/balances.cpp#L114) prepares a statement with the security ID and valuation date bound. After the first price lookup it calls [Statement::reset()](../src/core/database.cpp#L114).

```cpp
void Statement::reset()
{
    sqlite3_reset(stmt_);
    sqlite3_clear_bindings(stmt_);
}
```

This clears both parameters. Subsequent lookups bind only the security ID. The valuation date remains SQL `NULL`, so the date comparison excludes every price. The cache records zero for each subsequent security.

I constructed an independent ledger with one investment account, no cash and two securities. Each security had one share and a manual price on the valuation date of January 1, 2024.

| Holding | Quantity | Price | Expected value |
|---|---:|---:|---:|
| A | 1 | $10 | $10 |
| B | 1 | $20 | $20 |
| **Total** | | | **$30** |

| Function | Expected | Actual |
|---|---:|---:|
| `accountBalance()` | $30 | **$10** |
| `accountBalances()` | $30 | **$10** |

The second function shares its price cache across accounts, extending the problem across the portfolio. Incorrect balances can affect reports and reconciliation.

**Recommendation.** Retain the valuation date in `Prices` and bind both parameters on every cache miss. Test multiple securities, multiple accounts, historical dates and a missing first price.

### 2. High — Failed file reads accepted as successful imports

[readBytes()](../src/tool/files.h#L11) checks whether the file opened but does not verify that reading succeeded.

```cpp
std::stringstream buffer;
buffer << in.rdbuf();
return buffer.str();
```

I supplied a directory as the QIF input. The CLI created a database, exited successfully and reported the following counts.

```text
Imported in 0.0 s
Accounts 0 (0 marked closed: empty and quiet for a year), categories 0 (0 only used, not listed), tags 0, securities 0
Transactions 0 with 0 lines; transfer pairs 0 (0 combined lines split to match); transfers within one account 0
Prices 0 (0 repeated dates); memorized payees 0; source records 0
Review list:
```

A read error partway through an export could similarly leave the importer handling incomplete input.

**Recommendation.** Detect read failures explicitly, reject inappropriate input types and refuse to publish an empty import. Include the input path and reason in the diagnostic.

### 3. High — Unchecked monetary arithmetic

The importer bypasses the checked arithmetic in `Money` when [summing splits and calculating adjustments](../src/core/qif_import.cpp#L376).

```cpp
total += lines.back().cents;
rest.cents = *txn.cents - total;
```

[Investment transfers](../src/core/qif_import.cpp#L422) use `std::llabs(txn.transferCents.value_or(total))`. [Transfer matching](../src/core/qif_import.cpp#L526) negates `t.cents`.

`Money::parse()` accepts the minimum signed 64-bit value. Its positive magnitude cannot be represented by an `int64_t`. Negating it or taking its absolute value invokes undefined behavior. Large split totals and differences can also exceed the representable range.

**Recommendation.** Use checked monetary arithmetic throughout the importer, including transfer matching and adjustments. Reject unrepresentable results with a source-line diagnostic.

### 4. High — Stock split and holdings arithmetic can overflow

[applyShares()](../src/core/balances.cpp#L34) divides before multiplying to reduce the risk of overflow.

```cpp
held = whole * ratioNew
     + (rest * ratioNew + ratioOld / 2) / ratioOld;
```

Both multiplications can still overflow. The schema permits positive ratios large enough to trigger this. Adding half the denominator before integer division also rounds negative fractional holdings incorrectly. For example, a holding of −3 millionths after a 1-for-2 split should round to −2 millionths under a ties-away-from-zero rule. The calculation returns −1.

Other unchecked operations include share accumulation, adding cash to market value and converting potentially out-of-range market values through `std::llround`.

**Recommendation.** Introduce checked fixed-point multiplication and division with explicit rounding rules and range checks. Choose an implementation compatible with Windows and MSVC.

### 5. Medium — Import failures leave database configuration changed

[importQif()](../src/core/qif_import.cpp#L821) raises the cache allowance before the bulk write and restores a fixed value afterward.

```cpp
ledger.database().exec("PRAGMA cache_size = -1048576");
// Bulk ledger write
ledger.database().exec("PRAGMA cache_size = -65536");
```

If the write throws, the connection retains a cache allowance of approximately 1 GiB. The successful path assumes the previous setting was 64 MiB.

**Recommendation.** Capture the original cache setting and restore it through an exception-safe scope guard.

### 6. Medium — Duplicate detection ignores tags

[Importer::duplicates()](../src/core/qif_import.cpp#L636) compares the check number, memo, category, transfer account and amount. It excludes `split_tag` relationships.

Two otherwise identical transactions assigned to different projects, properties or customers can therefore be flagged as possible duplicates.

**Recommendation.** Include an ordered collection of tag IDs for each split. A structured comparison would also avoid collisions caused by delimiter characters in memo text.

### 7. Medium — Validation can overlook malformed report values

[readBalanceReport()](../src/core/validate.cpp#L121) treats an invalid monetary value as a heading and silently skips the row.

```cpp
const auto amount = Money::parse(row[2]);
if (!amount)
    continue;
```

A damaged or unexpectedly formatted report can exclude accounts from validation. An omitted account whose local balance is zero can pass unnoticed. The [portfolio cash parser](../src/core/validate.cpp#L180) also silently ignores unreadable cash amounts.

**Recommendation.** Recognize headings explicitly and report invalid amounts in account rows with their source row numbers.

### 8. Medium — Prototype transaction handling

The prototype ignores the return value of `db_.transaction()` in [autofill](../prototypes/register/registermodel.cpp#L270), [addition](../prototypes/register/registermodel.cpp#L331), [deletion](../prototypes/register/registermodel.cpp#L359) and [split replacement](../prototypes/register/registermodel.cpp#L404).

For example, `setSplits()` deletes existing splits before inserting replacements. If starting the transaction fails, subsequent statements may execute outside the intended transaction or interfere with an existing one.

**Recommendation.** Check every transaction start before modifying data. Prefer an RAII transaction wrapper following the approach used in the core library. This finding is confined to the prototype.

### 9. Low — Locale-specific date handling

[DateEdit](../src/app/dateedit.cpp#L47) derives its display format from `QLocale`. The [core parser](../src/core/dates.cpp#L67) accepts ASCII digits and a limited selection of separators.

Some locale formats include literal characters, directional marks or other separators. The editor can display a date that it cannot parse back.

**Recommendation.** Test round-trip formatting and parsing across supported locales. Fall back to a supported numeric format when necessary.

## Strengths

- Integer cents and checked arithmetic in `Money` provide a strong foundation.
- Ledger rollback and invariant checks centralize financial protections.
- Read-only SQLite snapshots keep inspection queries consistent.
- Staging completed databases before publication reduces the risk of partially written destinations.
- Retained QIF source records and hashes make imports auditable.
- The core library can be tested independently of Qt.
- Schema identification, version checks and pre-upgrade backups protect database migrations.

## Test results

The repository's Docker build and test workflow passed all 11 tests in 3.00 seconds of CTest execution.

```sh
tools/dev/run test
```

| Test | Result |
|---|---|
| Shell | Pass |
| Register prototype | Pass |
| Money | Pass |
| Application startup | Pass |
| Dates | Pass |
| Ledger | Pass |
| Schema | Pass |
| QIF | Pass |
| Import | Pass |
| Tool files | Pass |
| Feed | Pass |

### Regression tests to add

1. Multiple securities held in one investment account.
2. Multiple investment accounts with distinct and shared securities.
3. Failed, partial and empty input reads, verifying that no database is published.
4. Monetary arithmetic at signed integer boundaries.
5. Stock split overflow and negative holdings.
6. Cache restoration after rejected imports.
7. Duplicate transactions distinguished by tags.
8. Malformed account balance and portfolio reports.
9. Prototype writes when a transaction cannot begin.
10. Date formatting and parsing across locales.

## Recommended priority

| Priority | Work |
|---|---|
| P0 — Immediately | Fix investment valuation, add regression tests and independently reconcile multi-security balances. |
| P1 — Before relying on imported financial results | Fix input read failures and checked arithmetic. |
| P2 — Before expanding editing functionality | Improve validation, duplicate detection and transaction handling. |
| P3 — Maintenance | Improve locale handling and exception-safe configuration restoration. |

This review documents the observed behavior. No source fixes were applied.

## Responses

December 17, 2026. Every finding was confirmed against the code and fixed, each with a test that fails without the fix.

| # | Response |
| --- | --- |
| 1 | **Confirmed and fixed.** Introduced by the all-account balances speed-up on December 16: `reset()` clears every parameter, so later lookups had no date. The cache now binds both on every lookup. A new test holds four securities in two accounts sharing one: unpriced first, priced from the table, from an older price with a newer one past the date, and only from a transaction's own price. On the reference file, 2 more accounts now match Quicken's Account Balances report |
| 2 | **Confirmed and fixed.** `readBytes` refuses anything but an ordinary file and a read that fails partway, naming the file and the reason. An import with no accounts or transactions stops before a database is made. `tool_files` tests a folder, an empty file, a prices-only file and a missing file, and that none of them publishes a database |
| 3 | **Confirmed and fixed.** The QIF reader refuses an amount over $10 trillion, reported with its line as an unreadable amount, which also keeps out the lowest 64-bit value. The importer's sums and differences use `Money`'s checked arithmetic |
| 4 | **Confirmed and fixed.** Share counts, splits, cash plus market value and the conversion to cents are checked and throw `std::overflow_error`, in plain C++ that behaves the same under MSVC. Splits round halves away from zero for negative holdings too. Tests: ±3 millionths after a 1-for-2 split give ±2, and an overflowing split is refused |
| 5 | **Confirmed and fixed.** The import restores the connection's own cache size on success and on failure. Tested both ways |
| 6 | **Confirmed and fixed.** The duplicate signature includes each line's tags, and text fields carry their length, so no memo can imitate a field boundary. Tested with purchases alike but for their tag |
| 7 | **Confirmed and fixed.** An unreadable amount stops the Account Balances check with its row number, except the column heading, which starts with the report's date. Unreadable cash does the same in the Portfolio Value report. Both real reports still read fully |
| 8 | **Confirmed and fixed** in the prototype: each write stops if its transaction can't begin |
| 9 | **Confirmed and fixed.** The date field uses the locale's format only if dates written in it read back as the same dates; otherwise ISO. A test covers all 711 locales Qt knows; 130 fall back to ISO |

The sanitizer build passes, and so do the speed tests on Linux and Windows 11. All-account balances at 10× is close to its limit (185–196 ms of 200), as before these fixes; the plan lists the options if it grows.

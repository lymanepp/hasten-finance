# Contributing

How work on Hasten is done, by people or agents. The [documentation list](README.md) says where each topic belongs.

## Privacy

- Never read, copy, quote or commit anything under `private/`, the user's ledgers, or real bank data. Tests and bug reports use made-up data in the same shapes.
- Secrets live only in the OS credential store. Never in files, logs, exception text or app settings.
- App settings hold preferences only. Anything a ledger depends on, such as connection IDs, links and sync state, lives in the ledger.

## Code

- `src/core` never depends on Qt. The app calls the core; it doesn't apply accounting rules itself, and never runs SQL. New queries go in a core function with a test. Existing app-layer SQL is being moved ([#33](https://github.com/lymanepp/hasten-finance/issues/33)).
- Schema changes need a new numbered migration in `src/core/sql/migrations/`, plus the matching `schema.sql`. Never edit a migration that is on `main`.
- Every table the user changes is logged to `change_log`, and records outside deletes, as `feed_link` does in migration 7. Add it to `kLogged` in `src/core/history.cpp`.
- Each user action is one undoable step.
- Downloads never create transactions on their own: only the user's Accept or Match does, or Accept All above the confidence threshold.
- MSVC refuses things GCC accepts, such as `sscanf`. Windows builds treat warnings as errors.

## Branches and merging

- Work on a branch from `main`, one per step. Don't merge into `main` yourself: the reviewer merges after approval.
- Push the branch, so CI runs Linux release, Linux checked, Windows and the financial-data check.
- Before merging, check which branch the shared checkout is on. Merge from a temporary worktree of `main`, and confirm afterwards that `origin/main` moved.

## Tests

- A step isn't done until its tests are written, registered in `tests/CMakeLists.txt` and passing.
- For a review finding, write the failing test first, confirm that it fails, then fix the code and keep the test.
- Probe before calling work done. Try the edge cases a reviewer would: every SQL write form, outside writes, restarts, undo after later changes, reconciled rows, both keyboard schemes. Turn each finding into a test.
- While iterating, run only the affected tests: `tools/dev/run build debug`, then `tools/dev/run ctest --test-dir build/debug -R '<names>' --output-on-failure`, with a 60 s timeout. Run single `shell_test` functions, never the whole GUI suite. GUI tests poll for modal boxes, so a missing answer fails fast.
- At the end, one at a time, because speed tests distort under load: `tools/dev/run test checked`, then `tools/dev/run test release`.
- Check Windows through CI. `tools/dev/run-windows` shares one build folder on the user's machine, so only one thing may use it at a time.

A phase is never complete until its automated tests are written, registered in the test suite and passing. Record the test command and results with the phase review. Manual checks supplement the automated tests.

Run the following from the repository root. Use generated fixtures in the repository. Keep real financial records and trial responses private.

```sh
tools/dev/run test debug
tools/dev/run test checked
tools/dev/run test release
tools/dev/run-windows test
```

The [Windows CI job](../.github/workflows/ci.yml) lists the eight slowest GUI checks. The 60-second CTest timeout covers the complete `shell` suite. Qt records individual durations in `src/app/shell-timing.xml` under the build directory.

After building, run `tools/dev/run ctest --test-dir build/debug -L phase1 --output-on-failure` for the database subset. Use `build/checked` for sanitizers or `build/release` for speed checks.

## Issues

All remaining work is a [GitHub issue](https://github.com/lymanepp/hasten-finance/issues). Give every open issue:

- **Exactly one type label:**
  - `type: bug`: something works wrong;
  - `type: feature`: new or changed behavior;
  - `type: task`: refactoring, tests, CI or cleanup, with no change in behavior;
  - `type: decision`: an open question. Once decided, record the answer in the document that owns the topic, then repurpose the issue as the work the decision leads to (new title, body and type), or close it if nothing is to be built;
  - `type: verification`: a manual or real-data check;
  - `type: docs`: documentation only.
- **One or more area labels:** `area: ledger`, `import`, `register`, `feeds`, `reconcile`, `reports`, `investments`, `release` or `ci`.
- **A milestone:** `Phase 4`–`Phase 7` (see [PLAN.md](PLAN.md#phases); Phase 7 holds everything needed before Quicken is retired), or `After cutover`.

There are no priority labels: the milestone says when, and the order within it is the plan's. Close duplicates and dropped work with GitHub's "not planned" reason.

## Hand-offs

- Instructions and reports go in `docs/TEMP_*.md`. They are never committed.
- A report is short: what was built, choices the docs didn't settle, probe findings, pass counts for each build and CI job, and anything deferred. No logs.
- All remaining work is an [issue](#issues), labelled and given a milestone. Anything deferred, found while probing, or left out of a step gets an issue, never a note or checkbox in `docs/`.
- When work merges, close its issue (`Fixes #N` in the commit), move lasting behavior into the permanent document that owns it, and update `PLAN.md`'s phase status if a phase changed.

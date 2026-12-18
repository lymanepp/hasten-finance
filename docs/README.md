# Documentation

These are Hasten's permanent documents. Each topic has one home: other documents link to it rather than repeat it. CI fails if a committed file in `docs/` isn't listed here, or if a listed file is missing.

| Document | What goes in it | What doesn't |
| --- | --- | --- |
| [README.md](README.md) | This list | Anything else |
| [PLAN.md](PLAN.md) | Phases and steps, with status and test links; readiness checks; risks; open decisions; completed milestones | How things work. Link to the design documents instead |
| [DESIGN.md](DESIGN.md) | Architecture, privacy, platform support, speed budgets | Schema details, screen behavior |
| [DATABASE.md](DATABASE.md) | Tables and the rules the database enforces, numbered decisions, migrations, QIF import and validation, bank-feed linking and matching rules | Screens, keys, plans |
| [SHELL.md](SHELL.md) | What the app does on screen: register, panels, windows, keys, preferences, acceptance checks | Storage rules (link to DATABASE.md) |
| [INVESTMENTS.md](INVESTMENTS.md) | Lots, cost basis, valuation, price providers and their pilot | Non-investment accounting |
| [CONTRIBUTING.md](CONTRIBUTING.md) | How work is done: branches, tests, migrations, privacy, review, merging, handing work to another agent | Product behavior |

The repository's [README](../README.md) covers what Hasten is, how to use and build it, and points here.

## Temporary files

Hand-offs between agents and reviews use `docs/TEMP_*.md`, such as instructions, reports and outside reviews. They are never committed (`.gitignore` excludes them), and are deleted once their work is merged. Anything in one worth keeping moves into the permanent document that owns the topic before the TEMP file is deleted.

## Adding a document

Add a permanent document only when its topic doesn't fit any of the above. Add it to this table in the same commit.

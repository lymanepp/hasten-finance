# Hasten

*Your money, without the wait.*

Hasten is a fast, private, open-source alternative to Quicken for Linux and Windows. It is being built to hold decades of history, work offline, and never make you wait.

> **Development preview.** Ctrl+N starts a transaction, Enter records it and Escape discards the draft. Ctrl+S opens the Split window to add, change or delete a transaction's lines. A payee used before fills in its category and memo, never the amount. Ctrl+Z and Ctrl+Y undo and redo recorded changes. The app reopens the ledger you used last, or shows sample accounts the first time. Use File → New to start a ledger, File → Open to open one, or pick a recent ledger from the File menu. Drag Accounts to either side or choose a docking position under View. Select a transfer and press Ctrl+Shift+X to follow it (also Ctrl+X with View → Keyboard shortcuts → Quicken Standard), then Alt+Left to return.

## Import from Quicken

Choose **File → New…**, name the ledger, choose **My Quicken data** and select your QIF export. New ledgers go in `Documents/Hasten` unless you choose another folder. To compare balances and holdings, also select Quicken’s Account Balances CSV and Portfolio Value tab-separated text report for the same date.

Choose **Import**. Hasten checks the source, transactions and ledger rules, then shows any differences and items for review. Missing reports are listed as skipped. **Back** lets you change files and try again. **Cancel** discards the temporary ledger after the current step.

Choose **Save and open** to keep the new ledger and open it for editing. Report differences require an explicit choice to save. Failed internal checks block saving. Existing ledgers are never overwritten.

### Check imported transfers

Hasten tries exact dates first, then looks up to 10 calendar days either side. A checking payment and a card receipt can have different payees and dates. Both dates stay as entered. A transfer within one account needs no partner.

To check the new pairing rules on an older export, use **File → New…** to import it into a separate ledger. Opening an existing ledger leaves its links unchanged. Run these commands with the same QIF and reports used for that import.

```sh
hasten-tool validate export.qif new.hasten --balances balances.csv --portfolio portfolio.txt --details
hasten-tool report new.hasten --qif export.qif -o review.html
```

Compare **Transfer pairs** with **Transfer pairs with different dates**. Spot-check the `transfer_date_differs` notices, then read the reason for each `unpaired_transfer` or `unknown_account`. The detailed output and HTML contain financial information. Keep them private. See [how transfers are paired](docs/DATABASE.md#pairing-qif-transfers).

## Download from SimpleFIN

With a ledger open, choose **File → Connect to SimpleFIN…** and enter a setup token. Use **Connect Accounts…** to link each bank account, create an account or ignore it. **Download Now** fetches posted transactions. Review them in [Downloaded](docs/SHELL.md#reviewing-downloads) before adding or matching them. Scheduled sync and statement reconciliation are still planned.

## Release scope

- Registers with splits, transfers, categories, tags and payee autofill
- Reconciliation, plus optional automatic downloads through a replaceable aggregator, starting with [SimpleFIN](https://www.simplefin.org/)
- Investment accounts
- Reports on spending, income and net worth
- Your data in a standard SQLite file on your own computer, with CSV export

Start with the [implementation plan](docs/PLAN.md) for current progress, the next milestone and links to the design documents. See [register controls](docs/SHELL.md) for keyboard shortcuts.

## Building

You need CMake 3.22 or later, a C++20 compiler and Qt 6.12, the current long-term release. Linux and Windows use the same Qt release so that they behave the same.

**Linux, in a container (recommended)**

You need only Docker. The build tools and Qt live in a container image, so nothing else is installed on your system. This works on Ubuntu, Kubuntu and WSL2, and windows open on your desktop or through WSLg.

```sh
tools/dev/run test            # build and run the tests (debug)
tools/dev/run test checked    # the same, with memory and undefined-behavior checks
tools/dev/run app release     # build and open the app
tools/dev/run prototype       # build and open the register prototype
tools/dev/run shell           # a shell inside the container
```

On WSL2, the script passes the Windows display scaling to the app, because WSLg draws Linux apps at 100%. Set `QT_SCALE_FACTOR` to override it. The first run builds the image, which takes a few minutes. Build output goes to `build/debug`, `build/release` or `build/checked`.

**Linux, without a container**

Ubuntu's own Qt packages are older than 6.12, so install Qt with [aqtinstall](https://github.com/miurahr/aqtinstall), or with Qt's online installer if you prefer. Use the newest 6.12 patch release.

```sh
sudo apt install build-essential cmake ninja-build pipx libgl1-mesa-dev libxkbcommon-dev
pipx install aqtinstall
aqt install-qt linux desktop 6.12.1 linux_gcc_64 -O ~/Qt
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=$HOME/Qt/6.12.1/gcc_64
cmake --build build
ctest --test-dir build --output-on-failure
./build/src/app/hasten
```

**Windows 11**

Install Microsoft's C++ compiler (MSVC) with the "Desktop development with C++" workload. Any of these works:

- Build Tools for Visual Studio 2026: the compiler without the IDE, for use with VS Code, Qt Creator or the command line
- Visual Studio 2026 Community, if you want its debugger
- Visual Studio 2022, or its Build Tools

The Community license is free for individuals and open-source work, and it also covers Build Tools.

Then install Qt 6.12 (the current long-term release) for MSVC 2022. The 2026 compiler can use it. One way, with [uv](https://docs.astral.sh/uv/) (`winget install -e --id astral-sh.uv`):

```powershell
uvx --from git+https://github.com/miurahr/aqtinstall.git@4c759852b1108cc801d8e24979136b895b5155d4 aqt install-qt windows desktop 6.12.1 win64_msvc2022_64 -O C:\Qt
```

The aqtinstall commit is pinned because its newest release, 3.3.0, can't find Qt 6.12 for Windows. uv needs Git to fetch it. Without Git on Windows, download Qt from WSL instead, using Docker: `docker run --rm -v /mnt/c/Qt:/out python:3.12-slim sh -c "apt-get update && apt-get install -y git && pip install git+https://github.com/miurahr/aqtinstall.git@4c759852b1108cc801d8e24979136b895b5155d4 && aqt install-qt windows desktop 6.12.1 win64_msvc2022_64 -O /out"`. Qt's online installer also works.

**From WSL:** with Build Tools and Qt installed on Windows, `tools/dev/run-windows` builds with MSVC on Windows and opens the program there:

```sh
tools/dev/run-windows test              # build and run the tests on Windows
tools/dev/run-windows prototype         # build and open the register prototype on Windows
tools/dev/run-windows app debug         # a debug build of the app
tools/dev/run-windows deploy            # a folder with the programs and the Qt and MSVC files they need
```

The `deploy` folder, `%LOCALAPPDATA%\hasten-dev\deploy\release`, runs with a double-click and can be copied to another Windows computer. Programs in the build folder need Qt's `bin` folder on the path.

It copies the source to `%LOCALAPPDATA%\hasten-dev\src` and builds in `%LOCALAPPDATA%\hasten-dev\build`, because MSVC is slow and unreliable on `\\wsl$` paths.

**On Windows itself:**

Run these commands from a Developer PowerShell, and change the Qt path to match yours.

```powershell
cmake -S . -B build -A x64 -DCMAKE_PREFIX_PATH=C:\Qt\6.12.0\msvc2022_64
cmake --build build --config Release
$env:PATH = "C:\Qt\6.12.0\msvc2022_64\bin;$env:PATH"
ctest --test-dir build -C Release --output-on-failure
.\build\src\app\Release\hasten.exe
```

Outside the container, add `-DENABLE_SANITIZERS=ON` on Linux to run the tests with memory and undefined-behavior checks.

## Register prototype

`prototypes/register` is a throwaway program for check 4 in the [plan](docs/PLAN.md). It opens a made-up checking account with 7,600 transactions from 1992 to 2026, held in an in-memory database that is rebuilt on every start. Add `--light` or `--dark` to override the system theme.

| Key | Action |
| --- | --- |
| Type, Enter or F2 | Edit the current cell. Enter saves and moves down; Tab moves across |
| In a date | + and - change it by a day; T today; M and H the first and last day of the month; Y and R the first and last day of the year; [ and ] a month back or forward; { and } a year. Pressing M, H, Y or R again keeps going. F4 opens a calendar |
| Typing a date | "5" is the 5th of the month being edited, "12/5" is December 5 of its year, and two-digit years work |
| Ctrl+N | New transaction |
| Ctrl+S, or Enter on "Split" | Edit the split lines |
| Space on Clr, or Ctrl+K | Mark cleared |
| Ctrl+F, Esc | Search, clear the search |
| Ctrl+Delete | Delete the transaction |

Typing a payee you've used before fills in the category and amount from the last time you used it.

## Contributing

See [Contributing](docs/CONTRIBUTING.md) for how work is done, and the [documentation list](docs/README.md) for what each document covers.

**Never commit or attach real financial data,** including QIF files, databases, logs and screenshots. Use made-up data in tests and bug reports.

## License

Hasten is free software under the [GNU General Public License](LICENSE), version 3 or later.

Hasten is not affiliated with or endorsed by Quicken Inc. Quicken is a trademark of its owner.

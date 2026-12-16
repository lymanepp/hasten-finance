# Hasten

*Your money, without the wait.*

Hasten is a fast, private, open-source alternative to Quicken for Linux and Windows. It is being built to hold decades of history, work offline, and never make you wait.

> **Status: just started.** There is nothing to use yet. The program opens an empty window.

## What it will do

- Registers with splits, transfers, categories, tags and payee autofill
- Import from Quicken (QIF)
- Reconciliation, plus optional bank downloads through [SimpleFIN](https://www.simplefin.org/)
- Investment accounts
- Reports on spending, income and net worth
- Your data in a standard SQLite file on your own computer, with CSV export

See the [project plan](docs/PLAN.md) for the design and the order of work.

## Building

You need CMake 3.22 or later, a C++20 compiler and Qt 6.4 or later.

**Ubuntu and Kubuntu**

```sh
sudo apt install build-essential cmake ninja-build qt6-base-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/src/app/hasten
```

**Windows 11**

Install Visual Studio 2022 with C++ support, and Qt 6 for MSVC. Change the Qt path below to match yours.

```powershell
cmake -S . -B build -A x64 -DCMAKE_PREFIX_PATH=C:\Qt\6.8.0\msvc2022_64
cmake --build build --config Release
$env:PATH = "C:\Qt\6.8.0\msvc2022_64\bin;$env:PATH"
ctest --test-dir build -C Release --output-on-failure
.\build\src\app\Release\hasten.exe
```

Add `-DENABLE_SANITIZERS=ON` on Linux to run the tests with memory and undefined-behavior checks.

## Contributing

**Never commit or attach real financial data,** including QIF files, databases, logs and screenshots. Use made-up data in tests and bug reports.

## License

Hasten is free software under the [GNU General Public License](LICENSE), version 3 or later.

Hasten is not affiliated with or endorsed by Quicken Inc. Quicken is a trademark of its owner.

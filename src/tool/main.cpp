// SPDX-License-Identifier: GPL-3.0-or-later
// hasten-tool: import and check data from the command line.
//
//   hasten-tool qif-stats <file.qif> [--problems]
//       Reads a QIF file and prints what it contains as counts only, so the
//       output is safe to share. --problems also lists each problem, which
//       can include text from the file.
//
//   hasten-tool import <file.qif> <new.hasten>
//       Imports a QIF file into a new database and prints counts only.
//
//   hasten-tool validate <file.qif> <file.hasten> [--balances <report.csv>]
//                        [--portfolio <report.txt>] [--details]
//       Checks an import: every record is accounted for, the database's
//       rules hold, balances equal Quicken's Account Balances report, and
//       shares and cash equal its Portfolio Value report (tab-separated).
//       Prints counts only; --details also lists each failure, which names
//       accounts and amounts. Exits 1 if any check fails.
//
//   hasten-tool report <file.hasten> [--qif <file.qif>] [--balances <report.csv>]
//                      [--portfolio <report.txt>] [-o <page.html>]
//       Writes a page to open in a browser for reviewing an import: the
//       checks, each account beside Quicken, and every open review item.
//       It holds financial details; by default it goes next to the database.
#include "core/database.h"
#include "core/ledger.h"
#include "core/qif.h"
#include "core/qif_import.h"
#include "core/sha256.h"
#include "core/validate.h"
#include "files.h"
#include "report.h"

#include <cstdio>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>

namespace qif = core::qif;

namespace {

int qifStats(const std::string& path, bool showProblems)
{
    const qif::File file = qif::parseFile(path);

    std::map<std::string, int> accountTypes, sections, actions, problemKinds;
    int splits = 0, transfers = 0, splitTransfers = 0, tagged = 0, voided = 0, blankPrices = 0, inexactPrices = 0;
    for (const qif::Account& account : file.accounts)
        ++accountTypes[account.type];
    for (const qif::Transaction& txn : file.transactions) {
        ++sections[txn.accountType];
        if (!txn.action.empty())
            ++actions[txn.action];
        splits += static_cast<int>(txn.splits.size());
        transfers += txn.target.isTransfer() ? 1 : 0;
        tagged += txn.target.tag.empty() ? 0 : 1;
        voided += txn.payee.starts_with("**VOID**") ? 1 : 0;
        for (const qif::Split& split : txn.splits) {
            splitTransfers += split.target.isTransfer() ? 1 : 0;
            tagged += split.target.tag.empty() ? 0 : 1;
        }
    }
    std::map<std::string, std::string> typeOf;
    for (const qif::Account& account : file.accounts)
        typeOf[account.name] = account.type;
    std::map<std::string, int> perAccount;
    int mismatched = 0, noAccount = 0;
    for (const qif::Transaction& txn : file.transactions) {
        if (txn.account.empty()) {
            ++noAccount;
            continue;
        }
        ++perAccount[txn.account];
        const std::string& type = typeOf[txn.account];
        const bool investment = type == "Invst" || type == "Port" || type == "401(k)/403(b)";
        if (txn.accountType == "Invst" ? !investment : type != txn.accountType)
            ++mismatched;
    }
    for (const qif::Price& price : file.prices) {
        blankPrices += price.price ? 0 : 1;
        inexactPrices += price.exact ? 0 : 1;
    }
    for (const qif::Problem& problem : file.problems)
        ++problemKinds[problem.kind];

    const auto list = [](const char* title, const std::map<std::string, int>& counts) {
        std::printf("%s:\n", title);
        for (const auto& [name, count] : counts)
            std::printf("  %-22s %8d\n", name.c_str(), count);
    };
    std::printf("Accounts %zu, categories %zu, tags %zu, securities %zu, memorized %zu\n", file.accounts.size(),
                file.categories.size(), file.tags.size(), file.securities.size(), file.memorized.size());
    list("Account types", accountTypes);
    std::printf("Transactions %zu\n", file.transactions.size());
    list("By section", sections);
    std::printf("Accounts with transactions %zu; transactions without an account %d; in a section that doesn't "
                "fit the account's type %d\n",
                perAccount.size(), noAccount, mismatched);
    std::printf("Split lines %d (transfers %d); plain transfers %d; tagged lines %d; voided %d\n", splits,
                splitTransfers, transfers, tagged, voided);
    list("Investment actions", actions);
    std::printf("Prices %zu (blank %d, rounded fractions %d)\n", file.prices.size(), blankPrices, inexactPrices);
    std::printf("Problems %zu\n", file.problems.size());
    for (const auto& [kind, count] : problemKinds)
        std::printf("  %-50s %6d\n", kind.c_str(), count);
    if (showProblems) {
        for (const qif::Problem& problem : file.problems)
            std::printf("  line %d: %s: %s\n", problem.line, problem.kind.c_str(), problem.detail.c_str());
    }
    return 0;
}

int importCommand(const std::string& qifPath, const std::string& dbPath)
{
    if (std::filesystem::exists(dbPath)) {
        std::cerr << "Error: " << dbPath << " already exists. Import into a new file.\n";
        return 1;
    }
    const auto start = std::chrono::steady_clock::now();
    const std::string bytes = readBytes(qifPath);
    const qif::File file = qif::parse(bytes);
    if (file.accounts.empty() && file.transactions.empty()) {
        std::cerr << "Error: " << qifPath << " has no accounts or transactions, so nothing was imported.\n";
        return 1;
    }
    StagedFile staged(dbPath);
    core::ImportResult result;
    try {
        core::Database db(staged.path().string());
        core::Ledger ledger(db);
        result = core::importQif(ledger, file, std::filesystem::path(qifPath).filename().string(),
                                 core::sha256Hex(bytes));
        if (db.queryInt("PRAGMA wal_checkpoint(TRUNCATE)") != 0)
            throw core::DatabaseError("Unable to checkpoint the imported database");
    } catch (const core::RefusedChange& refused) {
        std::map<std::string, int> kinds;
        for (const core::Violation& violation : refused.violations())
            ++kinds[violation.kind];
        std::cerr << "Import refused; nothing was saved. Broken rules:\n";
        for (const auto& [kind, count] : kinds)
            std::fprintf(stderr, "  %-28s %8d\n", kind.c_str(), count);
        return 1;
    }
    staged.publishNewDatabase();
    const auto seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    std::printf("Imported in %.1f s\n", seconds);
    std::printf("Accounts %d (%d marked closed: empty and quiet for a year), categories %d (%d only used, not listed), "
                "tags %d, securities %d\n",
                result.accounts, result.closedAccounts, result.categories, result.unlistedCategories, result.tags,
                result.securities);
    std::printf("Transactions %d with %d lines; transfer pairs %d (%d combined lines split to match); "
                "transfers within one account %d\n",
                result.transactions, result.lines, result.transferPairs, result.combinedTransfers,
                result.selfTransfers);
    std::printf("Prices %d (%d repeated dates); memorized payees %d; source records %d\n", result.prices,
                result.duplicatePrices, result.memorized, result.sourceLines);
    std::printf("Review list:\n");
    for (const auto& [kind, count] : result.review)
        std::printf("  %-28s %8d\n", kind.c_str(), count);
    return 0;
}

int validateCommand(const std::string& qifPath, const std::string& dbPath, const std::string& balancesPath,
                    const std::string& portfolioPath, bool details)
{
    if (!std::filesystem::exists(dbPath)) {
        std::cerr << "Error: " << dbPath << " doesn't exist\n";
        return 1;
    }
    const auto bytes = readBytes(qifPath);
    const qif::File file = qif::parse(bytes);
    core::Database db(dbPath, core::Database::Mode::Inspect);
    core::Ledger ledger(db);
    namespace validate = core::validate;
    std::vector<validate::Check> checks{validate::sourceIdentity(db, bytes), validate::everyRecord(db, file),
                                        validate::rulesHold(ledger)};
    if (!balancesPath.empty())
        checks.push_back(validate::balancesMatch(db, validate::readBalanceReport(readBytes(balancesPath))));
    if (!portfolioPath.empty())
        checks.push_back(validate::holdingsMatch(db, validate::readPortfolioReport(readBytes(portfolioPath))));

    bool passed = true;
    for (std::size_t i = 0; i < checks.size(); ++i) {
        const validate::Check& check = checks[i];
        passed = passed && check.passed;
        std::printf("%zu. %s: %s\n", i + 1, check.name.c_str(), check.passed ? "PASSED" : "FAILED");
        for (const std::string& line : check.summary)
            std::printf("     %s\n", line.c_str());
        if (details) {
            for (const std::string& line : check.details)
                std::printf("     - %s\n", line.c_str());
        } else if (!check.details.empty()) {
            std::printf("     (%zu %s; --details lists them)\n", check.details.size(),
                        check.passed ? "notes" : "failures");
        }
    }
    if (balancesPath.empty())
        std::printf("Balances not checked: give --balances <Account Balances report.csv>\n");
    if (portfolioPath.empty())
        std::printf("Shares not checked: give --portfolio <Portfolio Value report.txt>\n");
    return passed ? 0 : 1;
}

int usage()
{
    std::cerr << "Usage: hasten-tool qif-stats <file.qif> [--problems]\n"
                 "       hasten-tool import <file.qif> <new.hasten>\n"
                 "       hasten-tool validate <file.qif> <file.hasten> [--balances <report.csv>]\n"
                 "                            [--portfolio <report.txt>] [--details]\n"
                 "       hasten-tool report <file.hasten> [--qif <file.qif>] [--balances <report.csv>]\n"
                 "                          [--portfolio <report.txt>] [-o <page.html>]\n";
    return 2;
}

} // namespace

int main(int argc, char* argv[])
{
    try {
        const std::string command = argc > 1 ? argv[1] : "";
        if (command == "qif-stats" && argc >= 3)
            return qifStats(argv[2], argc > 3 && std::string(argv[3]) == "--problems");
        if (command == "import" && argc == 4)
            return importCommand(argv[2], argv[3]);
        if (command == "report" && argc >= 3) {
            std::string qifPath, balances, portfolio, output = std::string(argv[2]) + ".review.html";
            for (int i = 3; i < argc; ++i) {
                const std::string option = argv[i];
                if (i + 1 >= argc)
                    return usage();
                if (option == "--qif")
                    qifPath = argv[++i];
                else if (option == "--balances")
                    balances = argv[++i];
                else if (option == "--portfolio")
                    portfolio = argv[++i];
                else if (option == "-o")
                    output = argv[++i];
                else
                    return usage();
            }
            return reportCommand(argv[2], output, qifPath, balances, portfolio);
        }
        if (command == "validate" && argc >= 4) {
            std::string balances, portfolio;
            bool details = false;
            for (int i = 4; i < argc; ++i) {
                const std::string option = argv[i];
                if (option == "--balances" && i + 1 < argc)
                    balances = argv[++i];
                else if (option == "--portfolio" && i + 1 < argc)
                    portfolio = argv[++i];
                else if (option == "--details")
                    details = true;
                else
                    return usage();
            }
            return validateCommand(argv[2], argv[3], balances, portfolio, details);
        }
        return usage();
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}

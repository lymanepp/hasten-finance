// SPDX-License-Identifier: GPL-3.0-or-later
// hasten-tool: import and check data from the command line.
//
//   hasten-tool qif-stats <file.qif> [--problems]
//       Reads a QIF file and prints what it contains as counts only, so the
//       output is safe to share. --problems also lists each problem, which
//       can include text from the file.
#include "core/qif.h"

#include <cstdio>
#include <exception>
#include <iostream>
#include <map>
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

int usage()
{
    std::cerr << "Usage: hasten-tool qif-stats <file.qif> [--problems]\n";
    return 2;
}

} // namespace

int main(int argc, char* argv[])
{
    try {
        const std::string command = argc > 1 ? argv[1] : "";
        if (command == "qif-stats" && argc >= 3)
            return qifStats(argv[2], argc > 3 && std::string(argv[3]) == "--problems");
        return usage();
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}

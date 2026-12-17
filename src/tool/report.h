// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

// Writes a self-contained HTML page for reviewing an import: what came in,
// the validator's results, each account's balance beside Quicken's, and every
// open review item with its original QIF text. The QIF and the two Quicken
// reports are optional; without them those parts are left out.
int reportCommand(const std::string& dbPath, const std::string& outPath, const std::string& qifPath,
                  const std::string& balancesPath, const std::string& portfolioPath);

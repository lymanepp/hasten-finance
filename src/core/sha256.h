// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>

namespace core {

// The SHA-256 of `data` as 64 lowercase hex digits (FIPS 180-4).
std::string sha256Hex(std::string_view data);

} // namespace core

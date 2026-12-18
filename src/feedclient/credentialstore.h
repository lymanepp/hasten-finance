// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/credential.h"

#include <memory>
#include <string>

namespace feedclient {

// The operating system's credential store: Windows Credential Manager, or
// the Secret Service through libsecret. Where there is none (a Linux build
// without libsecret, or no keyring running), every call throws a
// core::CredentialError saying so: the secret is never kept in a file.
std::shared_ptr<core::CredentialStore> platformCredentialStore(const std::string& name);

} // namespace feedclient

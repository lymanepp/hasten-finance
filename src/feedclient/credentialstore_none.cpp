// SPDX-License-Identifier: GPL-3.0-or-later
// A build with no system credential store to talk to. It refuses plainly; it
// never falls back to keeping the secret in a file.
#include "feedclient/credentialstore.h"

namespace feedclient {
namespace {

[[noreturn]] void unavailable()
{
    throw core::CredentialError(core::CredentialError::Reason::Unavailable,
                                "This build has no system credential store, so the connection can't be kept safely. "
                                "Nothing was stored.");
}

class NoStore final : public core::CredentialStore {
public:
    std::optional<std::string> read() override { unavailable(); }
    void write(const std::string&) override { unavailable(); }
    void remove() override { unavailable(); }
};

} // namespace

std::shared_ptr<core::CredentialStore> platformCredentialStore(const std::string&)
{
    return std::make_shared<NoStore>();
}

} // namespace feedclient

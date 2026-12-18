// SPDX-License-Identifier: GPL-3.0-or-later
// The system's credential store, with a made-up secret under a name that is
// not the real connection's. Skips (77) where no store can be reached.
#include "feedclient/credentialstore.h"

#include <iostream>

int main()
{
    const auto store = feedclient::platformCredentialStore("Hasten/CredentialTest");
    try {
        store->remove();
        if (store->read()) {
            std::cerr << "a removed credential is still there\n";
            return 1;
        }
        const std::string secret = "https://user:p\xC3\xA4ss@beta-bridge.simplefin.org/simplefin"; // Not a real one
        store->write(secret);
        if (store->read() != secret) {
            std::cerr << "the credential didn't read back\n";
            return 1;
        }
        store->write("second");
        if (store->read() != std::string("second")) {
            std::cerr << "the credential wasn't replaced\n";
            return 1;
        }
        store->remove();
        store->remove(); // Removing nothing is fine
        if (store->read()) {
            std::cerr << "the credential wasn't removed\n";
            return 1;
        }
    } catch (const core::CredentialError& error) {
        if (error.reason() == core::CredentialError::Reason::Unavailable) {
            std::cout << "skipped: " << error.what() << "\n";
            return 77;
        }
        std::cerr << "failed: " << error.what() << "\n";
        return 1;
    }
    std::cout << "credential ok\n";
    return 0;
}

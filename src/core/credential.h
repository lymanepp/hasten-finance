// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <optional>
#include <stdexcept>
#include <string>

namespace core {

// A failure of the system's credential store. The message is safe to show:
// it never holds the secret.
class CredentialError : public std::runtime_error {
public:
    enum class Reason { Unavailable, Failed };
    CredentialError(Reason reason, const std::string& message) : std::runtime_error(message), reason_(reason) {}
    Reason reason() const { return reason_; }

private:
    Reason reason_;
};

// Where the one feed secret lives: the operating system's credential store
// (Windows Credential Manager, or the Secret Service through libsecret).
// Never a file, never plain text on disk. Calls block; use them off the UI
// thread.
class CredentialStore {
public:
    virtual ~CredentialStore() = default;
    virtual std::optional<std::string> read() = 0;
    virtual void write(const std::string& secret) = 0;
    virtual void remove() = 0; // Not an error if nothing is stored.
};

} // namespace core

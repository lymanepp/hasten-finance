// SPDX-License-Identifier: GPL-3.0-or-later
// The Secret Service (GNOME Keyring, KWallet and others) through libsecret.
#include "feedclient/credentialstore.h"

#include <libsecret/secret.h>

namespace feedclient {
namespace {

const SecretSchema* schema()
{
    static const SecretSchema value = [] {
        SecretSchema built = {};
        built.name = "org.hasten.Credential";
        built.flags = SECRET_SCHEMA_NONE;
        built.attributes[0].name = "name";
        built.attributes[0].type = SECRET_SCHEMA_ATTRIBUTE_STRING;
        return built;
    }();
    return &value;
}

// The error text is dropped: it can name the service and its paths, never the
// secret, but a fixed message is all anyone needs.
[[noreturn]] void fail(GError* error, const char* what)
{
    if (error)
        g_error_free(error);
    throw core::CredentialError(core::CredentialError::Reason::Unavailable,
                                std::string(what) + " The system's credential store (the Secret Service) isn't available: "
                                "start a keyring such as GNOME Keyring or KWallet and try again.");
}

class SecretStore final : public core::CredentialStore {
public:
    explicit SecretStore(std::string name) : name_(std::move(name)) {}

    std::optional<std::string> read() override
    {
        GError* error = nullptr;
        gchar* password = secret_password_lookup_sync(schema(), nullptr, &error, "name", name_.c_str(), nullptr);
        if (error)
            fail(error, "The credential couldn't be read.");
        if (!password)
            return std::nullopt;
        std::string secret(password);
        secret_password_free(password);
        return secret;
    }

    void write(const std::string& secret) override
    {
        GError* error = nullptr;
        const gboolean ok = secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, name_.c_str(), secret.c_str(), nullptr, &error,
                                                       "name", name_.c_str(), nullptr);
        if (error || !ok)
            fail(error, "The credential couldn't be stored.");
    }

    void remove() override
    {
        GError* error = nullptr;
        secret_password_clear_sync(schema(), nullptr, &error, "name", name_.c_str(), nullptr);
        if (error)
            fail(error, "The credential couldn't be removed.");
    }

private:
    std::string name_;
};

} // namespace

std::shared_ptr<core::CredentialStore> platformCredentialStore(const std::string& name)
{
    return std::make_shared<SecretStore>(name);
}

} // namespace feedclient

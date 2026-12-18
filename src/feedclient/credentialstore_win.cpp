// SPDX-License-Identifier: GPL-3.0-or-later
// Windows Credential Manager, as a generic credential. The secret is stored as
// UTF-16, as tools/feed/credential.ps1 does, so the trial's credential reads.
#include "feedclient/credentialstore.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincred.h>

#include <vector>

namespace feedclient {
namespace {

std::wstring widen(const std::string& text)
{
    if (text.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0)
        throw core::CredentialError(core::CredentialError::Reason::Failed, "Windows Credential Manager couldn't take that text.");
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

std::string narrow(const wchar_t* text, std::size_t length)
{
    if (length == 0)
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), out.data(), size, nullptr, nullptr);
    return out;
}

class WindowsStore final : public core::CredentialStore {
public:
    explicit WindowsStore(std::wstring target) : target_(std::move(target)) {}

    std::optional<std::string> read() override
    {
        PCREDENTIALW credential = nullptr;
        if (!CredReadW(target_.c_str(), CRED_TYPE_GENERIC, 0, &credential)) {
            if (GetLastError() == ERROR_NOT_FOUND)
                return std::nullopt;
            throw core::CredentialError(core::CredentialError::Reason::Failed, "Windows Credential Manager couldn't be read.");
        }
        std::string secret = narrow(reinterpret_cast<const wchar_t*>(credential->CredentialBlob), credential->CredentialBlobSize / sizeof(wchar_t));
        SecureZeroMemory(credential->CredentialBlob, credential->CredentialBlobSize);
        CredFree(credential);
        return secret;
    }

    void write(const std::string& secret) override
    {
        std::wstring wide = widen(secret);
        std::wstring user = L"hasten";
        CREDENTIALW credential = {};
        credential.Type = CRED_TYPE_GENERIC;
        credential.TargetName = const_cast<LPWSTR>(target_.c_str());
        credential.UserName = user.data();
        credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
        credential.CredentialBlobSize = static_cast<DWORD>(wide.size() * sizeof(wchar_t));
        credential.CredentialBlob = reinterpret_cast<LPBYTE>(wide.data());
        const BOOL ok = CredWriteW(&credential, 0);
        SecureZeroMemory(wide.data(), wide.size() * sizeof(wchar_t));
        if (!ok)
            throw core::CredentialError(core::CredentialError::Reason::Failed, "Windows Credential Manager refused the credential.");
    }

    void remove() override
    {
        if (!CredDeleteW(target_.c_str(), CRED_TYPE_GENERIC, 0) && GetLastError() != ERROR_NOT_FOUND)
            throw core::CredentialError(core::CredentialError::Reason::Failed, "Windows Credential Manager couldn't remove the credential.");
    }

private:
    std::wstring target_;
};

} // namespace

std::shared_ptr<core::CredentialStore> platformCredentialStore(const std::string& name)
{
    return std::make_shared<WindowsStore>(widen(name));
}

} // namespace feedclient

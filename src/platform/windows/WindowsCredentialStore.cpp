#include "platform/windows/WindowsCredentialStore.h"

#include <windows.h>
#include <wincred.h>

#include "platform/windows/WinError.h"

namespace st::platform::win {

using st::security::CredentialKey;
using st::security::CredentialListResult;
using st::security::CredentialResult;
using st::security::CredentialStatus;
using st::security::SecureString;

namespace {

bool validKey(const CredentialKey& key) {
    auto ok = [](const std::string& s) {
        return !s.empty() && s.size() <= 256 && s.find('\0') == std::string::npos && s.find('*') == std::string::npos;
    };
    return ok(key.service) && ok(key.account);
}

std::wstring targetName(const CredentialKey& key) { return utf8ToWide(key.service + "/" + key.account); }

CredentialStatus mapError(DWORD code) {
    switch (code) {
        case ERROR_NOT_FOUND: return CredentialStatus::NotFound;
        case ERROR_ACCESS_DENIED:
        case ERROR_NO_SUCH_LOGON_SESSION: return CredentialStatus::AccessDenied;
        case ERROR_INVALID_PARAMETER:
        case ERROR_BAD_USERNAME:
        case ERROR_BUFFER_OVERFLOW: return CredentialStatus::InvalidArgument;
        default: return CredentialStatus::Unavailable;
    }
}

}  // namespace

CredentialStatus WindowsCredentialStore::store(const CredentialKey& key, const SecureString& secret) {
    m_lastError = 0;
    if (!validKey(key) || secret.size() > kMaxSecretBytes) {
        return CredentialStatus::InvalidArgument;
    }
    std::wstring target = targetName(key);
    std::wstring user = utf8ToWide(key.account);
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = target.data();
    credential.UserName = user.data();
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    credential.CredentialBlobSize = static_cast<DWORD>(secret.size());
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(secret.c_str()));
    if (!CredWriteW(&credential, 0)) {
        m_lastError = GetLastError();
        return mapError(m_lastError);
    }
    return CredentialStatus::Ok;
}

CredentialResult WindowsCredentialStore::load(const CredentialKey& key) {
    m_lastError = 0;
    if (!validKey(key)) {
        return {CredentialStatus::InvalidArgument, std::nullopt};
    }
    const std::wstring target = targetName(key);
    PCREDENTIALW credential = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &credential)) {
        m_lastError = GetLastError();
        return {mapError(m_lastError), std::nullopt};
    }
    CredentialResult result;
    result.secret.emplace(std::string_view(reinterpret_cast<const char*>(credential->CredentialBlob), credential->CredentialBlobSize));
    SecureZeroMemory(credential->CredentialBlob, credential->CredentialBlobSize);
    CredFree(credential);
    return result;
}

CredentialStatus WindowsCredentialStore::remove(const CredentialKey& key) {
    m_lastError = 0;
    if (!validKey(key)) {
        return CredentialStatus::InvalidArgument;
    }
    if (!CredDeleteW(targetName(key).c_str(), CRED_TYPE_GENERIC, 0)) {
        m_lastError = GetLastError();
        return mapError(m_lastError);
    }
    return CredentialStatus::Ok;
}

CredentialListResult WindowsCredentialStore::listAccounts(const std::string& service) {
    m_lastError = 0;
    CredentialListResult result;
    if (service.empty() || service.find('*') != std::string::npos) {
        result.status = CredentialStatus::InvalidArgument;
        return result;
    }
    const std::wstring filter = utf8ToWide(service + "/*");
    DWORD count = 0;
    PCREDENTIALW* credentials = nullptr;
    if (!CredEnumerateW(filter.c_str(), 0, &count, &credentials)) {
        m_lastError = GetLastError();
        result.status = m_lastError == ERROR_NOT_FOUND ? CredentialStatus::Ok : mapError(m_lastError);
        return result;
    }
    const std::string prefix = service + "/";
    for (DWORD i = 0; i < count; ++i) {
        if (credentials[i]->Type != CRED_TYPE_GENERIC || credentials[i]->TargetName == nullptr) {
            continue;
        }
        const std::string target = wideToUtf8(credentials[i]->TargetName);
        if (target.rfind(prefix, 0) == 0) {
            result.accounts.push_back(target.substr(prefix.size()));
        }
    }
    CredFree(credentials);
    return result;
}

}  // namespace st::platform::win

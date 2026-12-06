#pragma once

#include "security/CredentialStore.h"

namespace st::platform::win {

/// CredentialStore backed by the Windows Credential Manager (generic credentials).
///
/// Each secret is one CRED_TYPE_GENERIC credential named "<service>/<account>", persisted with
/// CRED_PERSIST_LOCAL_MACHINE: protected by the user's logon (DPAPI), readable only by that user,
/// not roamed to other machines. The blob is the UTF-8 secret; the secret never touches disk in
/// plain form and never passes through logs. Blob size is limited by Windows to 2560 bytes.
class WindowsCredentialStore final : public st::security::CredentialStore {
public:
    static constexpr std::size_t kMaxSecretBytes = 2560;

    st::security::CredentialStatus store(const st::security::CredentialKey& key, const st::security::SecureString& secret) override;
    st::security::CredentialResult load(const st::security::CredentialKey& key) override;
    st::security::CredentialStatus remove(const st::security::CredentialKey& key) override;
    st::security::CredentialListResult listAccounts(const std::string& service) override;

    // Last Windows error code of a failed call (0 when the last call succeeded); for diagnostics only.
    [[nodiscard]] unsigned long lastError() const noexcept { return m_lastError; }

private:
    unsigned long m_lastError = 0;
};

}  // namespace st::platform::win

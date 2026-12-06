#pragma once

#include <map>
#include <mutex>

#include "security/CredentialStore.h"

namespace st::security {

/// Volatile store for tests and for platforms without a native implementation yet.
/// Thread-safe. Failure injection helps test the error paths of its callers.
class InMemoryCredentialStore final : public CredentialStore {
public:
    CredentialStatus store(const CredentialKey& key, const SecureString& secret) override;
    CredentialResult load(const CredentialKey& key) override;
    CredentialStatus remove(const CredentialKey& key) override;
    CredentialListResult listAccounts(const std::string& service) override;

    // Makes every following store()/load()/remove() fail with `status` (Ok = behave normally).
    void failWith(CredentialStatus status) { m_failure = status; }
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] bool contains(const CredentialKey& key) const;

private:
    mutable std::mutex m_mutex;
    std::map<std::pair<std::string, std::string>, std::string> m_secrets;
    CredentialStatus m_failure = CredentialStatus::Ok;
};

}  // namespace st::security

#include "security/InMemoryCredentialStore.h"

namespace st::security {

CredentialStatus InMemoryCredentialStore::store(const CredentialKey& key, const SecureString& secret) {
    std::lock_guard lock(m_mutex);
    if (m_failure != CredentialStatus::Ok) {
        return m_failure;
    }
    if (key.service.empty() || key.account.empty()) {
        return CredentialStatus::InvalidArgument;
    }
    m_secrets[{key.service, key.account}] = std::string(secret.view());
    return CredentialStatus::Ok;
}

CredentialResult InMemoryCredentialStore::load(const CredentialKey& key) {
    std::lock_guard lock(m_mutex);
    if (m_failure != CredentialStatus::Ok) {
        return {m_failure, std::nullopt};
    }
    const auto it = m_secrets.find({key.service, key.account});
    if (it == m_secrets.end()) {
        return {CredentialStatus::NotFound, std::nullopt};
    }
    return {CredentialStatus::Ok, SecureString(it->second)};
}

CredentialStatus InMemoryCredentialStore::remove(const CredentialKey& key) {
    std::lock_guard lock(m_mutex);
    if (m_failure != CredentialStatus::Ok) {
        return m_failure;
    }
    auto it = m_secrets.find({key.service, key.account});
    if (it == m_secrets.end()) {
        return CredentialStatus::NotFound;
    }
    secureZero(it->second.data(), it->second.size());
    m_secrets.erase(it);
    return CredentialStatus::Ok;
}

CredentialListResult InMemoryCredentialStore::listAccounts(const std::string& service) {
    std::lock_guard lock(m_mutex);
    if (m_failure != CredentialStatus::Ok) {
        return {m_failure, {}};
    }
    CredentialListResult result;
    for (const auto& [k, v] : m_secrets) {
        if (k.first == service) {
            result.accounts.push_back(k.second);
        }
    }
    return result;
}

std::size_t InMemoryCredentialStore::size() const {
    std::lock_guard lock(m_mutex);
    return m_secrets.size();
}

bool InMemoryCredentialStore::contains(const CredentialKey& key) const {
    std::lock_guard lock(m_mutex);
    return m_secrets.contains({key.service, key.account});
}

}  // namespace st::security

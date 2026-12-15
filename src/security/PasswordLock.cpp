#include "security/PasswordLock.h"

#include <algorithm>

namespace st::security {

std::shared_ptr<const PasswordLock> PasswordLock::create(const SecureString& password, std::vector<std::uint8_t> salt, SlowHash hash) {
    if (password.empty() || salt.empty() || !hash) return nullptr;
    auto computed = hash(password.view(), salt);
    if (computed.empty()) return nullptr;
    std::shared_ptr<PasswordLock> lock(new PasswordLock);
    lock->m_salt = std::move(salt);
    lock->m_hash = std::move(computed);
    lock->m_slow = std::move(hash);
    return lock;
}

PasswordLock::~PasswordLock() {
    secureZero(m_salt.data(), m_salt.size());
    secureZero(m_hash.data(), m_hash.size());
}

bool PasswordLock::matches(const SecureString& password) const {
    auto computed = m_slow(password.view(), m_salt);
    if (computed.size() != m_hash.size()) return false;  // the hash could not be computed
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < m_hash.size(); ++i) difference = static_cast<std::uint8_t>(difference | (computed[i] ^ m_hash[i]));
    secureZero(computed.data(), computed.size());
    return difference == 0;
}

std::int64_t AttemptLimiter::waitMs() const { return std::max<std::int64_t>(0, m_until - m_clock()); }

void AttemptLimiter::wrong() {
    ++m_wrong;
    if (m_wrong < kFree) return;
    const int step = std::min(m_wrong - kFree, 10);
    m_until = m_clock() + std::min(kLongestWaitMs, kFirstWaitMs << step);
}

void AttemptLimiter::right() {
    m_wrong = 0;
    m_until = 0;
}

}  // namespace st::security

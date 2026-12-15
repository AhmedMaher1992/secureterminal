#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "security/SecureString.h"

namespace st::security {

/// The password of one lock (docs/security/locking.md): a salt and a slow hash, in memory only. It never holds the password,
/// and there is no way to get either out. The hash function comes from the platform.
class PasswordLock {
public:
    using SlowHash = std::function<std::vector<std::uint8_t>(std::string_view password, const std::vector<std::uint8_t>& salt)>;

    /// nullptr when the password or the salt is empty or the hash cannot be computed: then nothing may be locked. Slow.
    [[nodiscard]] static std::shared_ptr<const PasswordLock> create(const SecureString& password, std::vector<std::uint8_t> salt, SlowHash hash);
    ~PasswordLock();
    PasswordLock(const PasswordLock&) = delete;
    PasswordLock& operator=(const PasswordLock&) = delete;

    /// Slow (that is its purpose); safe to call on any thread. Takes the same time wherever the hashes differ.
    [[nodiscard]] bool matches(const SecureString& password) const;

private:
    PasswordLock() = default;
    std::vector<std::uint8_t> m_salt;
    std::vector<std::uint8_t> m_hash;
    SlowHash m_slow;
};

/// How long the next attempt has to wait: three are free, then 5, 10, 20, 40 and from then on 60 seconds. One per program,
/// so that several locks do not multiply the attempts. `clock`: milliseconds that only go forward.
class AttemptLimiter {
public:
    explicit AttemptLimiter(std::function<std::int64_t()> clock) : m_clock(std::move(clock)) {}
    [[nodiscard]] std::int64_t waitMs() const;  // 0: an attempt is allowed now
    void wrong();
    void right();
    [[nodiscard]] int wrongInARow() const noexcept { return m_wrong; }

    static constexpr int kFree = 3;
    static constexpr std::int64_t kFirstWaitMs = 5000;
    static constexpr std::int64_t kLongestWaitMs = 60000;

private:
    std::function<std::int64_t()> m_clock;
    int m_wrong = 0;
    std::int64_t m_until = 0;
};

}  // namespace st::security

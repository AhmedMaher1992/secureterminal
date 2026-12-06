#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace st::security {

// Overwrites memory in a way the optimizer may not remove.
inline void secureZero(void* data, std::size_t size) noexcept {
    volatile unsigned char* p = static_cast<volatile unsigned char*>(data);
    while (size-- > 0) {
        *p++ = 0;
    }
}

// Move-only holder for passwords and passphrases. The buffer is wiped on
// destruction, move-from and clear(), is never printed (no operator<< and the
// debug description is fixed), and is not copyable, so secrets cannot be
// duplicated silently. Constructing from a std::string_view makes one copy; the
// caller is responsible for wiping its own source.
class SecureString {
public:
    SecureString() noexcept = default;
    explicit SecureString(std::string_view value) : m_data(value) {}
    SecureString(const SecureString&) = delete;
    SecureString& operator=(const SecureString&) = delete;
    // Moves copy and then wipe the source: a moved-from std::string may keep the old
    // characters in its small-string buffer, so a plain move would leave a secret behind.
    SecureString(SecureString&& other) noexcept : m_data(other.m_data) { other.clear(); }
    SecureString& operator=(SecureString&& other) noexcept {
        if (this != &other) {
            clear();
            m_data = other.m_data;
            other.clear();
        }
        return *this;
    }
    ~SecureString() { clear(); }

    [[nodiscard]] bool empty() const noexcept { return m_data.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return m_data.size(); }
    // NUL-terminated view for C APIs. Valid until the next mutation.
    [[nodiscard]] const char* c_str() const noexcept { return m_data.c_str(); }
    [[nodiscard]] std::string_view view() const noexcept { return m_data; }

    void clear() noexcept {
        if (!m_data.empty()) {
            secureZero(m_data.data(), m_data.size());
        }
        m_data.clear();
    }

    [[nodiscard]] static const char* description() noexcept { return "<secret>"; }

private:
    std::string m_data;
};

}  // namespace st::security

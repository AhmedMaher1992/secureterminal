#include "platform/windows/PuttyRegistry.h"

#include <windows.h>

namespace st::platform::win {

namespace {

constexpr DWORD kMaxSubkeys = 5000;
constexpr DWORD kMaxChars = 4096;

std::string toUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

class Key {
public:
    Key(HKEY parent, const std::wstring& path) {
        if (RegOpenKeyExW(parent, path.c_str(), 0, KEY_READ, &m_key) != ERROR_SUCCESS) m_key = nullptr;
    }
    ~Key() {
        if (m_key != nullptr) RegCloseKey(m_key);
    }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    [[nodiscard]] HKEY get() const { return m_key; }

private:
    HKEY m_key = nullptr;
};

}  // namespace

std::vector<RegistrySession> readRegistrySessions(void* root, const std::wstring& path, const std::vector<std::string>& names) {
    std::vector<RegistrySession> out;
    const Key sessions(root != nullptr ? static_cast<HKEY>(root) : HKEY_CURRENT_USER, path);
    if (sessions.get() == nullptr) return out;
    for (DWORD i = 0; i < kMaxSubkeys; ++i) {
        wchar_t name[256];
        DWORD length = 256;
        const LSTATUS status = RegEnumKeyExW(sessions.get(), i, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) continue;
        const Key one(sessions.get(), std::wstring(name, length));
        if (one.get() == nullptr) continue;
        RegistrySession s;
        s.key = toUtf8(std::wstring(name, length));
        for (const std::string& wanted : names) {
            const std::wstring wide(wanted.begin(), wanted.end());  // the list holds ASCII names
            DWORD type = 0;
            DWORD number = 0;
            DWORD size = sizeof number;
            if (RegGetValueW(one.get(), nullptr, wide.c_str(), RRF_RT_REG_DWORD, &type, &number, &size) == ERROR_SUCCESS) {
                s.values[wanted] = std::to_string(number);
                continue;
            }
            std::wstring text(kMaxChars, L'\0');
            size = kMaxChars * sizeof(wchar_t);
            if (RegGetValueW(one.get(), nullptr, wide.c_str(), RRF_RT_REG_SZ, &type, text.data(), &size) == ERROR_SUCCESS) {
                text.resize(size / sizeof(wchar_t));
                while (!text.empty() && text.back() == L'\0') text.pop_back();
                s.values[wanted] = toUtf8(text);
            }
        }
        out.push_back(std::move(s));
    }
    return out;
}

}  // namespace st::platform::win

#pragma once

#include <windows.h>

#include <utility>

namespace st::platform::win {

// Sole owner of a Win32 kernel HANDLE. Both nullptr and INVALID_HANDLE_VALUE
// are treated as "no handle" (APIs disagree on which one signals failure), so
// a wrapped value is never closed twice and an invalid value is never closed.
class WinHandle {
public:
    WinHandle() noexcept = default;
    explicit WinHandle(HANDLE handle) noexcept : m_handle(handle) {}
    ~WinHandle() { close(); }

    WinHandle(const WinHandle&) = delete;
    WinHandle& operator=(const WinHandle&) = delete;

    WinHandle(WinHandle&& other) noexcept : m_handle(other.release()) {}
    WinHandle& operator=(WinHandle&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    [[nodiscard]] HANDLE get() const noexcept { return m_handle; }
    [[nodiscard]] bool valid() const noexcept { return isValid(m_handle); }
    explicit operator bool() const noexcept { return valid(); }

    // Gives up ownership without closing.
    [[nodiscard]] HANDLE release() noexcept { return std::exchange(m_handle, nullptr); }

    // Closes the current handle (if any) and takes ownership of `handle`.
    // Resetting to the handle already owned is a no-op, never a close.
    void reset(HANDLE handle = nullptr) noexcept {
        if (handle == m_handle) {
            return;
        }
        close();
        m_handle = handle;
    }

    [[nodiscard]] static bool isValid(HANDLE h) noexcept { return h != nullptr && h != INVALID_HANDLE_VALUE; }

private:
    void close() noexcept {
        if (isValid(m_handle)) {
            ::CloseHandle(m_handle);
        }
        m_handle = nullptr;
    }

    HANDLE m_handle = nullptr;
};

}  // namespace st::platform::win

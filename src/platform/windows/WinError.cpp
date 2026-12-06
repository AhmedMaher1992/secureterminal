#include "platform/windows/WinError.h"

#include <windows.h>

namespace st::platform::win {

std::string WinError::describe() const {
    std::string text = operation + " failed (error " + std::to_string(code);
    if (!message.empty()) {
        text += ": " + message;
    }
    return text + ")";
}

std::string wideToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string formatSystemMessage(unsigned long code) {
    wchar_t* buffer = nullptr;
    const DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                     nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    if (n == 0 || buffer == nullptr) {
        return {};
    }
    std::wstring text(buffer, n);
    ::LocalFree(buffer);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
        text.pop_back();
    }
    return wideToUtf8(text);
}

WinError makeWinError(std::string operation, unsigned long code) {
    return WinError{std::move(operation), code, formatSystemMessage(code)};
}

WinError makeWinErrorFromLastError(std::string operation) { return makeWinError(std::move(operation), ::GetLastError()); }

WinError makeWinErrorFromHresult(std::string operation, long hresult) {
    // HRESULT_FROM_WIN32 values carry the Win32 code in the low word.
    const auto code = static_cast<unsigned long>(hresult);
    const unsigned long win32 = (code & 0xFFFF0000UL) == 0x80070000UL ? (code & 0xFFFFUL) : code;
    WinError e = makeWinError(std::move(operation), win32);
    if (e.message.empty()) {
        e.message = formatSystemMessage(code);
    }
    return e;
}

}  // namespace st::platform::win

#pragma once

#include <string>
#include <string_view>

namespace st::platform::win {

// A failed Windows operation: what was attempted, the error code and the
// system's description. Never shown as a bare number.
struct WinError {
    std::string operation;
    unsigned long code = 0;
    std::string message;

    // e.g. "CreateProcessW failed (error 2: The system cannot find the file specified.)"
    [[nodiscard]] std::string describe() const;
};

// Captures `code` (default: GetLastError()) for `operation`; `detail` is appended to the operation.
[[nodiscard]] WinError makeWinError(std::string operation, unsigned long code);
[[nodiscard]] WinError makeWinErrorFromLastError(std::string operation);
// HRESULT failures (e.g. CreatePseudoConsole) are formatted through the same machinery.
[[nodiscard]] WinError makeWinErrorFromHresult(std::string operation, long hresult);

[[nodiscard]] std::string formatSystemMessage(unsigned long code);
[[nodiscard]] std::string wideToUtf8(std::wstring_view text);
[[nodiscard]] std::wstring utf8ToWide(std::string_view text);

}  // namespace st::platform::win

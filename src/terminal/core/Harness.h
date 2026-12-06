#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "terminal/core/Terminal.h"

namespace st::term {

// Drives a Terminal with scripted input and inspects the result as text.
// Used by unit tests, benchmarks and the in-app demo menu, so terminal behavior
// can be verified without any transport (SSH, ConPTY, ...) or UI.
class TerminalHarness {
public:
    explicit TerminalHarness(int cols = 80, int rows = 24, std::size_t scrollback = 1000);

    [[nodiscard]] Terminal& term() noexcept { return m_terminal; }
    [[nodiscard]] const Terminal& term() const noexcept { return m_terminal; }

    // Feeds raw bytes.
    void feed(std::string_view bytes) { m_terminal.feed(bytes); }
    // Feeds bytes in pieces of `chunk` bytes to exercise sequences split across reads.
    void feedChunked(std::string_view bytes, std::size_t chunk);
    // Feeds a script that uses readable escapes (see decodeScript).
    void feedScript(std::string_view script) { feed(decodeScript(script)); }

    // Expands \e (ESC), \r, \n, \t, \a, \b, \\ and \xHH in a script.
    [[nodiscard]] static std::string decodeScript(std::string_view script);

    // Text of a screen row (trailing blanks removed; wide continuations skipped).
    [[nodiscard]] std::string rowText(int row) const;
    // All screen rows joined by '\n' (trailing blanks removed per row, trailing empty rows kept).
    [[nodiscard]] std::string screenText() const;
    // Text of any line id (history or screen).
    [[nodiscard]] std::string lineText(std::int64_t id) const;
    [[nodiscard]] const Cell& cell(int row, int col) const { return m_terminal.screen().cell(row, col); }

    // Bytes the terminal sent back to the application (DSR/DA replies, ...).
    [[nodiscard]] const std::string& response() const noexcept { return m_response; }
    void clearResponse() { m_response.clear(); }

private:
    Terminal m_terminal;
    std::string m_response;
};

}  // namespace st::term

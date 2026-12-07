#pragma once

#include <string>
#include <string_view>

#include "conn/ConnConfig.h"

namespace st::conn {

/// The byte mapping a raw stream (raw TCP, serial) applies between the terminal and the peer. Pure and stateful only
/// across chunk boundaries (a CR at the end of one received chunk followed by LF in the next is one line end).
class LineMapping {
public:
    explicit LineMapping(LineOptions options = {}) : m_options(options) {}

    /// Keyboard/paste bytes from the terminal -> bytes for the peer. Each CR (what Enter produces) becomes the
    /// configured newline; a CR LF pair the terminal sends (bracketed paste of Windows text) is kept as one newline.
    [[nodiscard]] std::string outgoing(std::string_view data);
    /// Bytes to show locally for typed input when local echo is on (empty otherwise). Enter is echoed as CR LF.
    [[nodiscard]] std::string echo(std::string_view data) const;
    /// Bytes from the peer -> bytes for the terminal (a bare LF becomes CR LF when receiveLfAsCrLf is set).
    [[nodiscard]] std::string incoming(std::string_view data);

    [[nodiscard]] const LineOptions& options() const noexcept { return m_options; }

private:
    LineOptions m_options;
    bool m_lastOutCr = false;
    bool m_lastInCr = false;
};

}  // namespace st::conn

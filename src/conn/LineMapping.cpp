#include "conn/LineMapping.h"

namespace st::conn {

std::string LineMapping::outgoing(std::string_view data) {
    std::string out;
    out.reserve(data.size() + 8);
    for (const char c : data) {
        if (c == '\n' && m_lastOutCr) {
            m_lastOutCr = false;  // CR LF from a paste: the CR already produced the newline
            continue;
        }
        m_lastOutCr = c == '\r';
        if (c != '\r') {
            out += c;
            continue;
        }
        switch (m_options.sendNewline) {
            case NewlineMode::Cr: out += '\r'; break;
            case NewlineMode::CrLf: out += "\r\n"; break;
            case NewlineMode::Lf: out += '\n'; break;
        }
    }
    return out;
}

std::string LineMapping::echo(std::string_view data) const {
    if (!m_options.localEcho) return {};
    std::string out;
    out.reserve(data.size() + 8);
    for (const char c : data) {
        if (c == '\r') {
            out += "\r\n";
        } else if (c == '\n') {
            continue;  // already covered by the CR
        } else if (c == '\x7f' || c == '\b') {
            out += "\b \b";  // erase the character on screen (the peer gets the byte unchanged)
        } else if (static_cast<unsigned char>(c) >= 0x20 || c == '\t') {
            out += c;
        }
        // Other control characters and escape sequences (arrow keys ...) are not echoed: they would move the cursor.
    }
    return out;
}

std::string LineMapping::incoming(std::string_view data) {
    if (!m_options.receiveLfAsCrLf) return std::string(data);
    std::string out;
    out.reserve(data.size() + 16);
    for (const char c : data) {
        if (c == '\n' && !m_lastInCr) out += '\r';
        out += c;
        m_lastInCr = c == '\r';
    }
    return out;
}

}  // namespace st::conn

#include "conn/TelnetProtocol.h"

namespace st::conn::telnet {

TelnetProtocol::TelnetProtocol() = default;

void TelnetProtocol::command(std::uint8_t verb, std::uint8_t option, std::string& reply) {
    ++m_stats.commands;
    // Conservative baseline: no option is enabled. A request to enable is refused; a refusal needs no answer because
    // the option is already off (RFC 854: never acknowledge a mode one is already in, which also prevents loops).
    if (verb == WILL) {
        reply += static_cast<char>(IAC);
        reply += static_cast<char>(DONT);
        reply += static_cast<char>(option);
        ++m_stats.refused;
    } else if (verb == DO) {
        reply += static_cast<char>(IAC);
        reply += static_cast<char>(WONT);
        reply += static_cast<char>(option);
        ++m_stats.refused;
    }
}

void TelnetProtocol::receive(std::string_view in, std::string& terminal, std::string& reply) {
    for (const char ch : in) {
        const auto b = static_cast<std::uint8_t>(ch);
        switch (m_state) {
            case State::Data:
                if (b == IAC) {
                    m_state = State::Iac;
                } else if (b == '\r') {
                    m_state = State::Cr;
                    terminal += '\r';
                } else {
                    terminal += ch;
                }
                break;
            case State::Cr:
                // CR NUL is a bare carriage return; CR LF a newline. The NUL is not shown.
                m_state = State::Data;
                if (b == 0) break;
                if (b == IAC) {
                    m_state = State::Iac;
                    break;
                }
                if (b == '\r') {
                    m_state = State::Cr;
                }
                terminal += ch;
                break;
            case State::Iac:
                m_state = State::Data;
                switch (b) {
                    case IAC: terminal += ch; break;  // an escaped 0xFF data byte
                    case WILL: m_state = State::Will; break;
                    case WONT: m_state = State::Wont; break;
                    case DO: m_state = State::Do; break;
                    case DONT: m_state = State::Dont; break;
                    case SB:
                        m_state = State::Sb;
                        m_sb.clear();
                        break;
                    default: ++m_stats.commands; break;  // NOP, GA, DM, AYT ...: nothing to show
                }
                break;
            case State::Will: m_state = State::Data; command(WILL, b, reply); break;
            case State::Wont: m_state = State::Data; command(WONT, b, reply); break;
            case State::Do: m_state = State::Data; command(DO, b, reply); break;
            case State::Dont: m_state = State::Data; command(DONT, b, reply); break;
            case State::Sb:
                if (b == IAC) {
                    m_state = State::SbIac;
                } else if (m_sb.size() < kMaxSubnegotiation) {
                    m_sb += ch;
                } else {
                    ++m_stats.subnegotiationBytesDropped;
                }
                break;
            case State::SbIac:
                if (b == SE) {
                    m_state = State::Data;  // no option is enabled, so no subnegotiation is acted on
                    m_sb.clear();
                } else if (b == IAC) {
                    m_state = State::Sb;
                    if (m_sb.size() < kMaxSubnegotiation) m_sb += ch;
                } else {
                    m_state = State::Data;  // malformed: IAC x inside SB ends it
                    m_sb.clear();
                }
                break;
        }
    }
}

void TelnetProtocol::send(std::string_view typed, std::string& out) {
    for (const char ch : typed) {
        const auto b = static_cast<std::uint8_t>(ch);
        const bool afterCr = m_lastSentCr;
        m_lastSentCr = ch == '\r';
        if (b == IAC) {
            out += static_cast<char>(IAC);
            out += static_cast<char>(IAC);
        } else if (ch == '\r' || ch == '\n') {
            // Enter is an end of line (RFC 854: CR must be followed by LF or NUL). The LF of a pasted CR LF pair was
            // already sent with the CR; a bare LF (Unix text) is an end of line too.
            if (ch == '\n' && afterCr) continue;
            out += "\r\n";
        } else {
            out += ch;
        }
    }
}

}  // namespace st::conn::telnet

#include "conn/TelnetProtocol.h"

#include <algorithm>

namespace st::conn::telnet {

TelnetProtocol::TelnetProtocol(Settings settings) : m_settings(std::move(settings)) {
    // A terminal type is printable ASCII without spaces (RFC 1091); anything else is replaced by a safe default.
    const auto& t = m_settings.terminalType;
    const bool ok = !t.empty() && t.size() <= 40 && std::all_of(t.begin(), t.end(), [](char c) {
        return c > 0x20 && c < 0x7f;
    });
    if (!ok) m_settings.terminalType = "xterm-256color";
}

void TelnetProtocol::command(std::string& out, std::uint8_t verb, std::uint8_t option) {
    out += static_cast<char>(IAC);
    out += static_cast<char>(verb);
    out += static_cast<char>(option);
}

bool TelnetProtocol::acceptsUs(std::uint8_t option) const noexcept {
    switch (option) {
        case OPT_NAWS:
        case OPT_TTYPE:
        case OPT_SGA:
        case OPT_BINARY: return true;
        case OPT_NEW_ENVIRON: return m_settings.allowNewEnviron;
        default: return false;  // includes ECHO: we never echo for the server
    }
}

bool TelnetProtocol::acceptsHim(std::uint8_t option) const noexcept {
    return option == OPT_ECHO || option == OPT_SGA || option == OPT_BINARY;
}

bool TelnetProtocol::enabled(Side side, std::uint8_t option) const noexcept {
    const Option& o = m_opt[option];
    return (side == Side::Us ? o.us : o.him) == Q::Yes;
}

void TelnetProtocol::start(std::string& reply) {
    request(Side::Him, OPT_SGA, true, reply);
    request(Side::Him, OPT_ECHO, true, reply);
    request(Side::Us, OPT_NAWS, true, reply);
    request(Side::Us, OPT_TTYPE, true, reply);
}

// RFC 1143, "we want to enable/disable" an option.
void TelnetProtocol::request(Side side, std::uint8_t option, bool enable, std::string& reply) {
    Option& o = m_opt[option];
    Q& q = side == Side::Us ? o.us : o.him;
    bool& opposite = side == Side::Us ? o.usOpposite : o.himOpposite;
    const std::uint8_t yes = side == Side::Us ? WILL : DO;
    const std::uint8_t no = side == Side::Us ? WONT : DONT;
    if (enable) {
        switch (q) {
            case Q::No: q = Q::WantYes; command(reply, yes, option); break;
            case Q::Yes: break;
            case Q::WantNo: opposite = true; break;
            case Q::WantYes: opposite = false; break;
        }
    } else {
        switch (q) {
            case Q::No: break;
            case Q::Yes: q = Q::WantNo; command(reply, no, option); break;
            case Q::WantNo: opposite = false; break;
            case Q::WantYes: opposite = true; break;
        }
    }
}

// RFC 1143, receipt of WILL/WONT (him) or DO/DONT (us).
void TelnetProtocol::negotiate(std::uint8_t verb, std::uint8_t option, std::string& reply) {
    ++m_stats.commands;
    Option& o = m_opt[option];
    if (o.frozen) {
        ++m_stats.loopsPrevented;
        return;
    }
    const Side side = verb == WILL || verb == WONT ? Side::Him : Side::Us;
    const bool positive = verb == WILL || verb == DO;
    Q& q = side == Side::Us ? o.us : o.him;
    bool& opposite = side == Side::Us ? o.usOpposite : o.himOpposite;
    const std::uint8_t yes = side == Side::Us ? WILL : DO;
    const std::uint8_t no = side == Side::Us ? WONT : DONT;
    const bool accept = side == Side::Us ? acceptsUs(option) : acceptsHim(option);
    const Q before = q;
    if (positive) {
        switch (q) {
            case Q::No:
                if (accept) {
                    q = Q::Yes;
                    command(reply, yes, option);
                } else {
                    command(reply, no, option);
                    ++m_stats.refused;
                }
                break;
            case Q::Yes: break;
            case Q::WantNo:
                if (opposite) {
                    q = Q::Yes;
                    opposite = false;
                } else {
                    q = Q::No;  // our DONT/WONT was answered with WILL/DO: an error by the peer, the option stays off
                }
                break;
            case Q::WantYes:
                if (opposite) {
                    q = Q::WantNo;
                    opposite = false;
                    command(reply, no, option);
                } else {
                    q = Q::Yes;
                }
                break;
        }
    } else {
        switch (q) {
            case Q::No: break;
            case Q::Yes:
                q = Q::No;
                command(reply, no, option);
                break;
            case Q::WantNo:
                if (opposite) {
                    q = Q::WantYes;
                    opposite = false;
                    command(reply, yes, option);
                } else {
                    q = Q::No;
                }
                break;
            case Q::WantYes:
                q = Q::No;
                opposite = false;
                break;
        }
    }
    const bool wasOn = before == Q::Yes;
    const bool isOn = q == Q::Yes;
    if (wasOn != isOn) {
        if (++o.changes >= kMaxChangesPerOption) o.frozen = true;  // a peer that keeps toggling gets no more answers
        changed(side, option, isOn, reply);
    }
}

void TelnetProtocol::changed(Side side, std::uint8_t option, bool on, std::string& reply) {
    if (side == Side::Us && option == OPT_NAWS && on) sendNaws(reply);  // the server wants the size now
}

void TelnetProtocol::setWindowSize(int columns, int rows, std::string& reply) {
    m_columns = std::clamp(columns, 1, 65535);
    m_rows = std::clamp(rows, 1, 65535);
    if (enabled(Side::Us, OPT_NAWS)) sendNaws(reply);
}

void TelnetProtocol::sendNaws(std::string& reply) {
    auto put = [&reply](int value) {
        for (const int b : {(value >> 8) & 0xFF, value & 0xFF}) {
            reply += static_cast<char>(b);
            if (b == IAC) reply += static_cast<char>(IAC);  // a 255 inside a subnegotiation is doubled
        }
    };
    reply += static_cast<char>(IAC);
    reply += static_cast<char>(SB);
    reply += static_cast<char>(OPT_NAWS);
    put(m_columns);
    put(m_rows);
    reply += static_cast<char>(IAC);
    reply += static_cast<char>(SE);
    ++m_stats.nawsSent;
}

void TelnetProtocol::subnegotiation(std::string& reply) {
    ++m_stats.subnegotiations;
    if (m_sbOverflow || m_sb.size() < 2) return;  // too long (dropped) or empty: ignored
    const auto option = static_cast<std::uint8_t>(m_sb[0]);
    const auto verb = static_cast<std::uint8_t>(m_sb[1]);
    if (option == OPT_TTYPE && verb == SB_SEND && enabled(Side::Us, OPT_TTYPE)) {
        reply += static_cast<char>(IAC);
        reply += static_cast<char>(SB);
        reply += static_cast<char>(OPT_TTYPE);
        reply += static_cast<char>(SB_IS);
        reply += m_settings.terminalType;  // printable ASCII (checked in the constructor): nothing to escape
        reply += static_cast<char>(IAC);
        reply += static_cast<char>(SE);
        ++m_stats.ttypeSent;
    } else if (option == OPT_NEW_ENVIRON && verb == SB_SEND && enabled(Side::Us, OPT_NEW_ENVIRON)) {
        // Allowed explicitly: answer with an empty list. No variable (USER, DISPLAY, ...) ever leaves the machine.
        reply += static_cast<char>(IAC);
        reply += static_cast<char>(SB);
        reply += static_cast<char>(OPT_NEW_ENVIRON);
        reply += static_cast<char>(SB_IS);
        reply += static_cast<char>(IAC);
        reply += static_cast<char>(SE);
    }
    // Everything else (including subnegotiations of options that are not enabled) is ignored.
}

void TelnetProtocol::receive(std::string_view in, std::string& terminal, std::string& reply) {
    const bool binaryIn = enabled(Side::Him, OPT_BINARY);
    for (const char ch : in) {
        const auto b = static_cast<std::uint8_t>(ch);
        switch (m_state) {
            case State::Data:
                if (b == IAC) {
                    m_state = State::Iac;
                } else if (b == '\r' && !enabled(Side::Him, OPT_BINARY)) {
                    m_state = State::Cr;
                    terminal += '\r';
                } else {
                    terminal += ch;
                }
                break;
            case State::Cr:
                // NVT: CR NUL is a bare carriage return, CR LF a newline. The NUL is not shown.
                m_state = State::Data;
                if (b == 0) break;
                if (b == IAC) {
                    m_state = State::Iac;
                    break;
                }
                if (b == '\r') m_state = State::Cr;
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
                        m_sbOverflow = false;
                        break;
                    default: ++m_stats.commands; break;  // NOP, GA, DM, AYT, BRK ...: nothing to show
                }
                break;
            case State::Will: m_state = State::Data; negotiate(WILL, b, reply); break;
            case State::Wont: m_state = State::Data; negotiate(WONT, b, reply); break;
            case State::Do: m_state = State::Data; negotiate(DO, b, reply); break;
            case State::Dont: m_state = State::Data; negotiate(DONT, b, reply); break;
            case State::Sb:
                if (b == IAC) {
                    m_state = State::SbIac;
                } else if (m_sb.size() < kMaxSubnegotiation) {
                    m_sb += ch;
                } else {
                    m_sbOverflow = true;
                    ++m_stats.subnegotiationBytesDropped;
                }
                break;
            case State::SbIac:
                if (b == SE) {
                    m_state = State::Data;
                    subnegotiation(reply);
                    m_sb.clear();
                } else if (b == IAC) {
                    m_state = State::Sb;
                    if (m_sb.size() < kMaxSubnegotiation) m_sb += ch;
                    else {
                        m_sbOverflow = true;
                        ++m_stats.subnegotiationBytesDropped;
                    }
                } else {
                    // Malformed (IAC x inside SB): the subnegotiation ends unprocessed; x is read as a command byte.
                    m_sb.clear();
                    m_state = State::Iac;
                    const char again = ch;
                    receive(std::string_view(&again, 1), terminal, reply);
                }
                break;
        }
    }
    (void)binaryIn;
}

void TelnetProtocol::send(std::string_view typed, std::string& out) {
    const bool binaryOut = enabled(Side::Us, OPT_BINARY);
    for (const char ch : typed) {
        const auto b = static_cast<std::uint8_t>(ch);
        const bool afterCr = m_lastSentCr;
        m_lastSentCr = ch == '\r';
        if (b == IAC) {
            out += static_cast<char>(IAC);
            out += static_cast<char>(IAC);
        } else if (binaryOut) {
            out += ch;  // binary transmission: bytes as typed (Enter is a plain CR)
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

void TelnetProtocol::sendBinary(std::string_view data, std::string& out) {
    const bool binaryOut = enabled(Side::Us, OPT_BINARY);
    out.reserve(out.size() + data.size() + data.size() / 64 + 16);
    for (const char ch : data) {
        const auto b = static_cast<std::uint8_t>(ch);
        out += ch;
        if (b == IAC) {
            out += ch;  // IAC IAC: one data byte 255
        } else if (ch == '\r' && !binaryOut) {
            out += '\0';  // NVT: a CR that is not an end of line is CR NUL; the server turns it back into one CR
        }
    }
    m_lastSentCr = false;
}

}  // namespace st::conn::telnet

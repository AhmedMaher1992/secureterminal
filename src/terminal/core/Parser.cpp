#include "terminal/core/Parser.h"

namespace st::term {

namespace {
constexpr char32_t kReplacement = 0xFFFD;

bool isC0(std::uint8_t b) noexcept { return b < 0x20; }
}  // namespace

void Parser::reset() noexcept {
    m_state = State::Ground;
    m_utf8Remaining = 0;
    clearSequence();
    m_string.clear();
    m_stringOverflow = false;
}

void Parser::clearSequence() noexcept {
    m_params = CsiParams{};
    m_current = 0;
    m_currentValid = false;
    m_sawSeparator = false;
    m_intermediates.clear();
}

void Parser::enterEscape() noexcept {
    clearSequence();
    m_state = State::Escape;
}

void Parser::feed(const std::uint8_t* data, std::size_t length) {
    std::size_t i = 0;
    while (i < length) {
        if (m_state == State::Ground && m_utf8Remaining == 0) {
            // Fast path: hand a whole run of printable ASCII to the sink at once.
            std::size_t j = i;
            while (j < length && data[j] >= 0x20 && data[j] < 0x7F) {
                ++j;
            }
            if (j > i) {
                m_sink.printAscii(reinterpret_cast<const char*>(data + i), j - i);
                i = j;
                continue;
            }
        }
        handleByte(data[i]);
        ++i;
    }
}

void Parser::flushInvalidUtf8() {
    m_utf8Remaining = 0;
    m_sink.print(kReplacement);
}

void Parser::groundByte(std::uint8_t b) {
    if (m_utf8Remaining > 0) {
        if ((b & 0xC0) == 0x80) {
            m_utf8Value = (m_utf8Value << 6) | (b & 0x3F);
            if (--m_utf8Remaining == 0) {
                const char32_t v = m_utf8Value;
                const bool overlong = (m_utf8Length == 2 && v < 0x80) ||
                                      (m_utf8Length == 3 && v < 0x800) ||
                                      (m_utf8Length == 4 && v < 0x10000);
                const bool invalid = overlong || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF);
                m_sink.print(invalid ? kReplacement : v);
            }
            return;
        }
        // Truncated sequence: report it, then process this byte afresh.
        flushInvalidUtf8();
    }

    if (b < 0x80) {
        if (b >= 0x20 && b < 0x7F) {
            m_sink.printAscii(reinterpret_cast<const char*>(&b), 1);
        } else if (b == 0x1B) {
            enterEscape();
        } else if (b != 0x7F) {
            m_sink.execute(b);
        }
        return;
    }
    if (b >= 0xC2 && b <= 0xDF) {
        m_utf8Remaining = 1;
        m_utf8Length = 2;
        m_utf8Value = b & 0x1F;
    } else if (b >= 0xE0 && b <= 0xEF) {
        m_utf8Remaining = 2;
        m_utf8Length = 3;
        m_utf8Value = b & 0x0F;
    } else if (b >= 0xF0 && b <= 0xF4) {
        m_utf8Remaining = 3;
        m_utf8Length = 4;
        m_utf8Value = b & 0x07;
    } else {
        m_sink.print(kReplacement);
    }
}

void Parser::paramDigit(std::uint8_t b) noexcept {
    m_currentValid = true;
    m_current = m_current * 10 + (b - '0');
    if (m_current > CsiParams::kMaxValue) {
        m_current = CsiParams::kMaxValue;
    }
}

void Parser::paramSeparator(bool colon) noexcept {
    if (m_params.count < CsiParams::kMaxParams) {
        m_params.values[m_params.count] = m_currentValid ? m_current : -1;
        ++m_params.count;
        if (colon) {
            // The *next* parameter is a sub-parameter of this one.
            if (m_params.count < CsiParams::kMaxParams) {
                m_params.colonMask |= 1U << m_params.count;
            }
        }
    }
    m_current = 0;
    m_currentValid = false;
    m_sawSeparator = true;
}

void Parser::finishParams() noexcept {
    if ((m_currentValid || m_sawSeparator) && m_params.count < CsiParams::kMaxParams) {
        m_params.values[m_params.count] = m_currentValid ? m_current : -1;
        ++m_params.count;
    }
}

void Parser::dispatchCsi(char finalByte) {
    finishParams();
    m_params.intermediate = m_intermediates.empty() ? '\0' : m_intermediates.back();
    m_sink.csi(m_params, finalByte);
    m_state = State::Ground;
}

void Parser::endStringState() {
    if (m_stringKind == State::OscString) {
        if (!m_stringOverflow) {
            m_sink.osc(m_string);
        }
    } else if (m_stringKind == State::DcsString) {
        if (!m_stringOverflow) {
            m_sink.dcs(m_string);
        }
    }
    m_string.clear();
    m_stringOverflow = false;
}

void Parser::handleByte(std::uint8_t b) {
    if (m_state == State::Ground) {
        groundByte(b);
        return;
    }

    // CAN and SUB abort any sequence.
    if (b == 0x18 || b == 0x1A) {
        if (m_state == State::OscString || m_state == State::DcsString ||
            m_state == State::SosPmApcString) {
            m_string.clear();
            m_stringOverflow = false;
        }
        m_state = State::Ground;
        return;
    }

    switch (m_state) {
        case State::Escape:
            if (b == 0x1B) {
                enterEscape();
            } else if (isC0(b)) {
                m_sink.execute(b);
            } else if (b <= 0x2F) {
                m_intermediates.push_back(static_cast<char>(b));
                m_state = State::EscapeIntermediate;
            } else if (b == '[') {
                clearSequence();
                m_state = State::CsiEntry;
            } else if (b == ']') {
                m_string.clear();
                m_stringOverflow = false;
                m_stringKind = State::OscString;
                m_state = State::OscString;
            } else if (b == 'P') {
                m_string.clear();
                m_stringOverflow = false;
                m_stringKind = State::DcsString;
                m_state = State::DcsString;
            } else if (b == 'X' || b == '^' || b == '_') {
                m_string.clear();
                m_stringOverflow = false;
                m_stringKind = State::SosPmApcString;
                m_state = State::SosPmApcString;
            } else if (b >= 0x30 && b <= 0x7E) {
                m_sink.esc(m_intermediates, static_cast<char>(b));
                m_state = State::Ground;
            } else if (b >= 0x80) {
                m_state = State::Ground;
                groundByte(b);
            }
            break;

        case State::EscapeIntermediate:
            if (b == 0x1B) {
                enterEscape();
            } else if (isC0(b)) {
                m_sink.execute(b);
            } else if (b <= 0x2F) {
                if (m_intermediates.size() < 4) {
                    m_intermediates.push_back(static_cast<char>(b));
                }
            } else if (b >= 0x30 && b <= 0x7E) {
                m_sink.esc(m_intermediates, static_cast<char>(b));
                m_state = State::Ground;
            } else if (b >= 0x80) {
                m_state = State::Ground;
                groundByte(b);
            }
            break;

        case State::CsiEntry:
        case State::CsiParam:
        case State::CsiIntermediate:
        case State::CsiIgnore:
            if (b == 0x1B) {
                enterEscape();
            } else if (isC0(b)) {
                m_sink.execute(b);
            } else if (b >= 0x80) {
                m_state = State::Ground;
                groundByte(b);
            } else if (b >= 0x40 && b <= 0x7E) {
                if (m_state == State::CsiIgnore) {
                    m_state = State::Ground;
                } else {
                    dispatchCsi(static_cast<char>(b));
                }
            } else if (b == 0x7F) {
                // ignored
            } else if (b >= 0x20 && b <= 0x2F) {
                if (m_state != State::CsiIgnore) {
                    if (m_intermediates.size() < 4) {
                        m_intermediates.push_back(static_cast<char>(b));
                    }
                    m_state = State::CsiIntermediate;
                }
            } else if (b >= 0x30 && b <= 0x3F) {
                if (m_state == State::CsiIntermediate) {
                    m_state = State::CsiIgnore;
                } else if (b >= 0x3C) {
                    if (m_state == State::CsiEntry) {
                        m_params.prefix = static_cast<char>(b);
                        m_state = State::CsiParam;
                    } else if (m_state == State::CsiParam) {
                        m_state = State::CsiIgnore;
                    }
                } else {
                    m_state = (m_state == State::CsiIgnore) ? State::CsiIgnore : State::CsiParam;
                    if (m_state == State::CsiParam) {
                        if (b <= '9' && b >= '0') {
                            paramDigit(b);
                        } else if (b == ';') {
                            paramSeparator(false);
                        } else if (b == ':') {
                            paramSeparator(true);
                        }
                    }
                }
            }
            break;

        case State::OscString:
            if (b == 0x07) {
                endStringState();
                m_state = State::Ground;
            } else if (b == 0x1B) {
                endStringState();
                enterEscape();
            } else if (b >= 0x20) {
                if (m_string.size() < kMaxOscLength) {
                    m_string.push_back(static_cast<char>(b));
                } else {
                    m_stringOverflow = true;
                }
            }
            break;

        case State::DcsString:
        case State::SosPmApcString:
            if (b == 0x1B) {
                endStringState();
                enterEscape();
            } else if (b >= 0x20 || b == '\t' || b == '\n' || b == '\r') {
                if (m_stringKind == State::DcsString && m_string.size() < kMaxDcsLength) {
                    m_string.push_back(static_cast<char>(b));
                } else if (m_stringKind == State::DcsString) {
                    m_stringOverflow = true;
                }
            }
            break;

        case State::Ground:
            break;
    }
}

}  // namespace st::term

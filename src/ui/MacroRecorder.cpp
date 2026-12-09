#include "ui/MacroRecorder.h"

namespace st::ui {

using st::sessions::MacroStep;
using st::sessions::MacroStepKind;

namespace {

// Final byte (and parameter) of a CSI or SS3 sequence -> key name, as the terminal's key encoder produces them.
std::string csiKey(char final, const std::string& params) {
    if (final != '~' && !params.empty()) return "";  // a key with modifiers (ESC[1;5A): no key name, left out
    switch (final) {
        case 'A': return "Up";
        case 'B': return "Down";
        case 'C': return "Right";
        case 'D': return "Left";
        case 'H': return "Home";
        case 'F': return "End";
        case 'P': return "F1";
        case 'Q': return "F2";
        case 'R': return "F3";
        case 'S': return "F4";
        case 'Z': return "";  // Shift+Tab has no key name
        case '~': {
            static const std::pair<const char*, const char*> tilde[] = {
                {"1", "Home"}, {"2", "Insert"}, {"3", "Delete"}, {"4", "End"},  {"5", "PageUp"}, {"6", "PageDown"},
                {"15", "F5"},  {"17", "F6"},    {"18", "F7"},    {"19", "F8"},  {"20", "F9"},    {"21", "F10"},
                {"23", "F11"}, {"24", "F12"},
            };
            for (const auto& [p, name] : tilde) {
                if (params == p) return name;
            }
            return "";
        }
        default: return "";
    }
}

// Removes the last UTF-8 code point.
void popCodePoint(std::string& s) {
    while (!s.empty()) {
        const auto c = static_cast<unsigned char>(s.back());
        s.pop_back();
        if ((c & 0xC0) != 0x80) break;  // not a continuation byte: the code point started here
    }
}

}  // namespace

void MacroRecorder::push(MacroStep step) {
    if (m_steps.size() >= st::sessions::kMaxMacroSteps) {
        m_full = true;
        return;
    }
    m_steps.push_back(std::move(step));
}

void MacroRecorder::flushText(bool enter) {
    if (!m_text.empty()) {
        MacroStep s;
        s.kind = MacroStepKind::SendText;
        s.text = std::move(m_text);
        s.appendEnter = enter;
        push(std::move(s));
        m_text.clear();
    } else if (enter) {
        key("Enter");
    }
}

void MacroRecorder::key(const std::string& name) {
    MacroStep s;
    s.kind = MacroStepKind::SendKey;
    s.text = name;
    push(std::move(s));
}

void MacroRecorder::typed(const QByteArray& bytes, bool atSecretPrompt) {
    if (atSecretPrompt) {
        // Dropped before it is stored anywhere; one answer to one prompt counts once.
        if (!m_inSecret) ++m_skipped;
        m_inSecret = true;
        return;
    }
    m_inSecret = false;
    for (qsizetype i = 0; i < bytes.size(); ++i) {
        const auto c = static_cast<unsigned char>(bytes[i]);
        if (c == 0x1b) {
            if (i + 1 < bytes.size() && (bytes[i + 1] == '[' || bytes[i + 1] == 'O')) {
                qsizetype j = i + 2;
                std::string params;
                while (j < bytes.size() && ((bytes[j] >= '0' && bytes[j] <= '9') || bytes[j] == ';')) params += bytes[j++];
                if (j < bytes.size()) {
                    const std::string name = csiKey(bytes[j], params);
                    flushText(false);
                    if (name.empty()) ++m_unknown;
                    else key(name);
                    i = j;
                    continue;
                }
                ++m_unknown;  // an incomplete sequence: left out
                break;
            }
            if (i + 1 < bytes.size()) {
                ++m_unknown;  // Alt+key (ESC prefix): no key name
                ++i;
                continue;
            }
            flushText(false);
            key("Escape");
        } else if (c == '\r' || c == '\n') {
            flushText(true);
        } else if (c == '\t') {
            flushText(false);
            key("Tab");
        } else if (c == 0x7f || c == 0x08) {
            if (!m_text.empty()) popCodePoint(m_text);  // editing what is being typed, not a key of its own
            else key("Backspace");
        } else if (c >= 0x01 && c <= 0x1a) {
            flushText(false);
            key(std::string("Ctrl+") + static_cast<char>('A' + c - 1));
        } else if (c == 0x1c || c == 0x1d) {
            flushText(false);
            key(c == 0x1c ? "Ctrl+\\" : "Ctrl+]");
        } else if (c < 0x20) {
            ++m_unknown;
        } else {
            if (m_text.size() >= st::sessions::kMaxMacroText) flushText(false);
            m_text.push_back(static_cast<char>(c));
        }
    }
}

void MacroRecorder::pasted(const QString& text, bool atSecretPrompt) {
    if (atSecretPrompt) {
        if (!m_inSecret) ++m_skipped;
        m_inSecret = true;
        return;
    }
    m_inSecret = false;
    const std::string utf8 = text.toStdString();
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        const auto c = static_cast<unsigned char>(utf8[i]);
        if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < utf8.size() && utf8[i + 1] == '\n') ++i;
            flushText(true);
        } else if ((c < 0x20 && c != '\t') || c == 0x7f) {
            ++m_unknown;
        } else {
            if (m_text.size() >= st::sessions::kMaxMacroText) flushText(false);
            m_text.push_back(static_cast<char>(c));
        }
    }
}

std::vector<MacroStep> MacroRecorder::steps() const {
    std::vector<MacroStep> out = m_steps;
    if (!m_text.empty() && out.size() < st::sessions::kMaxMacroSteps) {
        MacroStep s;
        s.kind = MacroStepKind::SendText;
        s.text = m_text;
        out.push_back(std::move(s));
    }
    return out;
}

}  // namespace st::ui

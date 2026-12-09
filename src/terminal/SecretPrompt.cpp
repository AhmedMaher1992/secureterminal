#include "terminal/SecretPrompt.h"

#include <array>
#include <string>

namespace st::terminal {

namespace {

bool isBlank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0'; }

std::string lowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool endsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

// The line ends with one of these words followed by ':' (blanks between allowed: "Mot de passe :"). Short words
// must stand alone ("PIN:" but not "spin:"); the others may be part of a longer word ("NewPassword:").
struct SecretWord {
    std::string_view word;
    bool wholeWord;
};
constexpr std::array kSecretWords{
    SecretWord{"password", false},          SecretWord{"passphrase", false},        SecretWord{"passcode", false},
    SecretWord{"pin", true},                SecretWord{"otp", true},                SecretWord{"verification code", false},
    SecretWord{"one-time code", false},     SecretWord{"one-time password", false}, SecretWord{"security code", false},
    SecretWord{"authentication code", false}, SecretWord{"token code", false},
    // Common translations of "password" (ASCII-lowered; the UTF-8 bytes of other letters are compared as they are).
    SecretWord{"passwort", false},          SecretWord{"kennwort", false},          SecretWord{"mot de passe", false},
    SecretWord{"contrase\xc3\xb1" "a", false}, SecretWord{"senha", false}, SecretWord{"wachtwoord", false},
    SecretWord{"parola", true},             SecretWord{"has\xc5\x82" "o", true},
};

// "... <word> for <something>:" ("[sudo] password for alice:", "Enter passphrase for key '...':", "Enter PIN for 'x':").
constexpr std::array kForWords{std::string_view("password for "), std::string_view("passphrase for "),
                               std::string_view("pin for ")};

}  // namespace

bool looksLikeSecretPrompt(std::string_view cursorLine) {
    while (!cursorLine.empty() && isBlank(cursorLine.back())) cursorLine.remove_suffix(1);
    while (!cursorLine.empty() && isBlank(cursorLine.front())) cursorLine.remove_prefix(1);
    if (cursorLine.size() > 256) cursorLine = cursorLine.substr(cursorLine.size() - 256);
    if (cursorLine.empty() || cursorLine.back() != ':') return false;
    const std::string line = lowerAscii(cursorLine);
    std::string_view head(line);
    head.remove_suffix(1);  // the ':'
    while (!head.empty() && isBlank(head.back())) head.remove_suffix(1);
    for (const auto& [word, wholeWord] : kSecretWords) {
        if (!endsWith(head, word)) continue;
        const std::size_t before = head.size() - word.size();
        if (before == 0 || !wholeWord) return true;
        const char c = head[before - 1];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return true;
    }
    for (const auto word : kForWords) {
        const std::size_t at = line.find(word);
        if (at == std::string::npos) continue;
        if (at == 0) return true;
        const char c = line[at - 1];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return true;
    }
    return false;
}

bool endsSecretAnswer(std::string_view input) {
    for (const char c : input) {
        if (c == '\r' || c == '\n' || c == '\x03' || c == '\x04') return true;
    }
    return input.find("\x1bOM") != std::string_view::npos;
}

}  // namespace st::terminal

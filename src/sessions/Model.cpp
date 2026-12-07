#include "sessions/Model.h"

#include <random>

namespace st::sessions {

Id newId() {
    std::random_device rd;  // MSVC: rand_s (system CSPRNG)
    std::uint32_t w[4] = {rd(), rd(), rd(), rd()};
    w[1] = (w[1] & 0xFFFF0FFFu) | 0x00004000u;  // version 4
    w[2] = (w[2] & 0x3FFFFFFFu) | 0x80000000u;  // variant 10xx
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(36);
    for (int i = 0; i < 16; ++i) {
        const std::uint32_t byte = (w[i / 4] >> (8 * (3 - i % 4))) & 0xFFu;
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            out += '-';
        }
        out += hex[byte >> 4];
        out += hex[byte & 0xF];
    }
    return out;
}

bool isValidId(const std::string& id) {
    if (id.size() != 36) {
        return false;
    }
    for (std::size_t i = 0; i < id.size(); ++i) {
        const char c = id[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

const char* toDb(Protocol v) noexcept { return v == Protocol::Ssh ? "ssh" : "local"; }

const char* toDb(SshAuthMethod v) noexcept {
    switch (v) {
        case SshAuthMethod::Automatic: return "automatic";
        case SshAuthMethod::Password: return "password";
        case SshAuthMethod::PublicKey: return "publickey";
        case SshAuthMethod::KeyboardInteractive: return "keyboard-interactive";
        case SshAuthMethod::Agent: return "agent";
    }
    return "automatic";
}

const char* toDb(KnownHostPolicy v) noexcept {
    switch (v) {
        case KnownHostPolicy::Ask: return "ask";
        case KnownHostPolicy::AcceptNew: return "accept-new";
        case KnownHostPolicy::Strict: return "strict";
    }
    return "ask";
}

const char* toDb(LocalShellKind v) noexcept {
    switch (v) {
        case LocalShellKind::Default: return "default";
        case LocalShellKind::Cmd: return "cmd";
        case LocalShellKind::WindowsPowerShell: return "powershell";
        case LocalShellKind::PowerShell: return "pwsh";
        case LocalShellKind::Custom: return "custom";
    }
    return "default";
}

const char* toDb(WorkingDirMode v) noexcept {
    switch (v) {
        case WorkingDirMode::Home: return "home";
        case WorkingDirMode::Configured: return "configured";
        case WorkingDirMode::Inherit: return "inherit";
    }
    return "home";
}

const char* toDb(CredentialKind v) noexcept { return v == CredentialKind::Password ? "password" : "passphrase"; }
const char* toDb(ColorScheme v) noexcept {
    switch (v) {
        case ColorScheme::Dark: return "dark";
        case ColorScheme::Light: return "light";
        case ColorScheme::SolarizedDark: return "solarized-dark";
        case ColorScheme::SolarizedLight: return "solarized-light";
        case ColorScheme::HighContrast: return "high-contrast";
        case ColorScheme::Custom: return "custom";
    }
    return "dark";
}

const char* toDb(CursorShape v) noexcept {
    switch (v) {
        case CursorShape::Block: return "block";
        case CursorShape::Underline: return "underline";
        case CursorShape::Bar: return "bar";
    }
    return "block";
}

const char* toDb(BellMode v) noexcept {
    switch (v) {
        case BellMode::None: return "none";
        case BellMode::Visual: return "visual";
        case BellMode::Audible: return "audible";
    }
    return "visual";
}

const char* toDb(LogFormat v) noexcept { return v == LogFormat::PlainText ? "plain" : "raw"; }
const char* toDb(LogonSendKind v) noexcept { return v == LogonSendKind::SavedSecret ? "secret" : "text"; }

bool isSupportedTerminalType(const std::string& term) noexcept {
    for (const char* t : kTerminalTypes) {
        if (term == t) return true;
    }
    return false;
}

std::optional<CustomPalette> parseCustomPalette(const std::string& text) {
    CustomPalette out{};
    std::size_t pos = 0;
    for (int i = 0; i < kCustomPaletteSize; ++i) {
        if (i > 0) {
            if (pos >= text.size() || text[pos] != ',') return std::nullopt;
            ++pos;
        }
        if (pos + 7 > text.size() || text[pos] != '#') return std::nullopt;
        std::uint32_t v = 0;
        for (std::size_t k = 1; k <= 6; ++k) {
            const char c = text[pos + k];
            int d = -1;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            if (d < 0) return std::nullopt;
            v = (v << 4) | static_cast<std::uint32_t>(d);
        }
        out[static_cast<std::size_t>(i)] = v;
        pos += 7;
    }
    if (pos != text.size()) return std::nullopt;
    return out;
}

std::string formatCustomPalette(const CustomPalette& palette) {
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < palette.size(); ++i) {
        if (i > 0) out += ',';
        out += '#';
        for (int shift = 20; shift >= 0; shift -= 4) out += hex[(palette[i] >> shift) & 0xF];
    }
    return out;
}

std::optional<Protocol> protocolFromDb(const std::string& s) noexcept {
    if (s == "ssh") return Protocol::Ssh;
    if (s == "local") return Protocol::LocalShell;
    return std::nullopt;
}

std::optional<SshAuthMethod> authFromDb(const std::string& s) noexcept {
    for (auto v : {SshAuthMethod::Automatic, SshAuthMethod::Password, SshAuthMethod::PublicKey, SshAuthMethod::KeyboardInteractive, SshAuthMethod::Agent}) {
        if (s == toDb(v)) return v;
    }
    return std::nullopt;
}

std::optional<KnownHostPolicy> policyFromDb(const std::string& s) noexcept {
    for (auto v : {KnownHostPolicy::Ask, KnownHostPolicy::AcceptNew, KnownHostPolicy::Strict}) {
        if (s == toDb(v)) return v;
    }
    return std::nullopt;
}

std::optional<LocalShellKind> shellKindFromDb(const std::string& s) noexcept {
    for (auto v : {LocalShellKind::Default, LocalShellKind::Cmd, LocalShellKind::WindowsPowerShell, LocalShellKind::PowerShell, LocalShellKind::Custom}) {
        if (s == toDb(v)) return v;
    }
    return std::nullopt;
}

std::optional<WorkingDirMode> workingDirFromDb(const std::string& s) noexcept {
    for (auto v : {WorkingDirMode::Home, WorkingDirMode::Configured, WorkingDirMode::Inherit}) {
        if (s == toDb(v)) return v;
    }
    return std::nullopt;
}

std::optional<CredentialKind> credentialKindFromDb(const std::string& s) noexcept {
    if (s == "password") return CredentialKind::Password;
    if (s == "passphrase") return CredentialKind::Passphrase;
    return std::nullopt;
}

std::optional<ColorScheme> schemeFromDb(const std::string& s) noexcept {
    if (s == "dark") return ColorScheme::Dark;
    if (s == "light") return ColorScheme::Light;
    if (s == "solarized-dark") return ColorScheme::SolarizedDark;
    if (s == "solarized-light") return ColorScheme::SolarizedLight;
    if (s == "high-contrast") return ColorScheme::HighContrast;
    if (s == "custom") return ColorScheme::Custom;
    return std::nullopt;
}

std::optional<CredentialKind> credentialKindFor(const SavedSession& s) noexcept {
    if (s.protocol != Protocol::Ssh) {
        return std::nullopt;
    }
    switch (s.ssh.auth) {
        case SshAuthMethod::Automatic:
        case SshAuthMethod::Password: return CredentialKind::Password;
        case SshAuthMethod::PublicKey: return CredentialKind::Passphrase;
        case SshAuthMethod::KeyboardInteractive:
        case SshAuthMethod::Agent: return std::nullopt;
    }
    return std::nullopt;
}

std::string describe(const SavedSession& s) {
    std::string out = "session " + s.id + " '" + s.name + "' (" + toDb(s.protocol) + ")";
    if (s.protocol == Protocol::Ssh) {
        out += " " + s.ssh.username + "@" + s.ssh.host + ":" + std::to_string(s.ssh.port) + " auth=" + toDb(s.ssh.auth);
    } else {
        out += std::string(" shell=") + toDb(s.local.shell);
    }
    out += s.credentialRef ? " credential=" + *s.credentialRef : " credential=none";
    return out;
}

std::optional<CursorShape> cursorShapeFromDb(const std::string& s) noexcept {
    if (s == "block") return CursorShape::Block;
    if (s == "underline") return CursorShape::Underline;
    if (s == "bar") return CursorShape::Bar;
    return std::nullopt;
}

std::optional<BellMode> bellFromDb(const std::string& s) noexcept {
    if (s == "none") return BellMode::None;
    if (s == "visual") return BellMode::Visual;
    if (s == "audible") return BellMode::Audible;
    return std::nullopt;
}

std::optional<LogonSendKind> logonSendFromDb(const std::string& s) noexcept {
    if (s == "text") return LogonSendKind::Text;
    if (s == "secret") return LogonSendKind::SavedSecret;
    return std::nullopt;
}

std::optional<LogFormat> logFormatFromDb(const std::string& s) noexcept {
    if (s == "raw") return LogFormat::Raw;
    if (s == "plain") return LogFormat::PlainText;
    return std::nullopt;
}

}  // namespace st::sessions

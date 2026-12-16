#include "sessions/Escapes.h"
#include "sessions/Validation.h"

#include <algorithm>

#include "sessions/Pattern.h"

#include <algorithm>
#include <cctype>
#include <set>

#include "conn/ConnConfig.h"
#include "ssh/SshConfig.h"

namespace st::sessions {

namespace {

bool hasControl(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

void error(std::vector<Issue>& out, std::string field, std::string message) {
    out.push_back({Issue::Severity::Error, std::move(field), std::move(message)});
}

void warning(std::vector<Issue>& out, std::string field, std::string message) {
    out.push_back({Issue::Severity::Warning, std::move(field), std::move(message)});
}

void checkName(std::vector<Issue>& out, const std::string& field, const std::string& raw, const char* what) {
    const std::string name = trimmed(raw);
    if (name.empty()) {
        error(out, field, std::string(what) + " name is required");
    } else if (name.size() > 255) {
        error(out, field, std::string(what) + " name is too long (255 bytes at most)");
    } else if (hasControl(name)) {
        error(out, field, std::string(what) + " name contains control characters");
    }
}

void checkLogonActions(std::vector<Issue>& out, const std::string& prefix, const std::vector<LogonAction>& actions, const SavedSession& s) {
    if (actions.size() > kMaxLogonActions) {
        error(out, prefix + ".logonActions", "A session can have at most 32 logon actions");
    }
    for (std::size_t i = 0; i < actions.size(); ++i) {
        const auto& a = actions[i];
        const std::string field = prefix + ".logonActions[" + std::to_string(i) + "]";
        if (a.timeoutMs < 100 || a.timeoutMs > 600000) {
            error(out, field, "A logon action timeout must be between 0.1 and 600 seconds");
        }
        if (!a.expect.empty()) {
            if (a.expect.size() > 512 || a.expect.find('\0') != std::string::npos) {
                error(out, field, "The expected text is too long");
            } else if (const auto check = checkPattern(a.expect, a.regex, true); !check.ok) {
                error(out, field, "Logon action " + std::to_string(i + 1) + ": " + check.error);
            }
        }
        if (a.sendKind == LogonSendKind::SavedSecret) {
            if (!a.sendText.empty()) {
                error(out, field, "A step that sends the saved secret cannot also hold text");
            }
            if (!s.credentialRef) {
                warning(out, field, "Logon action " + std::to_string(i + 1) +
                                        " sends the saved secret, but this session has none saved; the step will stop the script");
            }
            if (isUnencrypted(s.protocol)) {
                warning(out, field, "Logon action " + std::to_string(i + 1) + " sends the saved secret over an unencrypted " +
                                        displayName(s.protocol) + " connection: anyone on the network path can read it");
            }
        } else if (a.sendText.size() > 1024 || a.sendText.find('\0') != std::string::npos) {
            error(out, field, "The text to send must be at most 1024 characters");
        }
    }
}

void checkHostPort(std::vector<Issue>& out, const std::string& prefix, const std::string& host, int port) {
    if (trimmed(host).empty()) {
        error(out, prefix + ".host", "Host is required");
    } else if (!st::ssh::isValidHostName(host)) {
        error(out, prefix + ".host", "Invalid host name or address");
    }
    if (port < 1 || port > 65535) {
        error(out, prefix + ".port", "Port must be between 1 and 65535");
    }
}

void checkConnectionCommon(std::vector<Issue>& out, const std::string& prefix, int timeoutSeconds, int reconnectAttempts) {
    if (timeoutSeconds < 1 || timeoutSeconds > 600) {
        error(out, prefix + ".connectTimeout", "Connection timeout must be between 1 and 600 seconds");
    }
    if (reconnectAttempts < st::ssh::ReconnectSettings::kMinAttempts || reconnectAttempts > st::ssh::ReconnectSettings::kMaxAttempts) {
        error(out, prefix + ".reconnectMaxAttempts", "Reconnect attempts must be between 1 and 100");
    }
}

}  // namespace

bool isValidSerialPortName(const std::string& name) {
    // Only COM ports by number: a saved session can never name another device (a disk, a pipe, ...).
    return st::conn::isValidComPortName(name);
}

std::string trimmed(const std::string& text) {
    std::size_t b = 0;
    std::size_t e = text.size();
    while (b < e && std::isspace(static_cast<unsigned char>(text[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(text[e - 1]))) --e;
    return text.substr(b, e - b);
}

bool hasErrors(const std::vector<Issue>& issues) noexcept {
    return std::any_of(issues.begin(), issues.end(), [](const Issue& i) { return i.severity == Issue::Severity::Error; });
}

std::string summarize(const std::vector<Issue>& issues) {
    std::string out;
    for (const auto& i : issues) {
        out += (i.severity == Issue::Severity::Error ? "" : "(warning) ") + i.message + "\n";
    }
    if (!out.empty()) {
        out.pop_back();
    }
    return out;
}

std::vector<Issue> validateFolderName(const std::string& name) {
    std::vector<Issue> out;
    checkName(out, "name", name, "Folder");
    return out;
}

std::vector<Issue> validateSessionName(const std::string& name) {
    std::vector<Issue> out;
    checkName(out, "name", name, "Session");
    return out;
}

std::vector<Issue> validate(const TerminalProfile& p) {
    std::vector<Issue> out;
    checkName(out, "name", p.name, "Profile");
    if (hasControl(p.fontFamily) || p.fontFamily.size() > 128) {
        error(out, "fontFamily", "Invalid font family");
    }
    if (!(p.fontPointSize >= 4.0 && p.fontPointSize <= 96.0)) {
        error(out, "fontPointSize", "Font size must be between 4 and 96 points");
    }
    if (p.scrollbackLines < 0 || p.scrollbackLines > 10'000'000) {
        error(out, "scrollbackLines", "Scrollback must be between 0 and 10,000,000 lines");
    }
    if (p.colorScheme == ColorScheme::Custom && !parseCustomPalette(p.customPalette)) {
        error(out, "customPalette", "A custom colour scheme needs 20 colours (#rrggbb): foreground, background, cursor, selection, ANSI 0-15");
    } else if (!p.customPalette.empty() && !parseCustomPalette(p.customPalette)) {
        error(out, "customPalette", "The saved custom palette is malformed");
    }
    if (!isSupportedTerminalType(p.terminalType)) {
        error(out, "terminalType", "Unsupported terminal type (xterm-256color, xterm, vt220 or vt100)");
    }
    if (hasControl(p.logDirectory) || p.logDirectory.size() > 1024) {
        error(out, "logDirectory", "Invalid log directory");
    }
    if (p.highlights.size() > kMaxHighlightRules) {
        error(out, "profile.highlights", "A profile can have at most 64 highlighting rules");
    }
    for (std::size_t i = 0; i < p.highlights.size(); ++i) {
        const auto& r = p.highlights[i];
        if (r.color > 0xFFFFFF) {
            error(out, "profile.highlights[" + std::to_string(i) + "]", "Invalid highlight colour");
        }
        if (const auto check = checkPattern(r.pattern, r.regex, r.caseSensitive); !check.ok) {
            error(out, "profile.highlights[" + std::to_string(i) + "]", "Highlight rule " + std::to_string(i + 1) + ": " + check.error);
        }
    }
    if (p.logFileTemplate.empty() || p.logFileTemplate.size() > 255 || hasControl(p.logFileTemplate) ||
        p.logFileTemplate.find_first_of("/\\:*?\"<>|") != std::string::npos) {
        error(out, "logFileTemplate", "The log file name template must be a file name (no folders or \\ / : * ? \" < > |)");
    }
    return out;
}

std::vector<Issue> validate(const SavedSession& s, const ValidationContext& ctx) {
    std::vector<Issue> out;
    checkName(out, "name", s.name, "Session");
    if (s.description.size() > 4096) {
        error(out, "description", "The description is too long (4096 bytes at most)");
    }
    if (s.folderId && !isValidId(*s.folderId)) {
        error(out, "folderId", "Invalid folder reference");
    }
    if (s.profileId && !isValidId(*s.profileId)) {
        error(out, "profileId", "Invalid terminal profile reference");
    }

    if (const AntiIdle& a = s.antiIdle; a.seconds < AntiIdle::kMinSeconds || a.seconds > AntiIdle::kMaxSeconds) {
        error(out, "antiIdle", "The time without input must be 10-86400 s");
    } else if (a.text.size() > AntiIdle::kMaxTextBytes) {
        error(out, "antiIdle", "The text against being logged out is too long (255 bytes at most)");
    } else if (const auto r = unescape(a.text); !r.bytes) {
        error(out, "antiIdle", "Text against being logged out: " + r.error);
    } else if (a.enabled && r.bytes->empty()) {
        error(out, "antiIdle", "There is no text to send against being logged out");
    }
    if (const SendPacing& p = s.sendPacing; p.charDelayMs < 0 || p.charDelayMs > SendPacing::kMaxCharDelayMs || p.lineDelayMs < 0 ||
                                            p.lineDelayMs > SendPacing::kMaxLineDelayMs) {
        error(out, "sendPacing", "The delay per character must be 0-1000 ms, per line 0-60000 ms");
    } else if (!p.prompt.empty()) {
        if (p.prompt.size() > SendPacing::kMaxPromptBytes) error(out, "sendPacing", "The prompt to wait for is too long (255 bytes at most)");
        else if (const auto check = checkPattern(p.prompt, p.promptRegex, true); !check.ok) error(out, "sendPacing", "Prompt to wait for: " + check.error);
        if (p.promptTimeoutMs < SendPacing::kMinPromptTimeoutMs || p.promptTimeoutMs > SendPacing::kMaxPromptTimeoutMs) {
            error(out, "sendPacing", "The time to wait for a prompt must be 0.1-600 s");
        }
    }

    if (s.protocol == Protocol::Ssh) {
        const SshSettings& c = s.ssh;
        if (trimmed(c.host).empty()) {
            error(out, "ssh.host", "Host is required");
        } else if (!st::ssh::isValidHostName(c.host)) {
            error(out, "ssh.host", "Invalid host name or address");
        }
        if (c.port < 1 || c.port > 65535) {
            error(out, "ssh.port", "Port must be between 1 and 65535");
        }
        if (trimmed(c.username).empty()) {
            // A credential set can bring the user name; SessionManager checks that it does.
            if (!s.credentialSetId) error(out, "ssh.username", "User name is required");
        } else if (!st::ssh::isValidUserName(c.username)) {
            error(out, "ssh.username", "Invalid user name");
        }
        if (!st::ssh::isValidTerminalType(c.terminalType)) {
            error(out, "ssh.terminalType", "Invalid terminal type");
        }
        if (c.connectTimeoutSeconds < 1 || c.connectTimeoutSeconds > 600) {
            error(out, "ssh.connectTimeout", "Connection timeout must be between 1 and 600 seconds");
        }
        if (c.keepaliveIntervalSeconds < 1 || c.keepaliveIntervalSeconds > 86400) {
            error(out, "ssh.keepaliveInterval", "Keepalive interval must be between 1 and 86400 seconds");
        }
        if (c.keepaliveCountMax < 1 || c.keepaliveCountMax > 100) {
            error(out, "ssh.keepaliveCount", "Keepalive count must be between 1 and 100");
        }
        if (c.reconnectMaxAttempts < st::ssh::ReconnectSettings::kMinAttempts ||
            c.reconnectMaxAttempts > st::ssh::ReconnectSettings::kMaxAttempts) {
            error(out, "ssh.reconnectMaxAttempts", "Reconnect attempts must be between 1 and 100");
        }
        if (!c.sftpStartPath.empty() && (c.sftpStartPath.front() != '/' || c.sftpStartPath.size() > 4096 || hasControl(c.sftpStartPath))) {
            error(out, "ssh.sftpStartPath", "The SFTP start directory must be an absolute path (starting with /) or empty");
        }
        if (c.forwards.size() > 64) {
            error(out, "ssh.forwards", "A session can have at most 64 forwarding rules");
        }
        // Phase 9: environment, startup command, logon actions.
        if (c.environment.size() > 64) {
            error(out, "ssh.environment", "A session can set at most 64 environment variables");
        }
        for (std::size_t i = 0; i < c.environment.size(); ++i) {
            const auto& [name, value] = c.environment[i];
            const std::string field = "ssh.environment[" + std::to_string(i) + "]";
            const bool nameOk = !name.empty() && name.size() <= 255 &&
                                std::all_of(name.begin(), name.end(), [](char ch) {
                                    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
                                }) &&
                                !(name.front() >= '0' && name.front() <= '9');
            if (!nameOk) {
                error(out, field, "Invalid environment variable name: '" + name + "' (letters, digits and _ only)");
            } else if (value.size() > 4096 || hasControl(value)) {
                error(out, field, "Invalid value for environment variable '" + name + "'");
            }
        }
        if (c.startupCommand.size() > 4096 || hasControl(c.startupCommand)) {
            error(out, "ssh.startupCommand", "The startup command must be one line of at most 4096 characters");
        }
        checkLogonActions(out, "ssh", c.logonActions, s);
        for (std::size_t i = 0; i < c.forwards.size(); ++i) {
            if (const auto problem = st::forwarding::validate(c.forwards[i])) {
                error(out, "ssh.forwards[" + std::to_string(i) + "]", *problem);
            }
        }
        if (c.jumpChain.size() > st::ssh::kMaxJumpHops) {
            error(out, "ssh.jumpChain", "Too many jump hosts");
        }
        for (std::size_t i = 0; i < c.jumpChain.size(); ++i) {
            const auto& hop = c.jumpChain[i];
            if (!st::ssh::isValidHostName(hop.host) || hop.port == 0) {
                error(out, "ssh.jumpChain[" + std::to_string(i) + "]", "Invalid jump host address");
            } else if (!st::ssh::isValidUserName(hop.username)) {
                error(out, "ssh.jumpChain[" + std::to_string(i) + "]", "Every jump host needs a user name");
            }
        }
        if (c.auth == SshAuthMethod::PublicKey) {
            if (trimmed(c.privateKeyPath).empty()) {
                error(out, "ssh.privateKeyPath", "A private key file is required for public key authentication");
            } else if (hasControl(c.privateKeyPath) || c.privateKeyPath.size() > 1024) {
                error(out, "ssh.privateKeyPath", "Invalid private key path");
            } else if (ctx.fileExists && !ctx.fileExists(c.privateKeyPath)) {
                warning(out, "ssh.privateKeyPath", "The private key file does not exist (yet): " + c.privateKeyPath);
            }
        } else if (!c.privateKeyPath.empty() && hasControl(c.privateKeyPath)) {
            error(out, "ssh.privateKeyPath", "Invalid private key path");
        }
    } else if (s.protocol == Protocol::Telnet) {
        const TelnetSettings& c = s.telnet;
        checkHostPort(out, "telnet", c.host, c.port);
        checkConnectionCommon(out, "telnet", c.connectTimeoutSeconds, c.reconnectMaxAttempts);
        if (!st::ssh::isValidTerminalType(c.terminalType)) {
            error(out, "telnet.terminalType", "Invalid terminal type");
        }
        checkLogonActions(out, "telnet", c.logonActions, s);
    } else if (s.protocol == Protocol::RawTcp) {
        const RawTcpSettings& c = s.raw;
        checkHostPort(out, "raw", c.host, c.port);
        checkConnectionCommon(out, "raw", c.connectTimeoutSeconds, c.reconnectMaxAttempts);
        checkLogonActions(out, "raw", c.logonActions, s);
    } else if (s.protocol == Protocol::Serial) {
        const SerialSettings& c = s.serial;
        if (!isValidSerialPortName(c.port)) {
            error(out, "serial.port", "The serial port must be a COM port such as COM3");
        }
        if (c.baudRate < 50 || c.baudRate > 4000000) {
            error(out, "serial.baudRate", "Baud rate must be between 50 and 4,000,000");
        }
        if (c.dataBits < 5 || c.dataBits > 8) {
            error(out, "serial.dataBits", "Data bits must be 5, 6, 7 or 8");
        }
        if (c.stopBits == SerialStopBits::OnePointFive && c.dataBits != 5) {
            error(out, "serial.stopBits", "1.5 stop bits are only possible with 5 data bits");
        }
        if (c.stopBits == SerialStopBits::Two && c.dataBits == 5) {
            error(out, "serial.stopBits", "2 stop bits are not possible with 5 data bits (use 1.5)");
        }
        checkConnectionCommon(out, "serial", 15, c.reconnectMaxAttempts);
        checkLogonActions(out, "serial", c.logonActions, s);
    } else {
        const LocalSettings& l = s.local;
        if (l.shell == LocalShellKind::Custom) {
            if (trimmed(l.executable).empty()) {
                error(out, "local.executable", "An executable is required for a custom shell");
            } else if (hasControl(l.executable) || l.executable.find('"') != std::string::npos || l.executable.size() > 1024) {
                error(out, "local.executable", "Invalid executable path (quotes and control characters are not allowed)");
            }
        }
        if (l.workingDirMode == WorkingDirMode::Configured) {
            if (trimmed(l.workingDirectory).empty()) {
                error(out, "local.workingDirectory", "A working directory is required when 'configured directory' is selected");
            } else if (hasControl(l.workingDirectory) || l.workingDirectory.size() > 1024) {
                error(out, "local.workingDirectory", "Invalid working directory");
            } else if (ctx.directoryExists && !ctx.directoryExists(l.workingDirectory)) {
                warning(out, "local.workingDirectory", "The working directory does not exist: " + l.workingDirectory);
            }
        }
        std::set<std::string> seen;
        for (std::size_t i = 0; i < l.environment.size(); ++i) {
            const auto& e = l.environment[i];
            const std::string field = "local.environment[" + std::to_string(i) + "]";
            if (e.name.empty() || e.name.size() > 255 || e.name.find('=') != std::string::npos || hasControl(e.name)) {
                error(out, field, "Invalid environment variable name: '" + e.name + "'");
            }
            if (e.value && (e.value->find('\0') != std::string::npos || e.value->size() > 32767)) {
                error(out, field, "Invalid value for environment variable '" + e.name + "'");
            }
            std::string lower = e.name;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (!seen.insert(lower).second) {
                error(out, field, "Environment variable '" + e.name + "' is defined twice");
            }
        }
    }
    return out;
}

// Text a macro or button sends: what a user could type (tab allowed; other control keys are SendKey steps).
static bool hasControlExceptTab(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return (c < 0x20 && c != 0x09) || c == 0x7f; });
}

// The text of a command may have several lines; each line end is sent as Enter.
static bool hasControlExceptTabAndLineEnd(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return (c < 0x20 && c != 0x09 && c != 0x0a && c != 0x0d) || c == 0x7f; });
}

std::vector<Issue> validate(const Macro& m) {
    std::vector<Issue> out;
    checkName(out, "name", m.name, "Macro");
    if (m.description.size() > 1024) error(out, "description", "The description is too long (1024 bytes at most)");
    if (m.steps.empty()) error(out, "steps", "A macro needs at least one step");
    if (m.steps.size() > kMaxMacroSteps) error(out, "steps", "A macro can have at most 256 steps");
    for (std::size_t i = 0; i < m.steps.size() && i < kMaxMacroSteps; ++i) {
        const MacroStep& step = m.steps[i];
        const std::string field = "steps[" + std::to_string(i) + "]";
        const std::string n = "Step " + std::to_string(i + 1) + ": ";
        const bool takesEnter = step.kind == MacroStepKind::SendText || step.kind == MacroStepKind::SendCredential;
        if (step.appendEnter && !takesEnter) error(out, field, n + "only text and credential steps can add Enter");
        if (step.regex && step.kind != MacroStepKind::WaitFor) error(out, field, n + "only a wait step can use a regular expression");
        switch (step.kind) {
            case MacroStepKind::SendText:
                if (step.text.empty()) error(out, field, n + "the text to send is empty");
                else if (step.text.size() > kMaxMacroText) error(out, field, n + "the text is too long (4096 bytes at most)");
                else if (hasControlExceptTab(step.text)) error(out, field, n + "the text contains control characters (use a key step)");
                break;
            case MacroStepKind::SendKey:
                if (!isMacroKeyName(step.text)) error(out, field, n + "unknown key \"" + step.text.substr(0, 32) + "\"");
                break;
            case MacroStepKind::WaitFor:
                if (step.timeoutMs < 100 || step.timeoutMs > 600000) error(out, field, n + "the timeout must be between 0.1 and 600 seconds");
                if (const auto check = checkPattern(step.text, step.regex, true); !check.ok) error(out, field, n + check.error);
                break;
            case MacroStepKind::Pause:
                if (step.timeoutMs < 10 || step.timeoutMs > 600000) error(out, field, n + "a pause must be between 0.01 and 600 seconds");
                if (!step.text.empty()) error(out, field, n + "a pause has no text");
                break;
            case MacroStepKind::SendCredential:
                // A reference to the pane's saved secret: the step itself can never hold one.
                if (!step.text.empty()) error(out, field, n + "a credential step has no text (it sends the session's saved secret)");
                // It answers a prompt: the secret is only sent right after the macro saw the prompt it waited for.
                if (i == 0 || m.steps[i - 1].kind != MacroStepKind::WaitFor) {
                    error(out, field, n + "a \"Send saved password\" step must directly follow a wait step (the prompt it answers)");
                }
                break;
            case MacroStepKind::Stop:
                if (!step.text.empty()) error(out, field, n + "a stop step has no text");
                break;
        }
    }
    return out;
}

std::vector<Issue> validate(const MacroButton& b) {
    std::vector<Issue> out;
    const std::string label = trimmed(b.label);
    if (label.empty()) error(out, "label", "A command needs a name");
    else if (label.size() > kMaxCommandName) error(out, "label", "The name is too long (255 bytes at most)");
    else if (hasControl(label)) error(out, "label", "The name contains control characters");
    if (!b.folderId.empty() && !isValidId(b.folderId)) error(out, "folderId", "The command refers to an invalid folder");
    if (b.sessionId && !isValidId(*b.sessionId)) error(out, "sessionId", "The button refers to an invalid session");
    if (b.action == ButtonAction::RunMacro) {
        if (!b.macroId || !isValidId(*b.macroId)) error(out, "macroId", "Choose the macro the button runs");
        if (!b.sendText.empty() || b.appendEnter) error(out, "sendText", "A macro button sends no text of its own");
    } else {
        if (b.macroId) error(out, "macroId", "A text button runs no macro");
        if (b.sendText.empty()) error(out, "sendText", "The text to send is empty");
        else if (b.sendText.size() > kMaxMacroText) error(out, "sendText", "The text is too long (4096 bytes at most)");
        else if (hasControlExceptTabAndLineEnd(b.sendText)) error(out, "sendText", "The text contains control characters");
    }
    return out;
}

bool wouldCreateCycle(const std::vector<Folder>& folders, const Id& folder, const std::optional<Id>& newParent) {
    if (!newParent) {
        return false;
    }
    if (*newParent == folder) {
        return true;
    }
    // Walk up from the new parent; meeting `folder` means the new parent is inside its subtree.
    Id current = *newParent;
    for (std::size_t guard = 0; guard <= folders.size(); ++guard) {
        const auto it = std::find_if(folders.begin(), folders.end(), [&](const Folder& f) { return f.id == current; });
        if (it == folders.end() || !it->parentId) {
            return false;
        }
        if (*it->parentId == folder) {
            return true;
        }
        current = *it->parentId;
    }
    return true;  // a loop already exists in the data: refuse to extend it
}

}  // namespace st::sessions

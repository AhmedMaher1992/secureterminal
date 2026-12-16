#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "forwarding/ForwardTypes.h"
#include "ssh/Reconnect.h"
#include "ssh/SshConfig.h"

namespace st::sessions {

using Id = std::string;           // lower-case UUID text, stable for the life of the object
using Timestamp = std::int64_t;   // milliseconds since the Unix epoch, UTC

/// Built-in terminal profile that always exists (cannot be deleted).
inline constexpr const char* kDefaultProfileId = "00000000-0000-4000-8000-000000000001";
/// Service name under which secrets are kept in the credential store.
inline constexpr const char* kCredentialService = "SecureTerminal";

[[nodiscard]] Id newId();
[[nodiscard]] bool isValidId(const std::string& id);

enum class Protocol { LocalShell, Ssh, Telnet, Serial, RawTcp };  // Telnet, Serial and RawTcp: Phase 10 (migration 10)
enum class SshAuthMethod { Automatic, Password, PublicKey, KeyboardInteractive, Agent };
enum class KnownHostPolicy { Ask, AcceptNew, Strict };
enum class LocalShellKind { Default, Cmd, WindowsPowerShell, PowerShell, Custom };
enum class WorkingDirMode { Home, Configured, Inherit };
enum class CredentialKind { Password, Passphrase };
enum class ColorScheme { Dark, Light, SolarizedDark, SolarizedLight, HighContrast, Custom };
enum class CursorShape { Block, Underline, Bar };
enum class BellMode { None, Visual, Audible };
enum class LogFormat { Raw, PlainText };
/// What the Enter key sends on Raw TCP and serial connections (Telnet always sends CR LF as RFC 854 asks).
enum class NewlineMode { Cr, CrLf, Lf };
/// The optional colour of a session's tabs (Phase 15). Named values only: readable in both themes, can be said aloud.
enum class TabColor { None, Red, Orange, Yellow, Green, Teal, Blue, Purple, Grey };
inline constexpr TabColor kTabColors[] = {TabColor::None, TabColor::Red, TabColor::Orange, TabColor::Yellow, TabColor::Green,
                                          TabColor::Teal, TabColor::Blue, TabColor::Purple, TabColor::Grey};
enum class SerialParity { None, Odd, Even, Mark, Space };
enum class SerialStopBits { One, OnePointFive, Two };
enum class SerialFlowControl { None, RtsCts, XonXoff };

/// Terminal types a profile may announce (TERM). All are subsets of what the engine implements.
inline constexpr const char* kTerminalTypes[] = {"xterm-256color", "xterm", "vt220", "vt100"};
[[nodiscard]] bool isSupportedTerminalType(const std::string& term) noexcept;

/// Default name for automatically started logs: %S session, %H host, %Y%M%D date, %h%m%s time.
inline constexpr const char* kDefaultLogFileTemplate = "%S_%Y%M%D-%h%m%s.log";

/// A custom colour palette: foreground, background, cursor, selection, then ANSI colours 0-15, as 0xRRGGBB.
inline constexpr int kCustomPaletteSize = 20;
using CustomPalette = std::array<std::uint32_t, kCustomPaletteSize>;
/// Parses "#rrggbb,#rrggbb,..." (exactly kCustomPaletteSize entries). nullopt when malformed.
[[nodiscard]] std::optional<CustomPalette> parseCustomPalette(const std::string& text);
[[nodiscard]] std::string formatCustomPalette(const CustomPalette& palette);

// Stable names stored in the database (never renamed; new values are added by migrations).
[[nodiscard]] const char* toDb(Protocol v) noexcept;
[[nodiscard]] const char* toDb(SshAuthMethod v) noexcept;
[[nodiscard]] const char* toDb(KnownHostPolicy v) noexcept;
[[nodiscard]] const char* toDb(LocalShellKind v) noexcept;
[[nodiscard]] const char* toDb(WorkingDirMode v) noexcept;
[[nodiscard]] const char* toDb(CredentialKind v) noexcept;
[[nodiscard]] const char* toDb(ColorScheme v) noexcept;
[[nodiscard]] const char* toDb(CursorShape v) noexcept;
[[nodiscard]] const char* toDb(BellMode v) noexcept;
[[nodiscard]] const char* toDb(LogFormat v) noexcept;
[[nodiscard]] const char* toDb(NewlineMode v) noexcept;
[[nodiscard]] const char* toDb(SerialParity v) noexcept;
[[nodiscard]] const char* toDb(TabColor v) noexcept;  // "" for None
[[nodiscard]] std::optional<TabColor> tabColorFromDb(const std::string& s) noexcept;
[[nodiscard]] const char* toDb(SerialStopBits v) noexcept;
[[nodiscard]] const char* toDb(SerialFlowControl v) noexcept;
[[nodiscard]] std::optional<NewlineMode> newlineFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<SerialParity> parityFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<SerialStopBits> stopBitsFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<SerialFlowControl> flowControlFromDb(const std::string& s) noexcept;
enum class LogonSendKind;
[[nodiscard]] const char* toDb(LogonSendKind v) noexcept;
[[nodiscard]] std::optional<LogonSendKind> logonSendFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<Protocol> protocolFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<SshAuthMethod> authFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<KnownHostPolicy> policyFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<LocalShellKind> shellKindFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<WorkingDirMode> workingDirFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<CredentialKind> credentialKindFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<ColorScheme> schemeFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<CursorShape> cursorShapeFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<BellMode> bellFromDb(const std::string& s) noexcept;
[[nodiscard]] std::optional<LogFormat> logFormatFromDb(const std::string& s) noexcept;

/// A folder of the session tree. A null parent is the root.
struct Folder {
    Id id;
    std::string name;
    std::optional<Id> parentId;
    std::int64_t sortOrder = 0;
    Timestamp createdAt = 0;
    Timestamp modifiedAt = 0;
};

/// Keyword highlighting rule (Phase 9): applied when rows are painted, to visible rows only. Pure data: a rule can
/// change how text looks and nothing else.
struct HighlightRule {
    std::string pattern;           // literal text or a regular expression (validated, including a match-time budget)
    bool regex = false;
    bool caseSensitive = false;
    std::uint32_t color = 0xFFD700;  // foreground 0xRRGGBB
    bool bold = false;
    bool underline = false;
    bool enabled = true;
    friend bool operator==(const HighlightRule&, const HighlightRule&) = default;
};
inline constexpr std::size_t kMaxHighlightRules = 64;

/// Terminal appearance and behaviour. Only settings the terminal engine and view really support.
struct TerminalProfile {
    Id id;
    std::string name = "Default";
    std::string fontFamily;            // empty: the view picks a good monospace font
    double fontPointSize = 11.0;
    std::int64_t scrollbackLines = 100000;
    bool copyOnSelect = false;
    ColorScheme colorScheme = ColorScheme::Dark;
    std::string customPalette;         // ColorScheme::Custom: see parseCustomPalette(); kept when another scheme is chosen
    // Phase 8b (migration 6)
    CursorShape cursorShape = CursorShape::Block;  // the style DECSCUSR 0 and a terminal reset return to
    bool cursorBlink = true;
    BellMode bell = BellMode::Visual;
    std::string terminalType = "xterm-256color";  // TERM for local shells and ad-hoc SSH (saved SSH sessions set their own)
    bool logAutoStart = false;                     // start terminal logging when the connection opens
    LogFormat logFormat = LogFormat::Raw;
    bool logTimestamps = false;                    // plain-text logs only: "[yyyy-MM-dd hh:mm:ss.zzz] " per line
    std::string logDirectory;                      // empty: <Documents>/SecureTerminalLogs
    std::string logFileTemplate = kDefaultLogFileTemplate;
    // Phase 9 (migration 9)
    std::vector<HighlightRule> highlights;
    bool linksEnabled = true;  // http/https URLs and OSC 8 hyperlinks: Ctrl+hover underlines, Ctrl+click asks, then opens
    Timestamp createdAt = 0;
    Timestamp modifiedAt = 0;
};

/// One step of a logon script (Phase 9): wait for `expect` (literal or regex; empty = do not wait), then send text or
/// the session's saved secret. A secret is only ever referenced, never stored here.
enum class LogonSendKind { Text, SavedSecret };
struct LogonAction {
    std::string expect;
    bool regex = false;
    int timeoutMs = 10000;  // 100..600000
    LogonSendKind sendKind = LogonSendKind::Text;
    std::string sendText;   // Text only; must be empty for SavedSecret
    bool appendEnter = true;
    friend bool operator==(const LogonAction&, const LogonAction&) = default;
};
inline constexpr std::size_t kMaxLogonActions = 32;

/// A text that is sent when nothing was sent for a while (docs/terminal/anti-idle.md): Phase 16.
struct AntiIdle {
    bool enabled = false;
    int seconds = 120;
    std::string text = "\\x20\\b";  // with escapes (sessions/Escapes.h)
    static constexpr int kMinSeconds = 10;
    static constexpr int kMaxSeconds = 86400;
    static constexpr std::size_t kMaxTextBytes = 255;
    friend bool operator==(const AntiIdle&, const AntiIdle&) = default;
};

/// How fast generated input (paste, buttons, macros, commands, files) is sent: Phase 16, docs/terminal/send-queue.md.
struct SendPacing {
    int charDelayMs = 0;          // after every character
    int lineDelayMs = 0;          // after every line end
    std::string prompt;           // not empty: the next line waits until this appears in the output
    bool promptRegex = false;
    int promptTimeoutMs = 10000;  // then the rest is discarded
    static constexpr int kMaxCharDelayMs = 1000;
    static constexpr int kMaxLineDelayMs = 60000;
    static constexpr int kMinPromptTimeoutMs = 100;
    static constexpr int kMaxPromptTimeoutMs = 600000;
    static constexpr std::size_t kMaxPromptBytes = 255;
    /// Nothing to wait for: sent as fast as the connection takes it.
    [[nodiscard]] bool immediate() const noexcept { return charDelayMs <= 0 && lineDelayMs <= 0 && prompt.empty(); }
    friend bool operator==(const SendPacing&, const SendPacing&) = default;
};

struct SshSettings {
    std::string host;
    int port = 22;
    std::string username;
    SshAuthMethod auth = SshAuthMethod::Automatic;
    std::string privateKeyPath;  // only for PublicKey; a path, never key material
    KnownHostPolicy hostKeyPolicy = KnownHostPolicy::Ask;
    std::string terminalType = "xterm-256color";
    int connectTimeoutSeconds = 15;
    bool keepaliveEnabled = true;
    int keepaliveIntervalSeconds = 30;
    int keepaliveCountMax = 3;
    std::string sftpStartPath;  // SFTP browser start directory (absolute remote path); empty = the login directory
    // Phase 7: configuration only, never runtime state or secrets.
    bool forwardingAutostart = false;               // start the enabled rules when the session's forwarding connection opens
    std::vector<st::forwarding::ForwardRule> forwards;  // ids are UUID text; sessionId is implied by the owner
    std::vector<st::ssh::JumpHop> jumpChain;            // ProxyJump hops in connection order (credentials by reference)
    // Phase 9 (migration 9): environment ("env" requests, accepted only for names the server lists in AcceptEnv) and
    // a command run instead of the login shell. Logon actions run once after login.
    std::vector<std::pair<std::string, std::string>> environment;
    std::string startupCommand;
    std::vector<LogonAction> logonActions;
    // Phase 9 (migration 7): what the terminal, SFTP browser and forwarding connection do after an unexpected end.
    st::ssh::ReconnectMode reconnectMode = st::ssh::ReconnectMode::Off;
    int reconnectMaxAttempts = 8;  // ReconnectSettings::kMinAttempts..kMaxAttempts
    // Phase 9 (migration 8): agent forwarding for the terminal connection. Off by default and never switched on by an
    // import; the server can use the user's keys while the session is connected.
    bool forwardAgent = false;
};

/// Telnet (RFC 854/855, Phase 10). Unencrypted: the editor and the pane say so. No automatic login: only the logon
/// actions the user adds are sent.
struct TelnetSettings {
    std::string host;
    int port = 23;
    std::string terminalType = "xterm-256color";  // the TTYPE answer
    int connectTimeoutSeconds = 15;
    std::vector<LogonAction> logonActions;
    st::ssh::ReconnectMode reconnectMode = st::ssh::ReconnectMode::Off;
    int reconnectMaxAttempts = 8;
};

/// Raw TCP (Phase 10): bytes in, bytes out. Unencrypted.
struct RawTcpSettings {
    std::string host;
    int port = 0;  // required (1-65535)
    int connectTimeoutSeconds = 15;
    bool localEcho = false;
    NewlineMode sendNewline = NewlineMode::Cr;
    bool receiveLfAsCrLf = false;  // a bare LF from the peer also returns to the start of the line
    std::vector<LogonAction> logonActions;
    st::ssh::ReconnectMode reconnectMode = st::ssh::ReconnectMode::Off;
    int reconnectMaxAttempts = 8;
};

/// A serial (COM) port (Phase 10).
struct SerialSettings {
    std::string port;  // "COM3"
    int baudRate = 9600;
    int dataBits = 8;  // 5-8
    SerialParity parity = SerialParity::None;
    SerialStopBits stopBits = SerialStopBits::One;
    SerialFlowControl flowControl = SerialFlowControl::None;
    bool dtr = true;  // line state when the port opens
    bool rts = true;  // ignored (hardware controlled) with RTS/CTS flow control
    bool localEcho = false;
    NewlineMode sendNewline = NewlineMode::Cr;
    bool receiveLfAsCrLf = false;
    std::vector<LogonAction> logonActions;
    st::ssh::ReconnectMode reconnectMode = st::ssh::ReconnectMode::Off;  // e.g. after the adapter was unplugged
    int reconnectMaxAttempts = 8;
};

struct EnvironmentEntry {
    std::string name;
    std::optional<std::string> value;  // nullopt removes the variable from the child's environment
    friend bool operator==(const EnvironmentEntry&, const EnvironmentEntry&) = default;
};

struct LocalSettings {
    LocalShellKind shell = LocalShellKind::Default;
    std::string executable;  // Custom only
    WorkingDirMode workingDirMode = WorkingDirMode::Home;
    std::string workingDirectory;  // Configured only
    std::vector<EnvironmentEntry> environment;
};

/// A saved connection definition: configuration only. It never owns a transport or a secret; a running
/// connection (ActiveSession) is created from it by the SessionLauncher and is independent afterwards.
struct SavedSession {
    Id id;
    std::string name;
    std::optional<Id> folderId;
    Protocol protocol = Protocol::LocalShell;
    std::string description;
    std::optional<Id> profileId;  // nullopt: the application's default profile
    bool enabled = true;
    std::int64_t sortOrder = 0;
    Timestamp createdAt = 0;
    Timestamp modifiedAt = 0;
    std::optional<Timestamp> lastUsedAt;
    bool favorite = false;
    TabColor tabColor = TabColor::None;  // migration 12
    // Opaque reference to a secret in the credential store; the secret itself is never part of this object.
    std::optional<std::string> credentialRef;
    // A credential set instead of a secret of its own (Phase 15, migration 14); never both.
    std::optional<Id> credentialSetId;
    SendPacing sendPacing;  // migration 16; every protocol
    AntiIdle antiIdle;      // migration 18; every protocol
    SshSettings ssh;      // meaningful when protocol == Ssh
    LocalSettings local;  // meaningful when protocol == LocalShell
    TelnetSettings telnet;  // Telnet
    SerialSettings serial;  // Serial
    RawTcpSettings raw;     // RawTcp
};

// Protocol-independent views of a saved session, so callers need no switch over the protocol.
/// The logon actions of the session's protocol (empty for local shells).
[[nodiscard]] const std::vector<LogonAction>& logonActionsOf(const SavedSession& session) noexcept;
[[nodiscard]] std::vector<LogonAction>* mutableLogonActionsOf(SavedSession& session) noexcept;
/// The reconnect policy of a connection-based session (nullopt for local shells).
struct ReconnectPolicy {
    st::ssh::ReconnectMode mode = st::ssh::ReconnectMode::Off;
    int maxAttempts = 8;
};
[[nodiscard]] std::optional<ReconnectPolicy> reconnectPolicyOf(const SavedSession& session) noexcept;
/// True for protocols whose traffic (including anything a logon action sends) crosses the network in clear text.
[[nodiscard]] bool isUnencrypted(Protocol protocol) noexcept;
/// "host:port", "COM3 9600 8N1", ... for lists and titles.
[[nodiscard]] std::string endpointOf(const SavedSession& session);
/// Display name of a protocol ("SSH", "Telnet", "Serial", "Raw TCP", "Local shell").
[[nodiscard]] const char* displayName(Protocol protocol) noexcept;

/// Which secret (if any) a session's authentication needs: the SSH password, or the key's passphrase.
[[nodiscard]] std::optional<CredentialKind> credentialKindFor(const SavedSession& session) noexcept;

/// One-line description for logs and diagnostics. Contains identity and connection metadata only; by construction
/// there is nothing secret in a SavedSession, and this function never prints key paths' contents or credentials.
[[nodiscard]] std::string describe(const SavedSession& session);

/// One step of a macro (Phase 10). A macro is data: an ordered list from this small vocabulary. There are no
/// expressions, variables, file or process access, and nothing is ever passed to a shell; text is sent as typed.
enum class MacroStepKind {
    SendText,        // `text` as typed (UTF-8), then Enter when `appendEnter`
    SendKey,         // `text` names one key: see macroKeyNames()
    WaitFor,         // wait until `text` (literal or regex) appears in the pane's output, at most `timeoutMs`
    Pause,           // wait `timeoutMs`
    SendCredential,  // the saved secret of the pane's own saved session (by reference; nothing is stored), then Enter
    Stop             // end the macro here (successfully)
};
struct MacroStep {
    MacroStepKind kind = MacroStepKind::SendText;
    std::string text;        // SendText: the text; SendKey: the key name; WaitFor: the pattern; otherwise empty
    bool regex = false;      // WaitFor only
    int timeoutMs = 10000;   // WaitFor: 100..600000; Pause: 10..600000
    bool appendEnter = false;  // SendText and SendCredential
    friend bool operator==(const MacroStep&, const MacroStep&) = default;
};
inline constexpr std::size_t kMaxMacroSteps = 256;
inline constexpr std::size_t kMaxMacroText = 4096;

/// A named, reusable macro (global; buttons attach it globally or to one session).
struct Macro {
    Id id;
    std::string name;
    std::string description;
    std::vector<MacroStep> steps;
    Timestamp createdAt = 0;
    Timestamp modifiedAt = 0;
};

/// Where a command goes (Phase 16, docs/productivity/commands.md). Anything beyond the active pane shows its targets first.
enum class CommandTarget { Active, Choose, Window, AllWindows };
[[nodiscard]] const char* toDb(CommandTarget v) noexcept;
[[nodiscard]] std::optional<CommandTarget> commandTargetFromDb(const std::string& s) noexcept;

/// A named group of commands; a folder can be shown as a button bar.
struct CommandFolder {
    Id id;
    std::string name;
    std::int64_t sortOrder = 0;
    Timestamp createdAt = 0;
    Timestamp modifiedAt = 0;
};
inline constexpr std::size_t kMaxCommandFolders = 100;
/// The folder that holds what was the button bar until 1.1. It can be renamed and deleted like any other.
inline constexpr const char* kButtonBarFolderId = "00000000-0000-4000-8000-000000000002";

/// A command: a button of the button bar and an entry of the Command Manager (the same thing since Phase 16). Global (no
/// session) or only for panes of one saved session. It either runs a macro or sends a text of one or more lines.
enum class ButtonAction { RunMacro, SendText };
struct MacroButton {
    Id id;
    std::string label;
    Id folderId;                                     // empty when creating: the first folder
    CommandTarget target = CommandTarget::Active;
    std::optional<Id> sessionId;  // nullopt: global
    ButtonAction action = ButtonAction::SendText;
    std::optional<Id> macroId;    // RunMacro only
    std::string sendText;         // SendText only
    bool appendEnter = false;     // SendText only
    std::int64_t sortOrder = 0;
    Timestamp createdAt = 0;
    Timestamp modifiedAt = 0;
};
using Command = MacroButton;
inline constexpr std::size_t kMaxButtons = 2000;
inline constexpr std::size_t kMaxCommandName = 255;

/// Key names a SendKey step accepts ("Enter", "Tab", "Escape", "Backspace", "Up", "Down", "Left", "Right", "Home",
/// "End", "PageUp", "PageDown", "Insert", "Delete", "F1".."F12", "Ctrl+A".."Ctrl+Z", "Ctrl+[", "Ctrl+\\", "Ctrl+]").
[[nodiscard]] const std::vector<std::string>& macroKeyNames();
[[nodiscard]] bool isMacroKeyName(const std::string& name);
[[nodiscard]] const char* toDb(MacroStepKind v) noexcept;
[[nodiscard]] std::optional<MacroStepKind> macroStepFromDb(const std::string& s) noexcept;
[[nodiscard]] const char* toDb(ButtonAction v) noexcept;
[[nodiscard]] std::optional<ButtonAction> buttonActionFromDb(const std::string& s) noexcept;

/// A named user name and secret that many sessions refer to (Phase 15, schema v14). Like a session it holds only an opaque
/// reference; the secret is in the credential store. With `alwaysAsk` there is never a stored secret.
struct CredentialSet {
    Id id;
    std::string name;
    std::string username;                                 // empty: the session's own
    CredentialKind kind = CredentialKind::Password;       // a password, or a key's passphrase
    bool alwaysAsk = false;
    std::optional<std::string> credentialRef;
    Timestamp createdAt = 0;
    Timestamp modifiedAt = 0;
};

/// A named arrangement of windows, tabs and splits (Phase 15, schema v13). `json` belongs to the workspace layer
/// (workspace/WorkspaceState.h) and by construction holds no secret and no terminal content.
struct StoredSnapshot {
    Id id;
    std::string name;
    std::string json;
    Timestamp createdAt = 0;
    Timestamp modifiedAt = 0;
};
inline constexpr std::size_t kMaxSnapshotBytes = 1 << 20;

/// Something that is opened when the application starts (Phase 15).
struct AutoStartItem {
    enum class Kind { Session, Folder, Snapshot };
    Kind kind = Kind::Session;
    Id id;
    friend bool operator==(const AutoStartItem&, const AutoStartItem&) = default;
};

/// A Quick Connect target used lately: where, never how (no password, no key path, no options).
struct RecentTarget {
    Protocol protocol = Protocol::Ssh;  // Ssh, Telnet or RawTcp
    std::string host;
    int port = 22;
    std::string username;  // Ssh only
    Timestamp lastUsedAt = 0;
};
inline constexpr int kMaxRecentTargets = 50;

/// Application-wide settings (kept apart from per-session settings).
struct ApplicationSettings {
    Id defaultProfileId = kDefaultProfileId;
    LocalShellKind defaultLocalShell = LocalShellKind::Default;
    // Startup behaviour (stored as "startup_behavior"): "none" (empty workspace), "local-shell" (default) or
    // "restore-workspace" (relaunch the saved layout; falls back to a local shell when there is none).
    bool openLocalShellAtStartup = true;
    bool restoreWorkspaceAtStartup = false;

    friend bool operator==(const ApplicationSettings&, const ApplicationSettings&) = default;
};

}  // namespace st::sessions

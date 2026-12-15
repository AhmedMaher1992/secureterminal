#include "sessions/SessionLauncher.h"

#include <cstdlib>

#include "common/Logger.h"
#include "platform/windows/WinError.h"

namespace st::sessions {

using st::platform::win::utf8ToWide;

namespace {

constexpr const char* kLog = "sessions";

Error err(ErrorCode code, std::string message) { return Error{code, std::move(message), {}}; }

st::shell::ShellType shellTypeFor(LocalShellKind kind) {
    switch (kind) {
        case LocalShellKind::Cmd: return st::shell::ShellType::Cmd;
        case LocalShellKind::WindowsPowerShell: return st::shell::ShellType::WindowsPowerShell;
        case LocalShellKind::PowerShell: return st::shell::ShellType::PowerShell;
        default: return st::shell::ShellType::Custom;
    }
}

st::ssh::HostKeyPolicy policyFor(KnownHostPolicy p) {
    switch (p) {
        case KnownHostPolicy::Ask: return st::ssh::HostKeyPolicy::Ask;
        case KnownHostPolicy::AcceptNew: return st::ssh::HostKeyPolicy::AcceptNew;
        case KnownHostPolicy::Strict: return st::ssh::HostKeyPolicy::Strict;
    }
    return st::ssh::HostKeyPolicy::Ask;
}

KnownHostPolicy policyFrom(st::ssh::HostKeyPolicy p) {
    switch (p) {
        case st::ssh::HostKeyPolicy::Ask: return KnownHostPolicy::Ask;
        case st::ssh::HostKeyPolicy::AcceptNew: return KnownHostPolicy::AcceptNew;
        case st::ssh::HostKeyPolicy::Strict: return KnownHostPolicy::Strict;
    }
    return KnownHostPolicy::Ask;
}

st::conn::NewlineMode newlineFor(NewlineMode m) {
    switch (m) {
        case NewlineMode::Cr: return st::conn::NewlineMode::Cr;
        case NewlineMode::CrLf: return st::conn::NewlineMode::CrLf;
        case NewlineMode::Lf: return st::conn::NewlineMode::Lf;
    }
    return st::conn::NewlineMode::Cr;
}

NewlineMode newlineFrom(st::conn::NewlineMode m) {
    switch (m) {
        case st::conn::NewlineMode::Cr: return NewlineMode::Cr;
        case st::conn::NewlineMode::CrLf: return NewlineMode::CrLf;
        case st::conn::NewlineMode::Lf: return NewlineMode::Lf;
    }
    return NewlineMode::Cr;
}

}  // namespace

st::conn::TelnetConfig SessionLauncher::toTelnetConfig(const TelnetSettings& t) {
    st::conn::TelnetConfig c;
    c.endpoint.host = t.host;
    c.endpoint.port = static_cast<std::uint16_t>(t.port);
    c.endpoint.connectTimeout = std::chrono::seconds(t.connectTimeoutSeconds);
    c.terminalType = t.terminalType;
    return c;
}

st::conn::RawTcpConfig SessionLauncher::toRawConfig(const RawTcpSettings& r) {
    st::conn::RawTcpConfig c;
    c.endpoint.host = r.host;
    c.endpoint.port = static_cast<std::uint16_t>(r.port);
    c.endpoint.connectTimeout = std::chrono::seconds(r.connectTimeoutSeconds);
    c.line = {r.localEcho, newlineFor(r.sendNewline), r.receiveLfAsCrLf};
    return c;
}

st::conn::SerialConfig SessionLauncher::toSerialConfig(const SerialSettings& s) {
    st::conn::SerialConfig c;
    c.port = s.port;
    c.baudRate = static_cast<std::uint32_t>(s.baudRate);
    c.dataBits = s.dataBits;
    c.parity = static_cast<st::conn::Parity>(static_cast<int>(s.parity));          // same order by construction
    c.stopBits = static_cast<st::conn::StopBits>(static_cast<int>(s.stopBits));
    c.flowControl = static_cast<st::conn::FlowControl>(static_cast<int>(s.flowControl));
    c.dtr = s.dtr;
    c.rts = s.rts;
    c.line = {s.localEcho, newlineFor(s.sendNewline), s.receiveLfAsCrLf};
    return c;
}

SavedSession SessionLauncher::fromTelnetConfig(const st::conn::TelnetConfig& c, std::string name) {
    SavedSession s;
    s.name = std::move(name);
    s.protocol = Protocol::Telnet;
    s.telnet.host = c.endpoint.host;
    s.telnet.port = c.endpoint.port;
    s.telnet.connectTimeoutSeconds = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(c.endpoint.connectTimeout).count());
    s.telnet.terminalType = c.terminalType;
    return s;
}

SavedSession SessionLauncher::fromRawConfig(const st::conn::RawTcpConfig& c, std::string name) {
    SavedSession s;
    s.name = std::move(name);
    s.protocol = Protocol::RawTcp;
    s.raw.host = c.endpoint.host;
    s.raw.port = c.endpoint.port;
    s.raw.connectTimeoutSeconds = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(c.endpoint.connectTimeout).count());
    s.raw.localEcho = c.line.localEcho;
    s.raw.sendNewline = newlineFrom(c.line.sendNewline);
    s.raw.receiveLfAsCrLf = c.line.receiveLfAsCrLf;
    return s;
}

SavedSession SessionLauncher::fromSerialConfig(const st::conn::SerialConfig& c, std::string name) {
    SavedSession s;
    s.name = std::move(name);
    s.protocol = Protocol::Serial;
    s.serial.port = c.port;
    s.serial.baudRate = static_cast<int>(c.baudRate);
    s.serial.dataBits = c.dataBits;
    s.serial.parity = static_cast<SerialParity>(static_cast<int>(c.parity));
    s.serial.stopBits = static_cast<SerialStopBits>(static_cast<int>(c.stopBits));
    s.serial.flowControl = static_cast<SerialFlowControl>(static_cast<int>(c.flowControl));
    s.serial.dtr = c.dtr;
    s.serial.rts = c.rts;
    s.serial.localEcho = c.line.localEcho;
    s.serial.sendNewline = newlineFrom(c.line.sendNewline);
    s.serial.receiveLfAsCrLf = c.line.receiveLfAsCrLf;
    return s;
}

st::ssh::SshSessionConfig SessionLauncher::toSshConfig(const SshSettings& s) {
    st::ssh::SshSessionConfig c;
    c.host = s.host;
    c.port = static_cast<std::uint16_t>(s.port);
    c.username = s.username;
    switch (s.auth) {
        case SshAuthMethod::Automatic: break;  // the library defaults: agent, keyboard-interactive, password
        case SshAuthMethod::Password: c.authMethods = {{st::ssh::AuthMethodKind::Password, {}}}; break;
        case SshAuthMethod::PublicKey: c.authMethods = {{st::ssh::AuthMethodKind::PublicKey, s.privateKeyPath}}; break;
        case SshAuthMethod::KeyboardInteractive: c.authMethods = {{st::ssh::AuthMethodKind::KeyboardInteractive, {}}}; break;
        case SshAuthMethod::Agent: c.authMethods = {{st::ssh::AuthMethodKind::Agent, {}}}; break;
    }
    c.hostKeyPolicy = policyFor(s.hostKeyPolicy);
    c.terminalType = s.terminalType;
    c.keepalive.enabled = s.keepaliveEnabled;
    c.keepalive.interval = std::chrono::seconds(s.keepaliveIntervalSeconds);
    c.keepalive.countMax = s.keepaliveCountMax;
    c.timeouts.connect = std::chrono::seconds(s.connectTimeoutSeconds);
    c.jumpChain = s.jumpChain;
    c.forwardAgent = s.forwardAgent;
    c.environment = s.environment;
    c.startupCommand = s.startupCommand;
    // Diagnostics/tests: SECURETERMINAL_AGENT_PIPE names another local agent pipe (validated; ignored when invalid).
    {
        char* pipe = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&pipe, &length, "SECURETERMINAL_AGENT_PIPE") == 0 && pipe != nullptr &&
            st::ssh::agent::isValidAgentPipePath(pipe)) {
            c.agentSource = {st::ssh::agent::AgentKind::Pipe, pipe};
        }
        std::free(pipe);
    }
    return c;
}

SavedSession SessionLauncher::fromSshConfig(const st::ssh::SshSessionConfig& c, std::string name) {
    SavedSession s;
    s.name = std::move(name);
    s.protocol = Protocol::Ssh;
    s.ssh.host = c.host;
    s.ssh.port = c.port;
    s.ssh.username = c.username;
    s.ssh.auth = SshAuthMethod::Automatic;
    if (c.authMethods.size() == 1) {
        switch (c.authMethods.front().kind) {
            case st::ssh::AuthMethodKind::Password: s.ssh.auth = SshAuthMethod::Password; break;
            case st::ssh::AuthMethodKind::PublicKey:
                s.ssh.auth = SshAuthMethod::PublicKey;
                s.ssh.privateKeyPath = c.authMethods.front().privateKeyPath;
                break;
            case st::ssh::AuthMethodKind::KeyboardInteractive: s.ssh.auth = SshAuthMethod::KeyboardInteractive; break;
            case st::ssh::AuthMethodKind::Agent: s.ssh.auth = SshAuthMethod::Agent; break;
        }
    }
    s.ssh.hostKeyPolicy = policyFrom(c.hostKeyPolicy);
    s.ssh.terminalType = c.terminalType;
    s.ssh.keepaliveEnabled = c.keepalive.enabled;
    s.ssh.keepaliveIntervalSeconds = static_cast<int>(c.keepalive.interval.count());
    s.ssh.keepaliveCountMax = c.keepalive.countMax;
    s.ssh.connectTimeoutSeconds = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(c.timeouts.connect).count());
    return s;
}

Result<LaunchPlan> SessionLauncher::toRuntime(const SavedSession& s, const TerminalProfile& profile, const ApplicationSettings& settings,
                                              const st::shell::DiscoveryEnvironment& discovery,
                                              std::optional<st::security::SecureString> secret) {
    if (!s.enabled) {
        return err(ErrorCode::Validation, "This session is disabled. Enable it in the session editor to connect.");
    }
    LaunchPlan plan;
    plan.sessionId = s.id;
    plan.title = s.name;
    plan.protocol = s.protocol;
    plan.profile = profile;

    if (s.protocol == Protocol::Ssh) {
        if (hasErrors(validate(s))) {
            return err(ErrorCode::Validation, "The saved SSH settings are invalid; open the session editor to fix them.");
        }
        plan.ssh = toSshConfig(s.ssh);
        if (secret) {
            if (credentialKindFor(s) == CredentialKind::Passphrase) {
                plan.passphrase = std::move(*secret);
            } else {
                plan.password = std::move(*secret);
            }
        }
        return plan;
    }
    if (s.protocol == Protocol::Telnet || s.protocol == Protocol::RawTcp || s.protocol == Protocol::Serial) {
        if (hasErrors(validate(s))) {
            return err(ErrorCode::Validation, std::string("The saved ") + displayName(s.protocol) +
                                                  " settings are invalid; open the session editor to fix them.");
        }
        if (s.protocol == Protocol::Telnet) plan.telnet = toTelnetConfig(s.telnet);
        else if (s.protocol == Protocol::RawTcp) plan.raw = toRawConfig(s.raw);
        else plan.serial = toSerialConfig(s.serial);
        return plan;  // `secret` is dropped unused: logon actions read the credential store themselves
    }

    const auto shells = st::shell::discoverShells(discovery);
    std::optional<st::shell::ShellInfo> shell;
    LocalShellKind kind = s.local.shell == LocalShellKind::Default ? settings.defaultLocalShell : s.local.shell;
    if (kind == LocalShellKind::Default) {
        shell = st::shell::preferredShell(shells);
    } else if (kind == LocalShellKind::Custom) {
        shell = st::shell::shellFromPath(utf8ToWide(s.local.executable), discovery);
    } else {
        for (const auto& candidate : shells) {
            if (candidate.type == shellTypeFor(kind)) {
                shell = candidate;
                break;
            }
        }
    }
    if (!shell) {
        return err(ErrorCode::NotFound, kind == LocalShellKind::Custom
                                            ? "The shell executable '" + s.local.executable + "' was not found."
                                            : std::string("The configured shell (") + toDb(kind) + ") is not installed on this computer.");
    }
    st::shell::LocalShellConfig config;
    config.shell = *shell;
    switch (s.local.workingDirMode) {
        case WorkingDirMode::Home: config.workingDirectoryMode = st::shell::WorkingDirectoryMode::Home; break;
        case WorkingDirMode::Configured:
            config.workingDirectoryMode = st::shell::WorkingDirectoryMode::Configured;
            config.workingDirectory = utf8ToWide(s.local.workingDirectory);
            break;
        case WorkingDirMode::Inherit: config.workingDirectoryMode = st::shell::WorkingDirectoryMode::Inherit; break;
    }
    for (const auto& e : s.local.environment) {
        config.environment.push_back({utf8ToWide(e.name), e.value ? std::optional<std::wstring>(utf8ToWide(*e.value)) : std::nullopt});
    }
    plan.local = std::move(config);
    return plan;
}

// A jump hop may refer to a saved session: it then inherits that session's authentication settings (when it has none
// of its own) and its stored secret. Secrets only travel inside the plan; nothing is cached here.
void SessionLauncher::resolveHops(LaunchPlan& plan) {
    auto& chain = plan.ssh->jumpChain;
    plan.hopPasswords.resize(chain.size());
    plan.hopPassphrases.resize(chain.size());
    for (std::size_t i = 0; i < chain.size(); ++i) {
        auto& hop = chain[i];
        if (hop.savedSessionId.empty()) {
            continue;
        }
        auto ref = m_manager.getSession(hop.savedSessionId);
        if (ref.ok()) m_manager.resolveCredentialSet(ref.value());
        if (!ref.ok() || ref.value().protocol != Protocol::Ssh) {
            plan.warnings.push_back("Jump host " + std::to_string(i + 1) + ": the saved session it refers to no longer exists; you will be asked for credentials.");
            continue;
        }
        if (hop.authMethods.empty()) {
            hop.authMethods = toSshConfig(ref.value().ssh).authMethods;
        }
        if (hop.username.empty()) {
            hop.username = ref.value().ssh.username;
        }
        auto loaded = m_manager.loadSecret(hop.savedSessionId);
        if (loaded.ok() && loaded.value().secret) {
            if (credentialKindFor(ref.value()) == CredentialKind::Passphrase) {
                plan.hopPassphrases[i] = std::move(*loaded.value().secret);
            } else {
                plan.hopPasswords[i] = std::move(*loaded.value().secret);
            }
        }
    }
}

Result<LaunchPlan> SessionLauncher::prepare(const Id& sessionId) {
    auto session = m_manager.getSession(sessionId);
    if (!session.ok()) {
        return session.error();
    }
    m_manager.resolveCredentialSet(session.value());  // the set's user name; its secret comes from loadSecret() below
    auto profile = m_manager.profileFor(session.value());
    if (!profile.ok()) {
        return profile.error();
    }
    auto settings = m_manager.applicationSettings();
    if (!settings.ok()) {
        return settings.error();
    }
    // Only SSH hands a secret to its transport. Telnet, raw TCP and serial sessions keep theirs in the store until a
    // "saved secret" logon step asks for it.
    LoadedSecret loaded;
    if (session.value().protocol == Protocol::Ssh) {
        auto read = m_manager.loadSecret(sessionId);
        if (!read.ok()) {
            return read.error();
        }
        loaded = std::move(read).value();
    }
    auto plan = toRuntime(session.value(), profile.value(), settings.value(), m_discovery, std::move(loaded.secret));
    if (!plan.ok()) {
        return plan;
    }
    switch (loaded.state) {
        case SecretState::Missing:
            plan.value().warnings.push_back("The saved password or passphrase is no longer in the Windows credential store; you will be asked for it.");
            break;
        case SecretState::StoreUnavailable:
            plan.value().warnings.push_back("The Windows credential store could not be read; you will be asked for the password or passphrase.");
            break;
        default: break;
    }
    if (plan.value().ssh) {
        resolveHops(plan.value());
    }
    if (auto st = m_manager.recordLastUsed(sessionId); !st.ok()) {
        ST_WARN(kLog, "could not record the use of session {}: {}", sessionId, st.error().message);
    }
    ST_INFO(kLog, "launching session {} ({})", sessionId, toDb(session.value().protocol));
    return plan;
}

}  // namespace st::sessions

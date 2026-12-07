#pragma once

#include <optional>
#include <string>
#include <vector>

#include "conn/ConnConfig.h"
#include "security/SecureString.h"
#include "sessions/Model.h"
#include "sessions/Result.h"
#include "sessions/SessionManager.h"
#include "shell/LocalShellConfig.h"
#include "ssh/SshConfig.h"

namespace st::sessions {

/// Everything needed to start one connection, as plain values. This is the "ActiveSession" configuration:
/// it is a snapshot, so editing or deleting the saved session afterwards cannot affect a connection that
/// was built from this plan. The secrets are SecureStrings meant to be moved into the transport.
struct LaunchPlan {
    Id sessionId;
    std::string title;
    Protocol protocol = Protocol::LocalShell;
    std::optional<st::shell::LocalShellConfig> local;
    std::optional<st::ssh::SshSessionConfig> ssh;
    // Phase 10. These carry no secret: a "saved secret" logon step reads the credential store when it runs.
    std::optional<st::conn::TelnetConfig> telnet;
    std::optional<st::conn::RawTcpConfig> raw;
    std::optional<st::conn::SerialConfig> serial;
    st::security::SecureString password;     // first password attempt (SSH, Password/Automatic)
    st::security::SecureString passphrase;   // key passphrase (SSH, PublicKey)
    // Per jump hop (index = position in ssh->jumpChain): the saved secret of the saved session the hop refers to.
    std::vector<st::security::SecureString> hopPasswords;
    std::vector<st::security::SecureString> hopPassphrases;
    TerminalProfile profile;
    std::vector<std::string> warnings;       // e.g. "the saved password is missing from the credential store"
};

/// Converts saved configuration into runtime configuration. Knows nothing about transports, widgets or SQL.
class SessionLauncher {
public:
    SessionLauncher(SessionManager& manager, st::shell::DiscoveryEnvironment discovery)
        : m_manager(manager), m_discovery(std::move(discovery)) {}

    /// Loads the session, its profile and its secret, records the use, and returns the runtime plan.
    [[nodiscard]] Result<LaunchPlan> prepare(const Id& sessionId);

    /// The pure part (no database, no credential store): saved settings -> runtime configuration.
    [[nodiscard]] static Result<LaunchPlan> toRuntime(const SavedSession& session, const TerminalProfile& profile,
                                                      const ApplicationSettings& settings,
                                                      const st::shell::DiscoveryEnvironment& discovery,
                                                      std::optional<st::security::SecureString> secret);

    /// Saved SSH settings -> the SSH layer's configuration (no secrets).
    [[nodiscard]] static st::ssh::SshSessionConfig toSshConfig(const SshSettings& ssh);
    [[nodiscard]] static st::conn::TelnetConfig toTelnetConfig(const TelnetSettings& telnet);
    [[nodiscard]] static st::conn::RawTcpConfig toRawConfig(const RawTcpSettings& raw);
    [[nodiscard]] static st::conn::SerialConfig toSerialConfig(const SerialSettings& serial);
    /// Quick Connect -> Save As for the Phase 10 protocols.
    [[nodiscard]] static SavedSession fromTelnetConfig(const st::conn::TelnetConfig& config, std::string name);
    [[nodiscard]] static SavedSession fromRawConfig(const st::conn::RawTcpConfig& config, std::string name);
    [[nodiscard]] static SavedSession fromSerialConfig(const st::conn::SerialConfig& config, std::string name);
    /// Runtime SSH configuration -> saved settings, used by "Quick Connect -> Save As".
    [[nodiscard]] static SavedSession fromSshConfig(const st::ssh::SshSessionConfig& config, std::string name);

private:
    SessionManager& m_manager;
    st::shell::DiscoveryEnvironment m_discovery;
    void resolveHops(LaunchPlan& plan);
};

}  // namespace st::sessions

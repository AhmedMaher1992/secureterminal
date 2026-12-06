#pragma once

#include <functional>
#include <optional>
#include <stop_token>
#include <string>

#include "security/HostKeyStore.h"
#include "ssh/SshConfig.h"
#include "ssh/SshInteraction.h"
#include "ssh/SshTypes.h"
#include "ssh/net/Net.h"

namespace st::ssh {

class SshConnection;

/// Everything the connect/verify/authenticate sequence needs. Shared by the terminal session and the SFTP
/// service, so both obey exactly one host-key policy, one known-hosts store and one authentication implementation.
struct HandshakeEnv {
    const SshSessionConfig& config;
    st::security::HostKeyStore& hostKeys;
    SshInteraction& interaction;
    std::function<void(const std::string&)> notice;  // user-visible, non-fatal remarks (never secrets)
};

/// Host-key check: store lookup, policy, interactive decision. Changed keys are rejected unless the user explicitly
/// replaces them; revoked keys are always rejected.
[[nodiscard]] std::optional<SshError> verifyHostKey(const HandshakeEnv& env, SshConnection& connection, std::stop_token stop);

/// Tries the configured authentication methods in order (agent, key + passphrase prompt, keyboard-interactive, password).
[[nodiscard]] std::optional<SshError> authenticate(const HandshakeEnv& env, SshConnection& connection, std::stop_token stop);

/// Like establish(), but over an already connected byte stream (	ransport, e.g. the end of a jump tunnel). An invalid
/// socket means: connect directly to config.host:port. Jump chains in env.config are ignored here.
[[nodiscard]] std::optional<SshError> establishOnSocket(const HandshakeEnv& env, SshConnection& connection, std::stop_token stop,
                                                        const std::function<void(SshState)>& onState, net::UniqueSocket transport);

/// TCP connect (through the jump chain, if configured), SSH handshake, host-key verification and authentication. `onState` receives Connecting,
/// TransportEstablished, KeyExchange, HostKeyVerification, Authenticating and Authenticated, in that order.
/// Runs on the worker thread that owns `connection`; returns an error or nullopt when authenticated.
[[nodiscard]] std::optional<SshError> establish(const HandshakeEnv& env, SshConnection& connection, std::stop_token stop,
                                                const std::function<void(SshState)>& onState);

}  // namespace st::ssh

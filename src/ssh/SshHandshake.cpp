#include "ssh/SshHandshake.h"
#include "ssh/JumpTunnel.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "common/Logger.h"
#include "ssh/SshConnection.h"

namespace st::ssh {

namespace {

constexpr const char* kLog = "ssh";
std::optional<std::string> readSmallFile(const std::string& utf8Path) {
    std::ifstream in(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8Path.data()), utf8Path.size())),
                     std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (content.size() > (1u << 20)) {
        st::security::secureZero(content.data(), content.size());
        return std::nullopt;
    }
    return content;
}

bool offers(const std::vector<AuthMethodKind>& offered, AuthMethodKind kind) {
    return std::find(offered.begin(), offered.end(), kind) != offered.end();
}

std::string offeredList(const std::vector<AuthMethodKind>& offered) {
    std::string out;
    for (auto k : offered) {
        if (k == AuthMethodKind::Agent) {
            continue;  // same wire method as publickey
        }
        out += (out.empty() ? "" : ", ") + std::string(toString(k));
    }
    return out.empty() ? "none" : out;
}


}  // namespace

std::optional<SshError> verifyHostKey(const HandshakeEnv& env, SshConnection& connection, std::stop_token stop) {
    auto result = connection.serverKey();
    if (auto* e = std::get_if<SshError>(&result)) {
        return *e;
    }
    const ServerKey key = std::get<ServerKey>(result);
    const st::security::HostKeyRecord record{env.config.host, env.config.port, key.type, key.base64};
    const st::security::HostKeyLookup lookup = env.hostKeys.lookup(record);
    ST_INFO(kLog, "host key {} {} is {}", key.type, key.sha256, st::security::toString(lookup.match));

    switch (lookup.match) {
        case st::security::HostKeyMatch::Match:
            return std::nullopt;
        case st::security::HostKeyMatch::Revoked:
            return SshError{SshErrorKind::HostKeyRevoked, "The server's host key has been revoked (" + key.sha256 + ")", {}};
        case st::security::HostKeyMatch::Unknown:
        case st::security::HostKeyMatch::Changed:
            break;
    }

    const bool changed = lookup.match == st::security::HostKeyMatch::Changed;
    HostKeyPrompt prompt;
    prompt.host = env.config.host;
    prompt.port = env.config.port;
    prompt.keyType = key.type;
    prompt.sha256 = key.sha256;
    prompt.md5 = key.md5;
    prompt.status = lookup.match;
    for (const auto& stored : lookup.stored) {
        prompt.storedFingerprints.push_back(sha256Fingerprint(stored.keyType, stored.keyBase64).value_or("(unreadable stored key)"));
    }
    const SshError rejected = changed
        ? SshError{SshErrorKind::HostKeyChanged,
                   "HOST KEY CHANGED for " + env.config.host + ": the connection was rejected. This can mean the server was "
                   "reinstalled, or that someone is intercepting the connection.",
                   "presented " + key.type + " " + key.sha256}
        : SshError{SshErrorKind::HostKeyRejected, "The host key of " + env.config.host + " was not accepted", "presented " + key.type + " " + key.sha256};

    HostKeyDecision decision = HostKeyDecision::Reject;
    if (changed) {
        // A changed key is never accepted by policy; only an explicit interactive decision can override it.
        if (env.config.hostKeyPolicy == HostKeyPolicy::Ask) {
            decision = env.interaction.confirmHostKey(prompt, stop);
        }
    } else {
        switch (env.config.hostKeyPolicy) {
            case HostKeyPolicy::Strict: decision = HostKeyDecision::Reject; break;
            case HostKeyPolicy::AcceptNew: decision = HostKeyDecision::AcceptAndSave; break;
            case HostKeyPolicy::Ask: decision = env.interaction.confirmHostKey(prompt, stop); break;
        }
    }
    if (stop.stop_requested()) {
        return SshError{SshErrorKind::Cancelled, "Connection cancelled", {}};
    }
    switch (decision) {
        case HostKeyDecision::Reject:
            return rejected;
        case HostKeyDecision::AcceptOnce:
            return std::nullopt;
        case HostKeyDecision::AcceptAndSave:
            if (changed) {
                return rejected;  // saving over an existing key requires ReplaceAndSave
            }
            if (!env.hostKeys.add(record)) {
                env.notice("The host key was accepted but could not be saved to the known-hosts file.");
            }
            return std::nullopt;
        case HostKeyDecision::ReplaceAndSave:
            if (!(changed ? env.hostKeys.replace(record) : env.hostKeys.add(record))) {
                env.notice("The host key was accepted but could not be saved to the known-hosts file.");
            }
            return std::nullopt;
    }
    return rejected;
}


std::optional<SshError> authenticate(const HandshakeEnv& env, SshConnection& connection, std::stop_token stop) {
    std::vector<AuthMethodKind> offered;
    AuthOutcome first = connection.beginAuthentication(env.config.timeouts.authentication, offered);
    if (first.status == AuthStatus::Failed) {
        return first.error;
    }
    if (first.status == AuthStatus::Success) {
        return std::nullopt;  // the server accepts "none"
    }
    ST_INFO(kLog, "server offers: {}", offeredList(offered));

    bool attempted = false;
    bool cancelled = false;
    const auto timeout = env.config.timeouts.authentication;

    for (const AuthMethod& method : env.config.authMethods) {
        if (stop.stop_requested()) {
            return SshError{SshErrorKind::Cancelled, "Connection cancelled", {}};
        }
        if (!offers(offered, method.kind)) {
            continue;
        }
        attempted = true;
        AuthOutcome outcome;
        switch (method.kind) {
            case AuthMethodKind::Agent:
                outcome = connection.authAgent(env.config.agentSocketPath, timeout);
                if (!outcome.error.detail.empty()) {
                    ST_DEBUG(kLog, "agent: {}", outcome.error.detail);
                }
                break;
            case AuthMethodKind::PublicKey: {
                auto content = readSmallFile(method.privateKeyPath);
                if (!content) {
                    env.notice("Cannot read the private key file " + method.privateKeyPath);
                    ST_WARN(kLog, "private key file is not readable");
                    continue;
                }
                const auto encrypted = privateKeyIsEncrypted(method.privateKeyPath);
                if (!encrypted) {
                    st::security::secureZero(content->data(), content->size());
                    env.notice("The private key file is not a recognized private key: " + method.privateKeyPath);
                    continue;
                }
                bool bad = false;
                if (!*encrypted) {
                    outcome = connection.authPublicKey(*content, nullptr, timeout, bad);
                } else {
                    for (int attempt = 0; attempt < 3 && !cancelled; ++attempt) {
                        auto pass = env.interaction.passphrase(method.privateKeyPath, stop);
                        if (!pass) {
                            cancelled = true;
                            break;
                        }
                        outcome = connection.authPublicKey(*content, &*pass, timeout, bad);
                        if (!bad) {
                            break;
                        }
                        env.notice("Wrong passphrase for the private key.");
                    }
                }
                st::security::secureZero(content->data(), content->size());
                if (bad && !cancelled) {
                    ST_WARN(kLog, "private key could not be loaded (wrong passphrase or unsupported format)");
                }
                break;
            }
            case AuthMethodKind::KeyboardInteractive:
                outcome = connection.authKeyboardInteractive(env.interaction, timeout);
                break;
            case AuthMethodKind::Password:
                for (int attempt = 0; attempt < 3; ++attempt) {
                    auto password = env.interaction.password(env.config.username, env.config.host,
                                                            attempt == 0 ? PasswordReason::First : PasswordReason::Retry, stop);
                    if (!password) {
                        cancelled = true;
                        break;
                    }
                    outcome = connection.authPassword(*password, timeout);
                    if (outcome.status != AuthStatus::Denied) {
                        break;
                    }
                }
                break;
        }
        if (stop.stop_requested()) {
            return SshError{SshErrorKind::Cancelled, "Connection cancelled", {}};
        }
        if (cancelled) {
            return SshError{SshErrorKind::AuthCancelled, "Authentication cancelled", {}};
        }
        if (outcome.status == AuthStatus::Failed) {
            return outcome.error;
        }
        if (outcome.status == AuthStatus::Success) {
            ST_INFO(kLog, "authenticated with {}", toString(method.kind));
            return std::nullopt;
        }
        if (outcome.status == AuthStatus::Partial) {
            ST_INFO(kLog, "{} accepted partially, continuing", toString(method.kind));
        }
    }
    if (!attempted) {
        return SshError{SshErrorKind::NoAuthMethods,
                        "None of the configured authentication methods is accepted by the server", "server offers: " + offeredList(offered)};
    }
    return SshError{SshErrorKind::AuthenticationFailed, "Authentication failed for " + env.config.username + "@" + env.config.host,
                    "server offers: " + offeredList(offered)};
}


std::optional<SshError> establishOnSocket(const HandshakeEnv& env, SshConnection& connection, std::stop_token stop,
                                          const std::function<void(SshState)>& onState, net::UniqueSocket transport) {
    const auto state = [&](SshState s) {
        if (onState) {
            onState(s);
        }
    };
    ST_INFO(kLog, "connecting to {}:{} (libssh {})", env.config.host, env.config.port, libraryVersion());
    state(SshState::Connecting);
    if (!transport.valid()) {
        net::ConnectOptions options;
        options.host = env.config.host;
        options.port = env.config.port;
        options.timeout = env.config.timeouts.connect;
        options.keepalive = env.config.keepalive.enabled;
        options.keepaliveInterval = env.config.keepalive.interval;
        options.keepaliveCount = env.config.keepalive.countMax;
        auto socket = net::connectTcp(options, stop);
        if (auto* e = std::get_if<SshError>(&socket)) {
            return *e;
        }
        transport = std::move(std::get<net::UniqueSocket>(socket));
    }
    state(SshState::TransportEstablished);
    const auto trusted = env.hostKeys.trustedKeyTypes(env.config.host, env.config.port);
    if (auto e = connection.attach(std::move(transport), env.config, trusted)) {
        return e;
    }
    state(SshState::KeyExchange);
    if (auto e = connection.handshake(env.config.timeouts.handshake)) {
        return e;
    }
    state(SshState::HostKeyVerification);
    if (auto e = verifyHostKey(env, connection, stop)) {
        return e;
    }
    state(SshState::Authenticating);
    if (auto e = authenticate(env, connection, stop)) {
        return e;
    }
    state(SshState::Authenticated);
    return std::nullopt;
}

std::optional<SshError> establish(const HandshakeEnv& env, SshConnection& connection, std::stop_token stop,
                                  const std::function<void(SshState)>& onState) {
    if (env.config.jumpChain.empty()) {
        return establishOnSocket(env, connection, stop, onState, {});
    }
    if (onState) {
        onState(SshState::Connecting);
    }
    auto opened = JumpTunnel::open(env, stop);
    if (auto* e = std::get_if<SshError>(&opened)) {
        return *e;  // already names the failing hop
    }
    auto tunnel = std::move(std::get<std::shared_ptr<JumpTunnel>>(opened));
    net::UniqueSocket socket = tunnel->takeSocket();
    connection.adoptTransport(tunnel);
    auto error = establishOnSocket(env, connection, stop, onState, std::move(socket));
    if (error) {
        if (const std::string why = tunnel->failure(); !why.empty()) {
            error->detail = why + (error->detail.empty() ? "" : "; " + error->detail);
        }
        error->message = "Target " + env.config.host + " (through " + std::to_string(env.config.jumpChain.size()) +
                         " jump host" + (env.config.jumpChain.size() == 1 ? "" : "s") + "): " + error->message;
    }
    return error;
}

}  // namespace st::ssh
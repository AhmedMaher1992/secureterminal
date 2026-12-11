#include "ssh/SshConnection.h"

#include <libssh/libssh.h>

#include "common/Logger.h"
#include "ssh/agent/AgentBridge.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

namespace st::ssh {

void ensureLibraryInit() {
    static std::once_flag once;
    std::call_once(once, [] { ssh_init(); });
}

namespace {

using Clock = std::chrono::steady_clock;


std::filesystem::path pathFromUtf8(const std::string& s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

bool containsNoCase(const std::string& haystack, const char* needle) {
    std::string h = haystack;
    std::transform(h.begin(), h.end(), h.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return h.find(needle) != std::string::npos;
}

// Algorithm names to request for a stored key type.
std::vector<std::string> algorithmsFor(const std::string& keyType) {
    if (keyType == "ssh-rsa") {
        return {"rsa-sha2-512", "rsa-sha2-256"};
    }
    return {keyType};
}

std::string hostKeyPreference(const std::vector<std::string>& trusted) {
    static const std::vector<std::string> defaults = {"ssh-ed25519",       "ecdsa-sha2-nistp521", "ecdsa-sha2-nistp384",
                                                      "ecdsa-sha2-nistp256", "rsa-sha2-512",        "rsa-sha2-256"};
    std::vector<std::string> order;
    auto push = [&](const std::string& a) {
        if (std::find(order.begin(), order.end(), a) == order.end()) {
            order.push_back(a);
        }
    };
    for (const auto& t : trusted) {
        for (const auto& a : algorithmsFor(t)) {
            if (std::find(defaults.begin(), defaults.end(), a) != defaults.end()) {
                push(a);
            }
        }
    }
    for (const auto& d : defaults) {
        push(d);
    }
    std::string out;
    for (const auto& a : order) {
        out += (out.empty() ? "" : ",") + a;
    }
    return out;
}

std::string takeString(char* p) {
    std::string s = p != nullptr ? p : "";
    if (p != nullptr) {
        ssh_string_free_char(p);
    }
    return s;
}

std::optional<std::string> fingerprint(ssh_key key, enum ssh_publickey_hash_type type) {
    unsigned char* hash = nullptr;
    std::size_t length = 0;
    if (ssh_get_publickey_hash(key, type, &hash, &length) != SSH_OK) {
        return std::nullopt;
    }
    std::string fp = takeString(ssh_get_fingerprint_hash(type, hash, length));
    ssh_clean_pubkey_hash(&hash);
    if (fp.empty()) {
        return std::nullopt;
    }
    return fp;
}

}  // namespace

std::string libraryVersion() { return ssh_version(0); }

std::optional<std::string> sha256Fingerprint(const std::string& keyType, const std::string& base64) {
    ensureLibraryInit();
    const enum ssh_keytypes_e type = ssh_key_type_from_name(keyType.c_str());
    if (type == SSH_KEYTYPE_UNKNOWN) {
        return std::nullopt;
    }
    ssh_key key = nullptr;
    if (ssh_pki_import_pubkey_base64(base64.c_str(), type, &key) != SSH_OK) {
        return std::nullopt;
    }
    auto fp = fingerprint(key, SSH_PUBLICKEY_HASH_SHA256);
    ssh_key_free(key);
    return fp;
}

std::optional<bool> privateKeyIsEncrypted(const std::string& utf8Path) {
    std::ifstream in(pathFromUtf8(utf8Path), std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (text.size() > (1u << 20)) {
        return std::nullopt;
    }
    return privateKeyTextIsEncrypted(text);
}

std::optional<bool> privateKeyTextIsEncrypted(std::string_view text) {
    const std::string_view begin = "-----BEGIN OPENSSH PRIVATE KEY-----";
    const auto b = text.find(begin);
    if (b == std::string::npos) {
        if (text.find("ENCRYPTED") != std::string::npos) {  // PKCS#8 or "Proc-Type: 4,ENCRYPTED"
            return true;
        }
        // Traditional unencrypted PEM (RSA/EC/PKCS#8) or something unrecognized.
        return text.find("PRIVATE KEY-----") != std::string::npos ? std::optional<bool>(false) : std::nullopt;
    }
    const auto e = text.find("-----END OPENSSH PRIVATE KEY-----", b);
    if (e == std::string::npos) {
        return std::nullopt;
    }
    // Decode the first few bytes of the base64 body to read the cipher name.
    std::string body;
    for (std::size_t i = b + begin.size(); i < e; ++i) {
        const char c = text[i];
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '+' || c == '/') {
            body += c;
        }
    }
    if (body.size() < 64) {
        return std::nullopt;
    }
    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        return c == '+' ? 62 : 63;
    };
    std::string raw;
    for (std::size_t i = 0; i + 3 < body.size() && raw.size() < 48; i += 4) {
        const int n = (value(body[i]) << 18) | (value(body[i + 1]) << 12) | (value(body[i + 2]) << 6) | value(body[i + 3]);
        raw += static_cast<char>((n >> 16) & 0xff);
        raw += static_cast<char>((n >> 8) & 0xff);
        raw += static_cast<char>(n & 0xff);
    }
    static const char magic[] = "openssh-key-v1";
    if (raw.size() < sizeof magic + 4 || std::memcmp(raw.data(), magic, sizeof magic) != 0) {
        return std::nullopt;
    }
    std::size_t pos = sizeof magic;  // includes the trailing NUL
    const auto len = (static_cast<unsigned char>(raw[pos]) << 24) | (static_cast<unsigned char>(raw[pos + 1]) << 16) |
                     (static_cast<unsigned char>(raw[pos + 2]) << 8) | static_cast<unsigned char>(raw[pos + 3]);
    pos += 4;
    if (pos + static_cast<std::size_t>(len) > raw.size()) {
        return std::nullopt;
    }
    return raw.substr(pos, static_cast<std::size_t>(len)) != "none";
}

// ------------------------------------------------------------ SshConnection

SshConnection::SshConnection(net::SocketWaiter& waiter, std::stop_token stop) : m_waiter(waiter), m_stop(std::move(stop)) {
    ensureLibraryInit();
}

SshConnection::~SshConnection() { disconnect(); }

bool SshConnection::isConnected() const noexcept { return m_session != nullptr && ssh_is_connected(m_session) != 0; }

bool SshConnection::sendKeepalive() noexcept { return m_session != nullptr && ssh_send_ignore(m_session, "keepalive") == SSH_OK; }

std::atomic<int> SshConnection::s_doubleCloses{0};

void SshConnection::disconnect() noexcept {
    m_waiter.detach();
    m_newAgentChannels.clear();  // freed with the session
    m_agentForwarding = false;
    if (m_session != nullptr) {
        if (m_connectStarted && ssh_is_connected(m_session) != 0) {
            // libssh 0.11 never closes a socket handed over with SSH_OPTIONS_FD in ssh_disconnect(): it sends the
            // disconnect message, then forgets the descriptor, so ssh_free() would not close it either. One socket per
            // politely closed connection leaked (Phase 12 soak test). While the session is alive libssh has not closed
            // the descriptor (its own close-on-write-error path clears `alive` first), so it is closed here exactly once.
            // When the session is no longer alive, ssh_free() still closes it, as before.
            // Phase 13: the close is checked. If a future libssh closes the descriptor itself, it is no longer a socket
            // here: nothing is closed twice and a warning (without data) is logged; test_ssh_integration's
            // libsshLeavesAHandedOverSocketOpen fails for such a libssh. See docs/decisions.md (Phase 13).
            const socket_t fd = ssh_get_fd(m_session);
            ssh_disconnect(m_session);
            if (fd != SSH_INVALID_SOCKET) {
                int error = 0;
                switch (net::closeSocketChecked(static_cast<net::SocketHandle>(fd), &error)) {
                    case net::CloseResult::Closed: break;
                    case net::CloseResult::NotASocket:
                        s_doubleCloses.fetch_add(1);
                        ST_WARN("ssh", "the SSH socket was already closed after ssh_disconnect (libssh closes it itself now?)");
                        break;
                    case net::CloseResult::Failed: ST_WARN("ssh", "closing the SSH socket failed (error {})", error); break;
                }
            }
        }
        ssh_free(m_session);
        m_session = nullptr;
    }
    m_pendingSocket.reset();  // closes the socket if libssh never took it
    m_transport.reset();      // a jump tunnel outlives the session that runs over it
}

std::optional<SshError> SshConnection::attach(net::UniqueSocket socket, const SshSessionConfig& config,
                                              const std::vector<std::string>& trustedKeyTypes) {
    m_pendingSocket = std::move(socket);
    m_session = ssh_new();
    if (m_session == nullptr) {
        return SshError{SshErrorKind::Internal, "Cannot create an SSH session", {}};
    }
    const unsigned int port = config.port;
    int verbosity = SSH_LOG_NOLOG;
    {
        // Diagnostics only: ST_SSH_LIBLOG=1..4 makes libssh log to stderr (never includes secrets at <=3).
        char* env = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&env, &length, "ST_SSH_LIBLOG") == 0 && env != nullptr) {
            verbosity = std::clamp(std::atoi(env), 0, 3);
            std::free(env);
        }
    }
    const bool processConfig = false;  // never read ~/.ssh/config implicitly
    const auto fd = static_cast<socket_t>(m_pendingSocket.get());
    const std::string hostKeys = hostKeyPreference(trustedKeyTypes);
    bool ok = ssh_options_set(m_session, SSH_OPTIONS_HOST, config.host.c_str()) == SSH_OK &&
              ssh_options_set(m_session, SSH_OPTIONS_PORT, &port) == SSH_OK &&
              ssh_options_set(m_session, SSH_OPTIONS_USER, config.username.c_str()) == SSH_OK &&
              ssh_options_set(m_session, SSH_OPTIONS_LOG_VERBOSITY, &verbosity) == SSH_OK &&
              ssh_options_set(m_session, SSH_OPTIONS_PROCESS_CONFIG, &processConfig) == SSH_OK &&
              ssh_options_set(m_session, SSH_OPTIONS_HOSTKEYS, hostKeys.c_str()) == SSH_OK &&
              ssh_options_set(m_session, SSH_OPTIONS_COMPRESSION, config.compression ? "yes" : "no") == SSH_OK &&
              ssh_options_set(m_session, SSH_OPTIONS_FD, &fd) == SSH_OK;
    if (ok && !config.agentSocketPath.empty()) {
        ok = ssh_options_set(m_session, SSH_OPTIONS_IDENTITY_AGENT, config.agentSocketPath.c_str()) == SSH_OK;
    }
    if (!ok) {
        return SshError{SshErrorKind::Internal, "Cannot configure the SSH session", ssh_get_error(m_session)};
    }
    ssh_set_blocking(m_session, 0);
    m_waiter.attach(m_pendingSocket.get());
    return std::nullopt;
}

template <class F>
int SshConnection::pump(F&& operation, int againCode, Clock::time_point deadline, WaitState& state) {
    for (;;) {
        const int rc = operation();
        if (rc != againCode) {
            return rc;
        }
        if (m_stop.stop_requested()) {
            state.stopped = true;
            return rc;
        }
        const auto now = Clock::now();
        if (now >= deadline) {
            state.timedOut = true;
            return rc;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        (void)m_waiter.wait(std::min(remaining, std::chrono::milliseconds(100)));
    }
}

SshError SshConnection::describeFailure(SshErrorKind fallback, const std::string& message) const {
    SshError e{fallback, message, {}};
    if (m_session == nullptr) {
        return e;
    }
    const char* disconnect = ssh_get_disconnect_message(m_session);
    const std::string text = ssh_get_error(m_session);
    if (disconnect != nullptr && *disconnect != '\0') {
        return SshError{SshErrorKind::ServerDisconnected, "The server closed the connection: " + std::string(disconnect), text};
    }
    if (!isConnected() && containsNoCase(text, "reset")) {
        return SshError{SshErrorKind::ConnectionReset, "The connection was reset by the peer", text};
    }
    if (!isConnected() && (containsNoCase(text, "disconnected") || containsNoCase(text, "closed") || containsNoCase(text, "eof"))) {
        return SshError{SshErrorKind::ConnectionLost, "The connection was closed unexpectedly", text};
    }
    e.detail = text;
    return e;
}

std::optional<SshError> SshConnection::handshake(std::chrono::milliseconds timeout) {
    WaitState state;
    m_connectStarted = true;
    const int rc = pump([&] { return ssh_connect(m_session); }, SSH_AGAIN, Clock::now() + timeout, state);
    m_pendingSocket.release();  // libssh owns the descriptor from here on
    if (state.stopped) {
        return SshError{SshErrorKind::Cancelled, "Connection cancelled", {}};
    }
    if (state.timedOut) {
        return SshError{SshErrorKind::HandshakeTimeout, "The SSH handshake timed out", {}};
    }
    if (rc != SSH_OK) {
        return describeFailure(SshErrorKind::HandshakeFailed, "SSH handshake failed");
    }
    return std::nullopt;
}

std::variant<ServerKey, SshError> SshConnection::serverKey() {
    ssh_key key = nullptr;
    if (ssh_get_server_publickey(m_session, &key) != SSH_OK || key == nullptr) {
        return describeFailure(SshErrorKind::HandshakeFailed, "The server did not present a host key");
    }
    ServerKey out;
    out.type = ssh_key_type_to_char(ssh_key_type(key));
    char* b64 = nullptr;
    if (ssh_pki_export_pubkey_base64(key, &b64) == SSH_OK) {
        out.base64 = takeString(b64);
    }
    const auto sha = fingerprint(key, SSH_PUBLICKEY_HASH_SHA256);
    const auto md5 = fingerprint(key, SSH_PUBLICKEY_HASH_MD5);
    ssh_key_free(key);
    if (out.base64.empty() || !sha) {
        return SshError{SshErrorKind::HandshakeFailed, "Cannot compute the host key fingerprint", {}};
    }
    out.sha256 = *sha;
    out.md5 = md5.value_or(std::string{});
    return out;
}

AuthOutcome SshConnection::finishAuth(int rc, const WaitState& state, const char* what) {
    AuthOutcome out;
    if (state.stopped) {
        out.status = AuthStatus::Failed;
        out.error = SshError{SshErrorKind::Cancelled, "Connection cancelled", {}};
        return out;
    }
    if (state.timedOut) {
        out.status = AuthStatus::Failed;
        out.error = SshError{SshErrorKind::AuthTimeout, std::string("Authentication timed out (") + what + ")", {}};
        return out;
    }
    switch (rc) {
        case SSH_AUTH_SUCCESS: out.status = AuthStatus::Success; break;
        case SSH_AUTH_PARTIAL: out.status = AuthStatus::Partial; break;
        case SSH_AUTH_DENIED: out.status = AuthStatus::Denied; break;
        default:
            if (!isConnected()) {
                out.status = AuthStatus::Failed;
                out.error = describeFailure(SshErrorKind::ConnectionLost, "The connection was lost during authentication");
            } else {
                out.status = AuthStatus::Denied;  // method not usable (e.g. no agent): try the next one
                out.error.detail = ssh_get_error(m_session);
            }
    }
    return out;
}

AuthOutcome SshConnection::beginAuthentication(std::chrono::milliseconds timeout, std::vector<AuthMethodKind>& offered) {
    WaitState state;
    const int rc = pump([&] { return ssh_userauth_none(m_session, nullptr); }, SSH_AUTH_AGAIN, Clock::now() + timeout, state);
    AuthOutcome out = finishAuth(rc, state, "none");
    const int methods = ssh_userauth_list(m_session, nullptr);
    offered.clear();
    if ((methods & SSH_AUTH_METHOD_PUBLICKEY) != 0) {
        offered.push_back(AuthMethodKind::PublicKey);
        offered.push_back(AuthMethodKind::Agent);
    }
    if ((methods & SSH_AUTH_METHOD_INTERACTIVE) != 0) {
        offered.push_back(AuthMethodKind::KeyboardInteractive);
    }
    if ((methods & SSH_AUTH_METHOD_PASSWORD) != 0) {
        offered.push_back(AuthMethodKind::Password);
    }
    return out;
}

AuthOutcome SshConnection::authPassword(const st::security::SecureString& password, std::chrono::milliseconds timeout) {
    WaitState state;
    const int rc =
        pump([&] { return ssh_userauth_password(m_session, nullptr, password.c_str()); }, SSH_AUTH_AGAIN, Clock::now() + timeout, state);
    return finishAuth(rc, state, "password");
}

AuthOutcome SshConnection::authPublicKey(const std::string& keyFileContent, const st::security::SecureString* passphrase,
                                         std::chrono::milliseconds timeout, bool& badKeyOrPassphrase) {
    badKeyOrPassphrase = false;
    ssh_key key = nullptr;
    const char* pass = passphrase != nullptr && !passphrase->empty() ? passphrase->c_str() : nullptr;
    if (ssh_pki_import_privkey_base64(keyFileContent.c_str(), pass, nullptr, nullptr, &key) != SSH_OK || key == nullptr) {
        badKeyOrPassphrase = true;
        return AuthOutcome{AuthStatus::Denied, {}};
    }
    WaitState state;
    const int rc = pump([&] { return ssh_userauth_publickey(m_session, nullptr, key); }, SSH_AUTH_AGAIN, Clock::now() + timeout, state);
    ssh_key_free(key);
    return finishAuth(rc, state, "publickey");
}

AuthOutcome SshConnection::authAgent(const SshSessionConfig& config, std::chrono::milliseconds timeout) {
    if (config.agentSocketPath.empty() && !m_agentBridge) {
        char* env = nullptr;
        std::size_t length = 0;
        _dupenv_s(&env, &length, "SSH_AUTH_SOCK");
        const bool authSock = env != nullptr && *env != '\0';
        std::free(env);
        // Windows agents (OpenSSH named pipe, Pageant) are reached through an in-process bridge: libssh 0.11 only
        // talks to sockets. An explicit pipe always uses the bridge; otherwise SSH_AUTH_SOCK, when set, wins.
        if (!authSock || config.agentSource.kind != agent::AgentKind::Auto) {
            auto started = agent::AgentBridge::start(config.agentSource, std::min<std::chrono::milliseconds>(timeout, std::chrono::seconds(30)));
            if (auto* why = std::get_if<std::string>(&started)) {
                AuthOutcome out;  // no agent: skip the method without touching the session
                out.error.detail = "no SSH agent: " + *why;
                return out;
            }
            m_agentBridge = std::move(std::get<std::unique_ptr<agent::AgentBridge>>(started));
            const net::SocketHandle fd = m_agentBridge->releaseLibsshSocket();
            if (ssh_set_agent_socket(m_session, static_cast<socket_t>(fd)) != SSH_OK) {
                net::UniqueSocket doomed(fd);
                m_agentBridge.reset();
                AuthOutcome out;
                out.error.detail = "libssh refused the agent bridge socket";
                return out;
            }
            ST_INFO("ssh", "agent authentication through {}", m_agentBridge->agentName());
        }
    }
    WaitState state;
    const int rc = pump([&] { return ssh_userauth_agent(m_session, nullptr); }, SSH_AUTH_AGAIN, Clock::now() + timeout, state);
    return finishAuth(rc, state, "agent");
}

AuthOutcome SshConnection::authKeyboardInteractive(SshInteraction& interaction, std::chrono::milliseconds timeout) {
    constexpr int kMaxRounds = 12;
    for (int round = 0; round < kMaxRounds; ++round) {
        WaitState state;
        const int rc = pump([&] { return ssh_userauth_kbdint(m_session, nullptr, nullptr); }, SSH_AUTH_AGAIN,
                            Clock::now() + timeout, state);
        if (rc != SSH_AUTH_INFO || state.stopped || state.timedOut) {
            return finishAuth(rc, state, "keyboard-interactive");
        }
        KeyboardInteractiveRequest request;
        if (const char* name = ssh_userauth_kbdint_getname(m_session)) request.name = name;
        if (const char* instruction = ssh_userauth_kbdint_getinstruction(m_session)) request.instruction = instruction;
        const int count = ssh_userauth_kbdint_getnprompts(m_session);
        for (int i = 0; i < count; ++i) {
            char echo = 0;
            const char* text = ssh_userauth_kbdint_getprompt(m_session, static_cast<unsigned>(i), &echo);
            request.prompts.push_back({text != nullptr ? text : "", echo != 0});
        }
        if (count > 0) {
            auto answers = interaction.keyboardInteractive(request, m_stop);
            if (!answers || answers->size() != static_cast<std::size_t>(count)) {
                AuthOutcome out;
                out.status = AuthStatus::Failed;
                out.error = m_stop.stop_requested() ? SshError{SshErrorKind::Cancelled, "Connection cancelled", {}}
                                                    : SshError{SshErrorKind::AuthCancelled, "Authentication cancelled", {}};
                return out;
            }
            for (int i = 0; i < count; ++i) {
                ssh_userauth_kbdint_setanswer(m_session, static_cast<unsigned>(i), (*answers)[static_cast<std::size_t>(i)].c_str());
            }
        }
    }
    return AuthOutcome{AuthStatus::Denied, {}};
}

std::variant<TerminalChannel, SshError> SshConnection::openTerminalChannel(const TerminalChannelRequest& request,
                                                                          std::chrono::milliseconds timeout) {
    ssh_channel channel = ssh_channel_new(m_session);
    if (channel == nullptr) {
        return describeFailure(SshErrorKind::ChannelOpenFailed, "Cannot create a channel");
    }
    auto fail = [&](SshErrorKind kind, const WaitState& state, const char* message) -> SshError {
        SshError e;
        if (state.stopped) {
            e = SshError{SshErrorKind::Cancelled, "Connection cancelled", {}};
        } else if (state.timedOut) {
            e = SshError{SshErrorKind::ChannelTimeout, std::string(message) + ": timed out", {}};
        } else {
            e = describeFailure(kind, message);
        }
        ssh_channel_free(channel);
        return e;
    };
    const auto deadline = Clock::now() + timeout;
    WaitState state;
    if (pump([&] { return ssh_channel_open_session(channel); }, SSH_AGAIN, deadline, state) != SSH_OK) {
        return fail(SshErrorKind::ChannelOpenFailed, state, "The server refused to open a session channel");
    }
    if (pump([&] { return ssh_channel_request_pty_size(channel, request.terminalType.c_str(), request.columns, request.rows); },
             SSH_AGAIN, deadline, state) != SSH_OK) {
        return fail(SshErrorKind::PtyFailed, state, "The server refused the pseudo-terminal request");
    }
    TerminalChannel result;
    // Environment variables: each is a separate request; OpenSSH accepts only names listed in AcceptEnv, and a refusal
    // is not an error (the shell starts without it).
    for (const auto& [name, value] : request.environment) {
        const int rc = pump([&] { return ssh_channel_request_env(channel, name.c_str(), value.c_str()); }, SSH_AGAIN, deadline, state);
        if (state.stopped || state.timedOut) {
            return fail(SshErrorKind::ChannelOpenFailed, state, "Setting the environment");
        }
        if (rc != SSH_OK) {
            result.refusedEnvironment.push_back(name);
        }
    }
    // Agent forwarding must be requested before the shell starts (the shell inherits SSH_AUTH_SOCK from sshd).
    if (request.forwardAgent) {
        m_agentForwarding = true;  // channels may arrive as soon as the server processed the request
        const int rc = pump([&] { return ssh_channel_request_auth_agent(channel); }, SSH_AGAIN, deadline, state);
        if (state.stopped || state.timedOut) {
            return fail(SshErrorKind::ChannelOpenFailed, state, "Requesting agent forwarding");
        }
        result.agentForwarding = rc == SSH_OK;
        m_agentForwarding = result.agentForwarding;
    }
    const int rc = request.command.empty()
                       ? pump([&] { return ssh_channel_request_shell(channel); }, SSH_AGAIN, deadline, state)
                       : pump([&] { return ssh_channel_request_exec(channel, request.command.c_str()); }, SSH_AGAIN, deadline, state);
    if (rc != SSH_OK) {
        return fail(SshErrorKind::ShellFailed, state, "The server refused to start the shell");
    }
    result.channel = std::unique_ptr<SshChannel>(new SshChannel(channel, ChannelKind::Session));
    return result;
}

std::vector<std::unique_ptr<SshChannel>> SshConnection::takeAgentChannels() {
    // libssh 0.11 built without server support (as here) never runs the client "auth-agent channel open" callback:
    // the request is queued as a message. ssh_message_get() pops it without waiting on a non-blocking session.
    // Agent channels are accepted only while agent forwarding was requested; past kMaxAgentChannels a channel is
    // accepted and closed at once (the remote side sees EOF instead of waiting). The client build of libssh has no
    // public way to refuse a request, so any other queued message is dropped unanswered, which is what happened to it
    // before (it stayed in libssh's queue).
    while (ssh_message msg = ssh_message_get(m_session)) {
        if (ssh_message_type(msg) == SSH_REQUEST_CHANNEL_OPEN && ssh_message_subtype(msg) == SSH_CHANNEL_AUTH_AGENT &&
            m_agentForwarding) {
            if (ssh_channel channel = ssh_message_channel_request_open_reply_accept(msg)) {
                if (m_agentChannelsOpened < kMaxAgentChannels) {
                    ++m_agentChannelsOpened;
                    m_newAgentChannels.push_back(channel);
                } else {
                    ssh_channel_close(channel);
                    ssh_channel_free(channel);
                }
            }
        }
        ssh_message_free(msg);
    }
    std::vector<std::unique_ptr<SshChannel>> out;
    for (ssh_channel c : std::exchange(m_newAgentChannels, {})) {
        out.push_back(std::unique_ptr<SshChannel>(new SshChannel(c, ChannelKind::AgentForward)));
    }
    return out;
}

void SshConnection::agentChannelClosed() noexcept {
    if (m_agentChannelsOpened > 0) --m_agentChannelsOpened;
}

std::unique_ptr<SshChannel> SshConnection::newDirectTcpIp(const std::string& host, std::uint16_t port, const std::string& originHost,
                                                         std::uint16_t originPort) {
    ssh_channel channel = ssh_channel_new(m_session);
    if (channel == nullptr) {
        return nullptr;
    }
    std::unique_ptr<SshChannel> out(new SshChannel(channel, ChannelKind::DirectTcpIp));
    out->m_connection = this;
    out->m_openHost = host;
    out->m_openPort = port;
    out->m_openOrigin = originHost;
    out->m_openOriginPort = originPort;
    return out;
}

SshChannel::OpenStatus SshChannel::pollOpen(SshError& error) {
    const int rc = ssh_channel_open_forward(m_channel, m_openHost.c_str(), m_openPort, m_openOrigin.c_str(), m_openOriginPort);
    if (rc == SSH_AGAIN) {
        return OpenStatus::Pending;
    }
    if (rc == SSH_OK) {
        return OpenStatus::Open;
    }
    if (m_connection != nullptr && !m_connection->isConnected()) {
        error = m_connection->describeFailure(SshErrorKind::ConnectionLost, "The SSH connection was lost");
    } else {
        error = SshError{SshErrorKind::ChannelRefused,
                         "The server could not connect to " + m_openHost + ":" + std::to_string(m_openPort),
                         m_connection != nullptr && m_connection->handle() != nullptr ? ssh_get_error(m_connection->handle()) : ""};
    }
    return OpenStatus::Failed;
}

void SshChannel::sendEof() noexcept {
    if (m_channel != nullptr && ssh_channel_is_open(m_channel) != 0) {
        ssh_channel_send_eof(m_channel);
    }
}

std::variant<std::unique_ptr<SshChannel>, SshError> SshConnection::openDirectTcpIp(const std::string& host, std::uint16_t port,
                                                                                    const std::string& originHost,
                                                                                    std::uint16_t originPort,
                                                                                    std::chrono::milliseconds timeout) {
    ssh_channel channel = ssh_channel_new(m_session);
    if (channel == nullptr) {
        return describeFailure(SshErrorKind::ChannelOpenFailed, "Cannot create a channel");
    }
    WaitState state;
    const int rc = pump([&] { return ssh_channel_open_forward(channel, host.c_str(), port, originHost.c_str(), originPort); },
                        SSH_AGAIN, Clock::now() + timeout, state);
    if (rc == SSH_OK) {
        return std::unique_ptr<SshChannel>(new SshChannel(channel, ChannelKind::DirectTcpIp));
    }
    SshError e;
    if (state.stopped) {
        e = SshError{SshErrorKind::Cancelled, "Cancelled", {}};
    } else if (state.timedOut) {
        e = SshError{SshErrorKind::ChannelTimeout, "Opening a channel to " + host + ":" + std::to_string(port) + " timed out", {}};
    } else if (!isConnected()) {
        e = describeFailure(SshErrorKind::ConnectionLost, "The SSH connection was lost");
    } else {
        e = SshError{SshErrorKind::ChannelRefused, "The server could not connect to " + host + ":" + std::to_string(port),
                     ssh_get_error(m_session)};
    }
    ssh_channel_free(channel);
    return e;
}

std::variant<std::uint16_t, SshError> SshConnection::requestRemoteForward(const std::string& bindAddress, std::uint16_t port,
                                                                          std::chrono::milliseconds timeout) {
    WaitState state;
    int bound = 0;
    const int rc = pump([&] { return ssh_channel_listen_forward(m_session, bindAddress.c_str(), port, &bound); }, SSH_AGAIN,
                        Clock::now() + timeout, state);
    if (rc == SSH_OK) {
        return static_cast<std::uint16_t>(bound > 0 ? bound : port);
    }
    if (state.stopped) {
        return SshError{SshErrorKind::Cancelled, "Cancelled", {}};
    }
    if (state.timedOut) {
        return SshError{SshErrorKind::ChannelTimeout, "The remote forwarding request timed out", {}};
    }
    if (!isConnected()) {
        return describeFailure(SshErrorKind::ConnectionLost, "The SSH connection was lost");
    }
    return SshError{SshErrorKind::ForwardRejected,
                    "Remote forwarding of " + bindAddress + ":" + std::to_string(port) + " was rejected by the server",
                    ssh_get_error(m_session)};
}

std::optional<SshError> SshConnection::cancelRemoteForward(const std::string& bindAddress, std::uint16_t port,
                                                           std::chrono::milliseconds timeout) {
    WaitState state;
    const int rc = pump([&] { return ssh_channel_cancel_forward(m_session, bindAddress.c_str(), port); }, SSH_AGAIN,
                        Clock::now() + timeout, state);
    if (rc == SSH_OK) {
        return std::nullopt;
    }
    return describeFailure(SshErrorKind::ForwardRejected, "Cancelling the remote forward failed");
}

std::unique_ptr<SshChannel> SshConnection::acceptForwarded(std::uint16_t& listenPort, std::string& origin) {
    int destination = 0;
    int originPort = 0;
    char* originator = nullptr;
    ssh_channel channel = ssh_channel_open_forward_port(m_session, 0, &destination, &originator, &originPort);
    if (channel == nullptr) {
        return nullptr;
    }
    listenPort = static_cast<std::uint16_t>(destination);
    origin = originator != nullptr ? std::string(originator) + ":" + std::to_string(originPort) : std::string();
    if (originator != nullptr) {
        ssh_string_free_char(originator);
    }
    return std::unique_ptr<SshChannel>(new SshChannel(channel, ChannelKind::ForwardedTcpIp));
}

bool SshConnection::transportClosed() const noexcept {
    if (m_session == nullptr || ssh_is_connected(m_session) == 0) {
        return true;
    }
    const auto fd = ssh_get_fd(m_session);
    return fd != SSH_INVALID_SOCKET && net::peerClosed(static_cast<net::SocketHandle>(fd));
}

// -------------------------------------------------------------- SshChannel

SshChannel::~SshChannel() {
    if (m_channel != nullptr) {
        ssh_channel_free(m_channel);
    }
}

SshChannel::ReadStatus SshChannel::read(char* buffer, std::size_t capacity, std::size_t& produced) {
    produced = 0;
    const int n = ssh_channel_read_nonblocking(m_channel, buffer, static_cast<std::uint32_t>(capacity), 0);
    if (n > 0) {
        produced = static_cast<std::size_t>(n);
        return ReadStatus::Data;
    }
    if (n == SSH_EOF) {
        return ReadStatus::Eof;
    }
    if (n < 0) {
        return ReadStatus::Error;
    }
    return ssh_channel_is_eof(m_channel) != 0 ? ReadStatus::Eof : ReadStatus::NoData;
}

long SshChannel::write(const char* data, std::size_t size) {
    const int n = ssh_channel_write(m_channel, data, static_cast<std::uint32_t>(size));
    return n < 0 ? -1 : n;
}

bool SshChannel::resize(std::uint16_t columns, std::uint16_t rows, bool& failed) {
    failed = false;
    const int rc = ssh_channel_change_pty_size(m_channel, columns, rows);
    if (rc == SSH_AGAIN) {
        return false;
    }
    failed = rc != SSH_OK;
    return true;
}

bool SshChannel::isEof() const noexcept { return ssh_channel_is_eof(m_channel) != 0; }

bool SshChannel::isOpen() const noexcept { return m_channel != nullptr && ssh_channel_is_open(m_channel) != 0; }

std::optional<int> SshChannel::exitStatus() const noexcept {
    uint32_t status = 0;
    char* signal = nullptr;
    int core = 0;
    if (ssh_channel_get_exit_state(m_channel, &status, &signal, &core) == SSH_OK) {
        if (signal != nullptr) {
            ssh_string_free_char(signal);
        }
        return static_cast<int>(status);
    }
    return std::nullopt;
}

void SshChannel::sendEofAndClose() noexcept {
    if (m_channel != nullptr && ssh_channel_is_open(m_channel) != 0) {
        ssh_channel_send_eof(m_channel);
        ssh_channel_close(m_channel);
    }
}

}  // namespace st::ssh

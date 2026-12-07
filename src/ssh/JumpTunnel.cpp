#include "ssh/JumpTunnel.h"

#include <algorithm>
#include <chrono>

#include "common/Logger.h"
#include <libssh/libssh.h>

#include "ssh/SshConnection.h"

namespace st::ssh {

namespace {

constexpr const char* kLog = "ssh.jump";
constexpr std::size_t kBridgeBuffer = 32 * 1024;  // per direction per hop: the bridge's whole memory budget is 64 KiB x hops

/// Routes secret requests of one hop to SshInteraction::hopPassword/hopPassphrase; everything else is passed through.
class HopInteraction final : public SshInteraction {
public:
    HopInteraction(SshInteraction& base, const JumpHop& hop, std::size_t index) : m_base(base), m_hop(hop), m_index(index) {}

    HostKeyDecision confirmHostKey(const HostKeyPrompt& prompt, std::stop_token stop) override {
        return m_base.confirmHostKey(prompt, stop);
    }
    std::optional<st::security::SecureString> password(const std::string&, const std::string&, PasswordReason reason,
                                                       std::stop_token stop) override {
        return m_base.hopPassword(m_hop, m_index, reason, stop);
    }
    std::optional<st::security::SecureString> passphrase(const std::string& keyPath, std::stop_token stop) override {
        return m_base.hopPassphrase(m_hop, m_index, keyPath, stop);
    }
    std::optional<std::vector<st::security::SecureString>> keyboardInteractive(const KeyboardInteractiveRequest& request,
                                                                               std::stop_token stop) override {
        return m_base.keyboardInteractive(request, stop);
    }

private:
    SshInteraction& m_base;
    const JumpHop& m_hop;
    std::size_t m_index;
};

SshError hopError(SshError e, std::size_t index, std::size_t total, const std::string& host) {
    e.message = "Jump host " + std::to_string(index + 1) + "/" + std::to_string(total) + " (" + host + "): " + e.message;
    return e;
}

}  // namespace

/// One established hop plus the byte pump between its direct-tcpip channel and a loopback socket.
struct JumpTunnel::Link {
    // Destruction order matters (reverse of declaration): channel, then connection, then its waiter.
    net::SocketWaiter waiter;
    std::unique_ptr<SshConnection> connection;
    std::unique_ptr<SshChannel> channel;
    net::UniqueSocket socket;  // bridge side of the loopback pair
    std::string host;
    std::vector<char> toChannel;  // loopback -> channel, bounded by kBridgeBuffer
    std::size_t toChannelPos = 0;
    std::vector<char> toSocket;  // channel -> loopback
    std::size_t toSocketPos = 0;
    bool socketEof = false;   // the downstream side closed
    bool eofSent = false;
    bool channelEof = false;  // the upstream side closed
    bool shutdownSent = false;
    bool dead = false;

    [[nodiscard]] std::size_t pendingToChannel() const { return toChannel.size() - toChannelPos; }
    [[nodiscard]] std::size_t pendingToSocket() const { return toSocket.size() - toSocketPos; }
};

JumpTunnel::JumpTunnel() = default;

JumpTunnel::~JumpTunnel() {
    if (m_thread.joinable()) {
        m_thread.request_stop();
        m_waiter.wake();
        m_thread.join();
    }
    // Last hop first: its channel/connection ride on the previous hop's channel.
    while (!m_links.empty()) {
        m_links.pop_back();
    }
}

std::string JumpTunnel::failure() const {
    std::lock_guard lock(m_mutex);
    return m_failure;
}

std::size_t JumpTunnel::liveLinks() const {
    std::lock_guard lock(m_mutex);
    return static_cast<std::size_t>(std::count_if(m_links.begin(), m_links.end(), [](const auto& l) { return !l->dead; }));
}

void JumpTunnel::fail(const std::string& why) {
    std::lock_guard lock(m_mutex);
    if (m_failure.empty()) {
        m_failure = why;
    }
}

void JumpTunnel::addLink(std::unique_ptr<Link> link) {
    {
        std::lock_guard lock(m_mutex);
        m_links.push_back(std::move(link));
    }
    m_waiter.wake();
}

std::variant<std::shared_ptr<JumpTunnel>, SshError> JumpTunnel::open(const HandshakeEnv& env, std::stop_token stop) {
    const auto& chain = env.config.jumpChain;
    auto tunnel = std::shared_ptr<JumpTunnel>(new JumpTunnel());
    tunnel->m_hopCount = chain.size();
    tunnel->m_thread = std::jthread([raw = tunnel.get()](std::stop_token st) { raw->run(st); });

    net::UniqueSocket upstream;  // loopback socket carrying the next connection's bytes; invalid for the first hop
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const JumpHop& hop = chain[i];
        SshSessionConfig hopConfig;
        hopConfig.host = hop.host;
        hopConfig.port = hop.port;
        hopConfig.username = hop.username;
        if (!hop.authMethods.empty()) {
            hopConfig.authMethods = hop.authMethods;
        }
        hopConfig.hostKeyPolicy = env.config.hostKeyPolicy;
        hopConfig.keepalive = env.config.keepalive;
        hopConfig.timeouts = env.config.timeouts;
        hopConfig.agentSocketPath = env.config.agentSocketPath;
        hopConfig.agentSource = env.config.agentSource;  // hops authenticate with the agent; they never get it forwarded
        if (env.notice) {
            env.notice("Connecting to jump host " + std::to_string(i + 1) + "/" + std::to_string(chain.size()) + " (" +
                       hop.host + ")");
        }
        ST_INFO(kLog, "hop {}/{}: {}:{}", i + 1, chain.size(), hop.host, hop.port);

        auto link = std::make_unique<Link>();
        link->host = hop.host;
        link->connection = std::make_unique<SshConnection>(link->waiter, stop);
        HopInteraction interaction(env.interaction, hop, i);
        const HandshakeEnv hopEnv{hopConfig, env.hostKeys, interaction, env.notice};
        std::optional<SshError> error =
            establishOnSocket(hopEnv, *link->connection, stop, nullptr, std::move(upstream));
        if (error) {
            return hopError(*error, i, chain.size(), hop.host);
        }
        const bool last = i + 1 == chain.size();
        const std::string nextHost = last ? env.config.host : chain[i + 1].host;
        const std::uint16_t nextPort = last ? env.config.port : chain[i + 1].port;
        auto channel = link->connection->openDirectTcpIp(nextHost, nextPort, "127.0.0.1", 0, env.config.timeouts.channel);
        if (auto* e = std::get_if<SshError>(&channel)) {
            SshError wrapped = *e;
            if (e->kind == SshErrorKind::ChannelRefused) {
                wrapped.message = "cannot reach " + nextHost + ":" + std::to_string(nextPort) + " through this hop (" + e->message + ")";
            }
            return hopError(wrapped, i, chain.size(), hop.host);
        }
        link->channel = std::move(std::get<std::unique_ptr<SshChannel>>(channel));
        auto pair = net::loopbackPair();
        if (!pair) {
            return SshError{SshErrorKind::Internal, "Cannot create the loopback bridge for jump host " + std::to_string(i + 1), {}};
        }
        link->socket = std::move(pair->first);
        upstream = std::move(pair->second);
        tunnel->addLink(std::move(link));  // the bridge thread owns this hop from here on
    }
    tunnel->m_clientSocket = std::move(upstream);
    return tunnel;
}

void JumpTunnel::run(std::stop_token stop) {
    std::vector<Link*> links;
    std::vector<net::PollItem> items;
    auto lastActivity = std::chrono::steady_clock::now();
    while (!stop.stop_requested()) {
        links.clear();
        {
            std::lock_guard lock(m_mutex);
            for (auto& l : m_links) {
                if (!l->dead) {
                    links.push_back(l.get());
                }
            }
        }
        bool moved = false;
        for (Link* l : links) {
            // channel -> loopback
            if (l->pendingToSocket() > 0) {
                net::IoStatus s;
                const long n = net::sendSome(l->socket.get(), l->toSocket.data() + l->toSocketPos, l->pendingToSocket(), s);
                if (n > 0) {
                    l->toSocketPos += static_cast<std::size_t>(n);
                    m_bytes += static_cast<std::uint64_t>(n);
                    moved = true;
                } else if (s == net::IoStatus::Closed || s == net::IoStatus::Error) {
                    l->socketEof = true;  // downstream is gone: drop what it will never read
                    l->toSocket.clear();
                    l->toSocketPos = 0;
                }
                if (l->pendingToSocket() == 0) {
                    l->toSocket.clear();
                    l->toSocketPos = 0;
                }
            }
            if (l->pendingToSocket() == 0 && !l->channelEof) {
                l->toSocket.resize(kBridgeBuffer);
                std::size_t produced = 0;
                const auto status = l->channel->read(l->toSocket.data(), kBridgeBuffer, produced);
                l->toSocket.resize(produced);
                l->toSocketPos = 0;
                if (status == SshChannel::ReadStatus::Data) {
                    moved = true;
                } else if (status == SshChannel::ReadStatus::Eof) {
                    l->channelEof = true;
                } else if (status == SshChannel::ReadStatus::Error) {
                    l->channelEof = true;
                    if (!l->connection->isConnected()) {
                        l->dead = true;
                        fail("Jump host " + l->host + ": the connection was lost");
                    }
                }
            }
            if (l->channelEof && l->pendingToSocket() == 0 && !l->shutdownSent) {
                net::shutdownSend(l->socket.get());
                l->shutdownSent = true;
            }
            // loopback -> channel
            if (l->pendingToChannel() > 0) {
                const long n = l->channel->write(l->toChannel.data() + l->toChannelPos, l->pendingToChannel());
                if (n < 0) {
                    l->dead = true;
                    fail("Jump host " + l->host + ": the connection was lost");
                } else if (n > 0) {
                    l->toChannelPos += static_cast<std::size_t>(n);
                    m_bytes += static_cast<std::uint64_t>(n);
                    moved = true;
                }
                if (l->pendingToChannel() == 0) {
                    l->toChannel.clear();
                    l->toChannelPos = 0;
                }
            }
            if (!l->dead && l->pendingToChannel() == 0 && !l->socketEof) {
                l->toChannel.resize(kBridgeBuffer);
                net::IoStatus s;
                const long n = net::recvSome(l->socket.get(), l->toChannel.data(), kBridgeBuffer, s);
                l->toChannel.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
                l->toChannelPos = 0;
                if (n > 0) {
                    moved = true;
                } else if (s == net::IoStatus::Closed || s == net::IoStatus::Error) {
                    l->socketEof = true;
                }
            }
            if (l->socketEof && l->pendingToChannel() == 0 && !l->eofSent) {
                l->channel->sendEofAndClose();
                l->eofSent = true;
            }
            if (!l->dead && !l->connection->isConnected()) {
                l->dead = true;
                fail("Jump host " + l->host + ": the connection was lost");
            }
            if (l->dead) {
                net::abortiveClose(l->socket);  // the connection above this hop sees a reset
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (moved) {
            lastActivity = now;
            continue;  // keep draining without sleeping while data flows
        }
        items.clear();
        for (Link* l : links) {
            net::PollItem item;
            item.socket = l->socket.get();
            item.wantRead = l->pendingToChannel() == 0 && !l->socketEof;
            item.wantWrite = l->pendingToSocket() > 0;
            if (item.socket != net::kInvalidSocket) {
                items.push_back(item);
            }
            net::PollItem upstreamItem;  // the hop's own SSH socket: incoming channel data, window updates
            upstreamItem.socket = static_cast<net::SocketHandle>(ssh_get_fd(l->connection->handle()));
            if (upstreamItem.socket != net::kInvalidSocket) {
                items.push_back(upstreamItem);
            }
        }
        // libssh's own sockets are not polled here (the library has no readiness hook for a channel), so poll briefly:
        // 2 ms while traffic was recent, 20 ms when idle.
        const bool recent = now - lastActivity < std::chrono::milliseconds(200);
        (void)m_waiter.waitMany(items, std::chrono::milliseconds(recent ? 2 : 20));
    }
}

}  // namespace st::ssh

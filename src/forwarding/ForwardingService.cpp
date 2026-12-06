#include "forwarding/ForwardingService.h"

#include <libssh/libssh.h>

#include <algorithm>
#include <chrono>

#include "common/Logger.h"
#include "ssh/SshConnection.h"
#include "ssh/SshHandshake.h"

namespace st::forwarding {

namespace {

constexpr const char* kLog = "forward";
using Clock = std::chrono::steady_clock;
using st::ssh::SshChannel;
using st::ssh::SshError;
using st::ssh::SshErrorKind;

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

Socks5Parser::Reply socksReplyFor(const SshError& e) {
    const std::string text = lower(e.message + " " + e.detail);
    const auto has = [&](const char* s) { return text.find(s) != std::string::npos; };
    if (has("network is unreachable") || has("network unreachable")) return Socks5Parser::Reply::NetworkUnreachable;
    if (has("no route") || has("unreachable") || has("timed out") || has("resolve") || has("name or service") ||
        has("unknown host") || has("getaddrinfo") || has("nodename")) {
        return Socks5Parser::Reply::HostUnreachable;
    }
    if (has("refused") || has("10061") || has("econnrefused") || has("connect call failed")) {
        return Socks5Parser::Reply::ConnectionRefused;
    }
    // RFC 4254 reason codes carried by libssh's "Channel opening failure: channel N error (code) text"
    if (has("error (1)") || has("prohibited") || has("not allowed")) return Socks5Parser::Reply::NotAllowed;
    if (has("error (2)")) return Socks5Parser::Reply::ConnectionRefused;  // SSH_OPEN_CONNECT_FAILED: what OpenSSH reports for refused
    return Socks5Parser::Reply::GeneralFailure;
}

}  // namespace

const char* toString(ServiceState state) noexcept {
    switch (state) {
        case ServiceState::Created: return "Created";
        case ServiceState::Connecting: return "Connecting";
        case ServiceState::Ready: return "Ready";
        case ServiceState::Closing: return "Closing";
        case ServiceState::Closed: return "Closed";
        case ServiceState::Failed: return "Failed";
    }
    return "?";
}

bool canTransition(ServiceState from, ServiceState to) noexcept {
    using S = ServiceState;
    switch (from) {
        case S::Created: return to == S::Connecting || to == S::Closed;
        case S::Connecting: return to == S::Ready || to == S::Failed || to == S::Closing;
        case S::Ready: return to == S::Closing || to == S::Failed;
        case S::Closing: return to == S::Closed || to == S::Failed;
        case S::Failed: return to == S::Closed;
        case S::Closed: return false;
    }
    return false;
}

// ------------------------------------------------------------------------------------------ internals

struct ForwardingService::Runtime {
    ForwardRule rule;
    ForwardStatus status;
    st::ssh::net::UniqueSocket listener;
    bool remoteActive = false;
    bool dirty = false;
    Clock::time_point lastPublish{};
};

struct ForwardingService::Stream {
    enum class Phase { Socks, Opening, Relay, Flushing, Done };
    std::uint64_t id = 0;
    Runtime* rule = nullptr;
    Phase phase = Phase::Done;
    st::ssh::net::UniqueSocket socket;
    std::unique_ptr<SshChannel> channel;
    Socks5Parser socks;
    Clock::time_point deadline;
    std::vector<char> up;    // local socket -> channel
    std::size_t upBegin = 0;
    std::size_t upEnd = 0;
    std::vector<char> down;  // channel -> local socket
    std::size_t downBegin = 0;
    std::size_t downEnd = 0;
    std::string clientOut;   // SOCKS replies, always sent before relayed data
    bool isSocks = false;
    bool localEof = false;
    bool eofSent = false;
    bool channelEof = false;
    bool shutdownSent = false;
};

ForwardingService::ForwardingService(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                                     std::shared_ptr<st::ssh::SshInteraction> interaction, ForwardingCallbacks callbacks,
                                     ForwardLimits limits)
    : m_config(std::move(config)),
      m_hostKeys(std::move(hostKeys)),
      m_interaction(std::move(interaction)),
      m_callbacks(std::move(callbacks)),
      m_limits(limits.valid() ? limits : ForwardLimits{}) {}

ForwardingService::~ForwardingService() {
    requestDisconnect();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void ForwardingService::start() {
    if (m_thread.joinable()) {
        return;
    }
    m_thread = std::jthread([this] { run(m_stopSource.get_token()); });
}

void ForwardingService::close() {
    m_closeRequested.store(true);
    m_waiter.wake();
}

void ForwardingService::requestDisconnect() {
    m_stopSource.request_stop();
    m_waiter.wake();
}

bool ForwardingService::waitForFinished(std::chrono::milliseconds timeout) {
    std::unique_lock lock(m_doneMutex);
    return m_doneCv.wait_for(lock, timeout, [this] { return m_finished.load(); });
}

void ForwardingService::notice(const std::string& text) {
    if (m_callbacks.onNotice) {
        m_callbacks.onNotice(text);
    }
}

void ForwardingService::setState(ServiceState next) {
    const ServiceState current = m_state.load();
    if (current == next) {
        return;
    }
    if (!canTransition(current, next)) {
        ST_WARN(kLog, "ignoring invalid service transition {} -> {}", toString(current), toString(next));
        return;
    }
    m_state.store(next);
    ST_INFO(kLog, "service {} -> {}", toString(current), toString(next));
    if (m_callbacks.onState) {
        m_callbacks.onState(next);
    }
}

// ------------------------------------------------------------------------------------------ public rule API

bool ForwardingService::enqueue(Command command) {
    {
        std::lock_guard lock(m_mutex);
        if (m_commandsClosed || m_commands.size() >= m_limits.maxPendingCommands) {
            return false;
        }
        m_commands.push_back(std::move(command));
    }
    m_waiter.wake();
    return true;
}

std::optional<std::string> ForwardingService::addRule(ForwardRule rule) {
    if (m_finished.load() || m_closeRequested.load()) {
        return "The forwarding connection is closed";
    }
    if (auto problem = validate(rule)) {
        return problem;
    }
    {
        std::lock_guard lock(m_mutex);
        if (m_commandsClosed) {
            return "The forwarding connection is closed";
        }
        if (m_snapshot.size() >= m_limits.maxRules) {
            return "Too many forwarding rules (maximum " + std::to_string(m_limits.maxRules) + ")";
        }
        if (rule.id.empty()) {
            do {
                rule.id = "rule-" + std::to_string(m_nextRuleId++);
            } while (m_snapshot.count(rule.id) != 0);
        } else if (m_snapshot.count(rule.id) != 0) {
            return "A rule with this id already exists";
        }
        if (m_commands.size() >= m_limits.maxPendingCommands) {
            return "Too many pending operations";
        }
        ForwardStatus status;
        m_snapshot[rule.id] = {rule, status};
        m_commands.push_back({Command::Kind::Add, rule.id});
    }
    m_waiter.wake();
    return std::nullopt;
}

bool ForwardingService::startRule(const std::string& id) { return enqueue({Command::Kind::Start, id}); }
bool ForwardingService::stopRule(const std::string& id) { return enqueue({Command::Kind::Stop, id}); }
bool ForwardingService::removeRule(const std::string& id) { return enqueue({Command::Kind::Remove, id}); }
void ForwardingService::startAll() { (void)enqueue({Command::Kind::StartAll, {}}); }
void ForwardingService::stopAll() { (void)enqueue({Command::Kind::StopAll, {}}); }

std::vector<ForwardRule> ForwardingService::rules() const {
    std::lock_guard lock(m_mutex);
    std::vector<ForwardRule> out;
    for (const auto& [id, entry] : m_snapshot) {
        out.push_back(entry.first);
    }
    std::sort(out.begin(), out.end(), [](const ForwardRule& a, const ForwardRule& b) { return a.sortOrder < b.sortOrder; });
    return out;
}

std::optional<ForwardStatus> ForwardingService::status(const std::string& id) const {
    std::lock_guard lock(m_mutex);
    const auto it = m_snapshot.find(id);
    if (it == m_snapshot.end()) {
        return std::nullopt;
    }
    return it->second.second;
}

// ------------------------------------------------------------------------------------------ worker

void ForwardingService::run(std::stop_token stop) {
    SshError error;
    bool failed = false;
    {
        st::ssh::SshConnection connection(m_waiter, stop);
        setState(ServiceState::Connecting);
        const st::ssh::HandshakeEnv env{m_config, *m_hostKeys, *m_interaction, [this](const std::string& t) { notice(t); }};
        auto sshError = st::ssh::establish(env, connection, stop, [this](st::ssh::SshState s) {
            if (m_callbacks.onSshState) {
                m_callbacks.onSshState(s);
            }
        });
        if (sshError) {
            error = *sshError;
            failed = error.kind != SshErrorKind::Cancelled;
            if (failed) {
                ST_INFO(kLog, "forwarding connection failed: {}", sshError->describe());
            }
            // Rules that were queued for start never became active: report why.
            std::deque<Command> pending;
            {
                std::lock_guard lock(m_mutex);
                pending.swap(m_commands);
                m_commandsClosed = true;  // anything after this point is refused, never silently dropped
            }
            for (const Command& c : pending) {
                if (c.kind == Command::Kind::Add) {
                    auto rt = std::make_unique<Runtime>();
                    std::lock_guard lock(m_mutex);
                    if (const auto it = m_snapshot.find(c.id); it != m_snapshot.end()) {
                        rt->rule = it->second.first;
                    }
                    m_runtime[c.id] = std::move(rt);
                }
            }
            for (const Command& c : pending) {
                const auto fail = [&](Runtime& rt) {
                    rt.status.state = ForwardState::Disabled;
                    setRuleState(rt, ForwardState::Starting);
                    setRuleState(rt, ForwardState::Failed, error);
                };
                if (c.kind == Command::Kind::Start) {
                    if (auto it = m_runtime.find(c.id); it != m_runtime.end()) fail(*it->second);
                } else if (c.kind == Command::Kind::StartAll) {
                    for (auto& [id, rt] : m_runtime) fail(*rt);
                }
            }
        } else {
            setState(ServiceState::Ready);
            workerLoop(connection, stop, error);
            failed = static_cast<bool>(error) && error.kind != SshErrorKind::Cancelled;
            // Commands that arrived after the loop's last look: close the queue and report starts that will never run.
            std::deque<Command> late;
            {
                std::lock_guard lock(m_mutex);
                late.swap(m_commands);
                m_commandsClosed = true;
            }
            SshError closedError = error;
            if (!closedError) {
                closedError.kind = SshErrorKind::Cancelled;
                closedError.message = "The forwarding connection was closed";
            }
            for (const Command& c : late) {
                if (c.kind != Command::Kind::Start && c.kind != Command::Kind::StartAll) continue;
                for (auto& [id, rt] : m_runtime) {
                    if ((c.kind == Command::Kind::StartAll || id == c.id) &&
                        (rt->status.state == ForwardState::Disabled || rt->status.state == ForwardState::Stopped)) {
                        setRuleState(*rt, ForwardState::Starting);
                        setRuleState(*rt, ForwardState::Failed, closedError);
                    }
                }
            }
        }
        setState(failed ? ServiceState::Failed : ServiceState::Closing);
        // Streams, channels and listeners must go before the session they belong to.
        for (auto& s : m_streams) {
            closeStream(*s);
        }
        m_streams.clear();
        for (auto& [id, rt] : m_runtime) {
            rt->listener.reset();
        }
        connection.disconnect();
    }
    setState(ServiceState::Closed);
    {
        std::lock_guard lock(m_doneMutex);
        m_finished.store(true);
    }
    m_doneCv.notify_all();
    if (m_callbacks.onFinished) {
        m_callbacks.onFinished(failed ? error : SshError{});
    }
}

void ForwardingService::setRuleState(Runtime& rt, ForwardState next, const SshError& error) {
    if (rt.status.state == next) {
        return;
    }
    if (!canTransition(rt.status.state, next)) {
        ST_WARN(kLog, "rule {}: ignoring invalid transition {} -> {}", rt.rule.id, toString(rt.status.state), toString(next));
        return;
    }
    rt.status.state = next;
    if (next == ForwardState::Failed) {
        rt.status.error = error;
    } else {
        rt.status.error = {};
    }
    if (next == ForwardState::Stopped || next == ForwardState::Failed || next == ForwardState::Starting) {
        rt.status.boundPort = next == ForwardState::Starting ? 0 : rt.status.boundPort;
    }
    publish(rt, true);
}

void ForwardingService::publish(Runtime& rt, bool force) {
    const auto now = Clock::now();
    if (!force && now - rt.lastPublish < std::chrono::milliseconds(250)) {
        return;
    }
    rt.lastPublish = now;
    rt.dirty = false;
    {
        std::lock_guard lock(m_mutex);
        if (const auto it = m_snapshot.find(rt.rule.id); it != m_snapshot.end()) {
            it->second.second = rt.status;
        }
    }
    if (m_callbacks.onRuleStatus) {
        m_callbacks.onRuleStatus(rt.rule.id, rt.status);
    }
}

void ForwardingService::applyCommand(const Command& c, st::ssh::SshConnection& connection, std::stop_token stop) {
    switch (c.kind) {
        case Command::Kind::Add: {
            auto rt = std::make_unique<Runtime>();
            {
                std::lock_guard lock(m_mutex);
                const auto it = m_snapshot.find(c.id);
                if (it == m_snapshot.end()) {
                    return;
                }
                rt->rule = it->second.first;
            }
            m_runtime[c.id] = std::move(rt);
            return;
        }
        case Command::Kind::Start: {
            if (auto it = m_runtime.find(c.id); it != m_runtime.end()) startRuntime(*it->second, connection, stop);
            return;
        }
        case Command::Kind::StartAll:
            for (auto& [id, rt] : m_runtime) startRuntime(*rt, connection, stop);
            return;
        case Command::Kind::Stop: {
            if (auto it = m_runtime.find(c.id); it != m_runtime.end()) stopRuntime(*it->second, connection, true);
            return;
        }
        case Command::Kind::StopAll:
            for (auto& [id, rt] : m_runtime) stopRuntime(*rt, connection, true);
            return;
        case Command::Kind::Remove: {
            const auto it = m_runtime.find(c.id);
            if (it == m_runtime.end()) return;
            stopRuntime(*it->second, connection, true);
            m_streams.erase(std::remove_if(m_streams.begin(), m_streams.end(), [](const auto& s) { return s->phase == Stream::Phase::Done; }),
                            m_streams.end());
            m_runtime.erase(it);
            std::lock_guard lock(m_mutex);
            m_snapshot.erase(c.id);
            return;
        }
    }
}

void ForwardingService::startRuntime(Runtime& rt, st::ssh::SshConnection& connection, std::stop_token) {
    if (rt.status.state == ForwardState::Starting || rt.status.state == ForwardState::Active ||
        rt.status.state == ForwardState::Stopping) {
        return;
    }
    rt.status = ForwardStatus{};  // fresh counters for a new run
    rt.status.state = ForwardState::Disabled;
    setRuleState(rt, ForwardState::Starting);
    if (rt.rule.kind == ForwardKind::Remote) {
        auto bound = connection.requestRemoteForward(rt.rule.bindAddress, rt.rule.bindPort, m_limits.requestTimeout);
        if (auto* e = std::get_if<SshError>(&bound)) {
            setRuleState(rt, ForwardState::Failed, *e);
            return;
        }
        rt.remoteActive = true;
        rt.status.boundPort = std::get<std::uint16_t>(bound);
        rt.status.boundAddress = rt.rule.bindAddress;
        setRuleState(rt, ForwardState::Active);
        return;
    }
    auto listener = st::ssh::net::listenTcp(rt.rule.bindAddress, rt.rule.bindPort, 128);
    if (auto* e = std::get_if<SshError>(&listener)) {
        setRuleState(rt, ForwardState::Failed, *e);
        return;
    }
    rt.listener = std::move(std::get<st::ssh::net::UniqueSocket>(listener));
    rt.status.boundPort = st::ssh::net::localPort(rt.listener.get());
    rt.status.boundAddress = rt.rule.bindAddress;
    setRuleState(rt, ForwardState::Active);
}

void ForwardingService::stopRuntime(Runtime& rt, st::ssh::SshConnection& connection, bool connectionAlive) {
    if (rt.status.state != ForwardState::Active && rt.status.state != ForwardState::Starting) {
        return;
    }
    setRuleState(rt, ForwardState::Stopping);
    closeStreamsOf(rt.rule.id);
    rt.listener.reset();
    if (rt.remoteActive && connectionAlive && connection.isConnected()) {
        (void)connection.cancelRemoteForward(rt.rule.bindAddress, rt.status.boundPort, std::chrono::milliseconds(2000));
    }
    rt.remoteActive = false;
    setRuleState(rt, ForwardState::Stopped);
}

void ForwardingService::failAll(const SshError& error) {
    for (auto& s : m_streams) {
        closeStream(*s);
    }
    for (auto& [id, rt] : m_runtime) {
        rt->listener.reset();
        rt->remoteActive = false;
        if (rt->status.state == ForwardState::Active || rt->status.state == ForwardState::Starting ||
            rt->status.state == ForwardState::Stopping) {
            setRuleState(*rt, ForwardState::Failed, error);
        }
    }
}

bool ForwardingService::admit(Runtime& rt) {
    const std::size_t cost = m_limits.bufferPerDirection * 2;
    if (rt.status.activeConnections >= m_limits.maxConnectionsPerRule ||
        (rt.rule.kind == ForwardKind::Dynamic && m_socksActive >= m_limits.maxSocksConnections) ||
        m_bufferedBytes.load() + cost > m_limits.maxTotalBufferedBytes) {
        ++rt.status.rejectedConnections;
        rt.dirty = true;
        return false;
    }
    return true;
}

void ForwardingService::acceptLocal(Runtime& rt, st::ssh::SshConnection& connection) {
    for (int i = 0; i < 16; ++i) {
        auto client = st::ssh::net::acceptTcp(rt.listener.get());
        if (!client.valid()) {
            return;
        }
        if (!admit(rt)) {
            st::ssh::net::abortiveClose(client);
            continue;
        }
        auto s = std::make_unique<Stream>();
        s->id = m_nextStream++;
        s->rule = &rt;
        s->socket = std::move(client);
        s->up.resize(m_limits.bufferPerDirection);
        s->down.resize(m_limits.bufferPerDirection);
        if (rt.rule.kind == ForwardKind::Dynamic) {
            s->isSocks = true;
            s->phase = Stream::Phase::Socks;
            s->deadline = Clock::now() + m_limits.socksHandshakeTimeout;
            ++m_socksActive;
        } else {
            s->channel = connection.newDirectTcpIp(rt.rule.destHost, rt.rule.destPort, "127.0.0.1", 0);
            if (!s->channel) {
                ++rt.status.failedConnections;
                continue;
            }
            s->phase = Stream::Phase::Opening;
            s->deadline = Clock::now() + m_limits.channelOpenTimeout;
        }
        ++rt.status.activeConnections;
        ++rt.status.totalConnections;
        rt.dirty = true;
        m_bufferedBytes += m_limits.bufferPerDirection * 2;
        ++m_activeStreams;
        m_streams.push_back(std::move(s));
    }
}

void ForwardingService::acceptRemote(st::ssh::SshConnection& connection, std::stop_token stop) {
    for (int i = 0; i < 16; ++i) {
        std::uint16_t listenPort = 0;
        std::string origin;
        auto channel = connection.acceptForwarded(listenPort, origin);
        if (!channel) {
            return;
        }
        Runtime* match = nullptr;
        for (auto& [id, rt] : m_runtime) {
            if (rt->rule.kind == ForwardKind::Remote && rt->status.state == ForwardState::Active &&
                rt->status.boundPort == listenPort) {
                match = rt.get();
                break;
            }
        }
        if (match == nullptr) {
            ST_WARN(kLog, "forwarded connection for unknown port {} refused", listenPort);
            continue;  // the channel is closed when it goes out of scope
        }
        if (!admit(*match)) {
            continue;
        }
        st::ssh::net::ConnectOptions options;
        options.host = match->rule.destHost;
        options.port = match->rule.destPort;
        options.timeout = m_limits.localConnectTimeout;
        auto local = st::ssh::net::connectTcp(options, stop);
        if (auto* e = std::get_if<SshError>(&local)) {
            ++match->status.failedConnections;
            match->status.lastConnectionError = e->message;
            match->dirty = true;
            continue;
        }
        auto s = std::make_unique<Stream>();
        s->id = m_nextStream++;
        s->rule = match;
        s->socket = std::move(std::get<st::ssh::net::UniqueSocket>(local));
        s->channel = std::move(channel);
        s->up.resize(m_limits.bufferPerDirection);
        s->down.resize(m_limits.bufferPerDirection);
        s->phase = Stream::Phase::Relay;
        ++match->status.activeConnections;
        ++match->status.totalConnections;
        match->dirty = true;
        m_bufferedBytes += m_limits.bufferPerDirection * 2;
        ++m_activeStreams;
        m_streams.push_back(std::move(s));
    }
}

void ForwardingService::closeStream(Stream& s) {
    if (s.phase == Stream::Phase::Done) {
        return;
    }
    s.phase = Stream::Phase::Done;
    s.channel.reset();
    s.socket.reset();
    if (s.isSocks && m_socksActive > 0) {
        --m_socksActive;
    }
    if (s.rule != nullptr && s.rule->status.activeConnections > 0) {
        --s.rule->status.activeConnections;
        s.rule->dirty = true;
    }
    m_bufferedBytes -= m_limits.bufferPerDirection * 2;
    --m_activeStreams;
    s.up = {};
    s.down = {};
}

void ForwardingService::closeStreamsOf(const std::string& ruleId) {
    for (auto& s : m_streams) {
        if (s->rule != nullptr && s->rule->rule.id == ruleId) {
            closeStream(*s);
        }
    }
}

bool ForwardingService::serviceStream(Stream& s, st::ssh::SshConnection& connection, std::stop_token) {
    using Phase = Stream::Phase;
    using st::ssh::net::IoStatus;
    namespace net = st::ssh::net;
    bool progress = false;
    const auto now = Clock::now();
    Runtime& rule = *s.rule;

    const auto flushClient = [&] {
        if (s.clientOut.empty()) {
            return;
        }
        IoStatus status;
        const long n = net::sendSome(s.socket.get(), s.clientOut.data(), s.clientOut.size(), status);
        if (n > 0) {
            s.clientOut.erase(0, static_cast<std::size_t>(n));
            progress = true;
        } else if (status == IoStatus::Closed || status == IoStatus::Error) {
            closeStream(s);
        }
    };
    // A connection that could not be established. SOCKS clients get a proper reply before the socket closes.
    const auto fail = [&](const std::string& why, Socks5Parser::Reply reply) {
        ++rule.status.failedConnections;
        rule.status.lastConnectionError = why;
        rule.dirty = true;
        ST_INFO(kLog, "rule {}: connection failed: {}", rule.rule.id, why);
        if (s.isSocks) {
            s.clientOut += Socks5Parser::reply(reply);
            s.channel.reset();
            s.phase = Phase::Flushing;
        } else {
            closeStream(s);
        }
        progress = true;
    };

    if (s.phase == Phase::Socks) {
        char buffer[Socks5Parser::kMaxHandshakeBytes];
        IoStatus status;
        const long n = net::recvSome(s.socket.get(), buffer, sizeof buffer, status);
        if (n > 0) {
            progress = true;
            const auto result = s.socks.feed(std::string_view(buffer, static_cast<std::size_t>(n)));
            s.clientOut += s.socks.takeOutput();
            if (result == Socks5Parser::Status::Failed) {
                ++rule.status.failedConnections;
                rule.status.lastConnectionError = s.socks.error();
                rule.dirty = true;
                s.phase = Phase::Flushing;
            } else if (result == Socks5Parser::Status::Connect) {
                const auto& request = s.socks.request();
                s.channel = connection.newDirectTcpIp(request.host, request.port, "127.0.0.1", 0);
                if (!s.channel) {
                    fail("Cannot create an SSH channel", Socks5Parser::Reply::GeneralFailure);
                } else {
                    const std::string rest = s.socks.takeRemainder();
                    std::copy(rest.begin(), rest.end(), s.up.begin());
                    s.upEnd = rest.size();
                    s.phase = Phase::Opening;
                    s.deadline = now + m_limits.channelOpenTimeout;
                }
            }
        } else if (status == IoStatus::Closed || status == IoStatus::Error) {
            closeStream(s);
            return true;
        } else if (now > s.deadline) {
            ++rule.status.failedConnections;
            rule.status.lastConnectionError = "SOCKS5 handshake timed out";
            rule.dirty = true;
            closeStream(s);
            return true;
        }
    }

    if (s.phase == Phase::Socks || s.phase == Phase::Opening) {
        flushClient();  // the greeting reply must reach the client before it sends the request
    }

    if (s.phase == Phase::Opening) {
        SshError error;
        switch (s.channel->pollOpen(error)) {
            case SshChannel::OpenStatus::Pending:
                if (now > s.deadline) {
                    fail("Opening the channel timed out", Socks5Parser::Reply::HostUnreachable);
                }
                break;
            case SshChannel::OpenStatus::Open:
                if (s.isSocks) {
                    s.clientOut += Socks5Parser::reply(Socks5Parser::Reply::Succeeded);
                }
                s.phase = Phase::Relay;
                progress = true;
                break;
            case SshChannel::OpenStatus::Failed:
                fail(error.detail.empty() ? error.message : error.message + " (" + error.detail + ")", socksReplyFor(error));
                break;
        }
    }

    if (s.phase == Phase::Flushing) {
        flushClient();
        if (s.phase == Phase::Flushing && s.clientOut.empty()) {
            closeStream(s);
        }
        return true;
    }

    if (s.phase == Phase::Relay) {
        flushClient();
        if (s.phase == Phase::Done) {
            return true;
        }
        if (s.clientOut.empty()) {  // channel -> local socket (SOCKS reply first)
            if (s.downBegin < s.downEnd) {
                IoStatus status;
                const long n = net::sendSome(s.socket.get(), s.down.data() + s.downBegin, s.downEnd - s.downBegin, status);
                if (n > 0) {
                    s.downBegin += static_cast<std::size_t>(n);
                    rule.status.bytesFromRemote += static_cast<std::uint64_t>(n);
                    m_bytes += static_cast<std::uint64_t>(n);
                    rule.dirty = true;
                    progress = true;
                } else if (status == IoStatus::Closed || status == IoStatus::Error) {
                    closeStream(s);
                    return true;
                }
                if (s.downBegin == s.downEnd) {
                    s.downBegin = s.downEnd = 0;
                }
            }
            if (s.downBegin == s.downEnd && !s.channelEof) {
                std::size_t produced = 0;
                switch (s.channel->read(s.down.data(), s.down.size(), produced)) {
                    case SshChannel::ReadStatus::Data:
                        s.downEnd = produced;
                        progress = true;
                        break;
                    case SshChannel::ReadStatus::Eof:
                        s.channelEof = true;
                        progress = true;
                        break;
                    case SshChannel::ReadStatus::Error:
                        closeStream(s);
                        return true;
                    case SshChannel::ReadStatus::NoData: break;
                }
            }
            if (s.channelEof && s.downBegin == s.downEnd && !s.shutdownSent) {
                net::shutdownSend(s.socket.get());
                s.shutdownSent = true;
                progress = true;
            }
        }
        if (s.upBegin < s.upEnd) {  // local socket -> channel
            const long n = s.channel->write(s.up.data() + s.upBegin, s.upEnd - s.upBegin);
            if (n < 0) {
                closeStream(s);
                return true;
            }
            if (n > 0) {
                s.upBegin += static_cast<std::size_t>(n);
                rule.status.bytesToRemote += static_cast<std::uint64_t>(n);
                m_bytes += static_cast<std::uint64_t>(n);
                rule.dirty = true;
                progress = true;
            }
            if (s.upBegin == s.upEnd) {
                s.upBegin = s.upEnd = 0;
            }
        }
        if (s.upBegin == s.upEnd && !s.localEof) {
            IoStatus status;
            const long n = net::recvSome(s.socket.get(), s.up.data(), s.up.size(), status);
            if (n > 0) {
                s.upBegin = 0;
                s.upEnd = static_cast<std::size_t>(n);
                progress = true;
            } else if (status == IoStatus::Closed) {
                s.localEof = true;
                progress = true;
            } else if (status == IoStatus::Error) {
                closeStream(s);
                return true;
            }
        }
        if (s.localEof && s.upBegin == s.upEnd && !s.eofSent) {
            s.channel->sendEof();
            s.eofSent = true;
            progress = true;
        }
        if (s.shutdownSent && s.eofSent) {
            closeStream(s);  // both directions finished
            progress = true;
        }
    }
    return progress;
}

void ForwardingService::workerLoop(st::ssh::SshConnection& connection, std::stop_token stop, SshError& error) {
    namespace net = st::ssh::net;
    auto lastKeepalive = Clock::now();
    auto lastActivity = Clock::now();
    std::vector<net::PollItem> items;
    for (;;) {
        if (stop.stop_requested()) {
            break;
        }
        std::deque<Command> commands;
        {
            std::lock_guard lock(m_mutex);
            commands.swap(m_commands);
        }
        for (const Command& c : commands) {
            applyCommand(c, connection, stop);
        }
        if (m_closeRequested.load()) {
            setState(ServiceState::Closing);
            for (auto& [id, rt] : m_runtime) {
                stopRuntime(*rt, connection, true);
            }
            return;
        }
        if (connection.transportClosed()) {
            error = connection.describeFailure(SshErrorKind::ConnectionLost, "The SSH connection was lost");
            break;
        }
        bool progress = false;
        for (auto& [id, rt] : m_runtime) {
            if (rt->status.state == ForwardState::Active && rt->listener.valid()) {
                acceptLocal(*rt, connection);
            }
        }
        // Polling for server-initiated channels makes libssh overwrite its last error text, so only do it while a remote
        // forward is active (the text of a refused channel open is valuable for diagnostics).
        if (std::any_of(m_runtime.begin(), m_runtime.end(), [](const auto& e) {
                return e.second->rule.kind == ForwardKind::Remote && e.second->status.state == ForwardState::Active;
            })) {
            acceptRemote(connection, stop);
        }
        for (auto& s : m_streams) {
            if (s->phase != Stream::Phase::Done) {
                progress = serviceStream(*s, connection, stop) || progress;
            }
        }
        m_streams.erase(std::remove_if(m_streams.begin(), m_streams.end(), [](const auto& s) { return s->phase == Stream::Phase::Done; }),
                        m_streams.end());
        const auto now = Clock::now();
        if (m_config.keepalive.enabled && now - lastKeepalive >= m_config.keepalive.interval) {
            lastKeepalive = now;
            (void)connection.sendKeepalive();
        }
        for (auto& [id, rt] : m_runtime) {
            if (rt->dirty) {
                publish(*rt, false);
            }
        }
        if (progress) {
            lastActivity = now;
            continue;
        }
        items.clear();
        for (auto& [id, rt] : m_runtime) {
            if (rt->listener.valid()) {
                net::PollItem item;
                item.socket = rt->listener.get();
                items.push_back(item);
            }
        }
        for (auto& s : m_streams) {
            net::PollItem item;
            item.socket = s->socket.get();
            item.wantRead = s->phase == Stream::Phase::Socks ||
                            (s->phase == Stream::Phase::Relay && s->upBegin == s->upEnd && !s->localEof);
            item.wantWrite = !s->clientOut.empty() || s->downBegin < s->downEnd;
            if ((item.wantRead || item.wantWrite) && item.socket != net::kInvalidSocket) {
                items.push_back(item);
            }
        }
        // libssh can hold output that no socket event announces, so never sleep long while traffic is recent.
        const bool recent = now - lastActivity < std::chrono::milliseconds(300) || !m_streams.empty();
        (void)m_waiter.waitMany(items, std::chrono::milliseconds(recent ? 2 : 50));
    }
    // Immediate stop or connection loss.
    if (error) {
        failAll(error);
    } else {
        for (auto& [id, rt] : m_runtime) {
            stopRuntime(*rt, connection, false);
        }
    }
}

}  // namespace st::forwarding

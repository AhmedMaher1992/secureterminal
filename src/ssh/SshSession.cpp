#include "ssh/SshSession.h"

#include "ssh/agent/AgentProtocol.h"
#include "ssh/agent/ForwardedAgent.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "common/Logger.h"
#include "ssh/SshConnection.h"
#include "ssh/SshHandshake.h"

namespace st::ssh {

namespace {

constexpr const char* kLog = "ssh";
constexpr std::size_t kReadChunk = 64 * 1024;
constexpr std::size_t kWriteChunk = 32 * 1024;
constexpr std::size_t kTakeAtOnce = 32 * 1024;
constexpr std::uint64_t kRecordLimit = 256ull * 1024 * 1024;

}  // namespace

SshSession::SshSession(SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                       std::shared_ptr<SshInteraction> interaction, SshSessionCallbacks callbacks)
    : m_config(std::move(config)),
      m_hostKeys(std::move(hostKeys)),
      m_interaction(std::move(interaction)),
      m_callbacks(std::move(callbacks)) {
    m_pendingSize.store((static_cast<std::uint32_t>(m_config.columns) << 16) | m_config.rows);
}

SshSession::~SshSession() {
    requestDisconnect();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void SshSession::start() {
    if (m_thread.joinable()) {
        return;
    }
    m_thread = std::jthread([this] { run(m_stopSource.get_token()); });
}

std::size_t SshSession::pendingInput() const {
    std::lock_guard lock(m_inputMutex);
    return m_input.size() + m_taken.load();
}

std::size_t SshSession::discardPendingInput() {
    std::lock_guard lock(m_inputMutex);
    const std::size_t n = m_input.size();
    st::security::secureZero(m_input.data(), m_input.size());
    m_input.clear();
    return n;
}

bool SshSession::write(const char* data, std::size_t size) {
    if (!m_accepting.load() || size == 0) {
        return false;
    }
    {
        std::lock_guard lock(m_inputMutex);
        if (m_input.size() + size > kInputCapacity) {
            return false;
        }
        m_input.append(data, size);
    }
    m_waiter.wake();
    return true;
}

void SshSession::resize(std::uint16_t columns, std::uint16_t rows) {
    if (columns == 0 || rows == 0) {
        return;
    }
    m_pendingSize.store((static_cast<std::uint32_t>(columns) << 16) | rows);
    m_resizeDirty.store(true);
    m_waiter.wake();
}

void SshSession::setReadPaused(bool paused) {
    m_readPaused.store(paused);
    if (!paused) {
        m_waiter.wake();
    }
}

void SshSession::requestDisconnect() {
    m_accepting.store(false);
    m_stopSource.request_stop();
    m_waiter.wake();
}

bool SshSession::waitForFinished(std::chrono::milliseconds timeout) {
    std::unique_lock lock(m_doneMutex);
    return m_doneCv.wait_for(lock, timeout, [this] { return m_finished.load(); });
}

void SshSession::notice(const std::string& text) {
    if (m_callbacks.onNotice) {
        m_callbacks.onNotice(text);
    }
}

void SshSession::setState(SshState next) {
    const SshState current = m_state.load();
    if (current == next) {
        return;
    }
    if (!canTransition(current, next)) {
        ST_WARN(kLog, "ignoring invalid state transition {} -> {}", toString(current), toString(next));
        return;
    }
    m_state.store(next);
    ST_INFO(kLog, "state {} -> {}", toString(current), toString(next));
    if (m_callbacks.onState) {
        m_callbacks.onState(next);
    }
}

void SshSession::run(std::stop_token stop) {
    std::optional<SshError> error;
    std::optional<int> exitStatus;
    {
        SshConnection connection(m_waiter, stop);
        std::unique_ptr<SshChannel> channel;

        error = [&]() -> std::optional<SshError> {
            const HandshakeEnv env{m_config, *m_hostKeys, *m_interaction, [this](const std::string& text) { notice(text); }};
            if (auto e = establish(env, connection, stop, [this](SshState s) { setState(s); })) {
                return e;
            }
            setState(SshState::ChannelOpening);
            const std::uint32_t size = m_pendingSize.load();
            TerminalChannelRequest request;
            request.terminalType = m_config.terminalType;
            request.columns = static_cast<std::uint16_t>(size >> 16);
            request.rows = static_cast<std::uint16_t>(size & 0xffff);
            request.command = m_config.startupCommand;
            request.environment = m_config.environment;
            request.forwardAgent = m_config.forwardAgent;
            auto opened = connection.openTerminalChannel(request, m_config.timeouts.channel);
            if (auto* e = std::get_if<SshError>(&opened)) {
                return *e;
            }
            TerminalChannel& terminal = std::get<TerminalChannel>(opened);
            channel = std::move(terminal.channel);
            if (!terminal.refusedEnvironment.empty() && m_callbacks.onEnvironmentRefused) {
                m_callbacks.onEnvironmentRefused(terminal.refusedEnvironment);
            }
            if (m_config.forwardAgent) {
                // The request carries no reply (libssh sends want_reply = 0), so a server that does not allow forwarding
                // is indistinguishable here; it simply never opens an agent channel.
                if (terminal.agentForwarding) {
                    notice("Agent forwarding requested: if the server allows it, processes there can use your keys while "
                           "connected.");
                } else {
                    notice("Agent forwarding could not be requested.");
                }
                if (m_callbacks.onAgentForwarding) m_callbacks.onAgentForwarding(terminal.agentForwarding, 0, 0);
            }
            m_agentForwardingActive = terminal.agentForwarding;
            m_resizeDirty.store(m_pendingSize.load() != size);  // a resize that raced with channel opening
            m_accepting.store(true);
            setState(SshState::Running);
            return terminalLoop(*channel, connection, stop, exitStatus);
        }();

        m_accepting.store(false);
        if (error) {
            ST_INFO(kLog, "session ended with error {}: {}", toString(error->kind), error->message);
        }
        setState(SshState::Closing);
        if (channel) {
            channel->sendEofAndClose();
            channel.reset();
        }
        connection.disconnect();
    }
    {
        std::lock_guard lock(m_inputMutex);
        st::security::secureZero(m_input.data(), m_input.size());
        m_input.clear();
    }
    setState(SshState::Disconnected);
    {
        std::lock_guard lock(m_doneMutex);
        m_finished.store(true);
    }
    m_doneCv.notify_all();
    if (m_callbacks.onFinished) {
        m_callbacks.onFinished(error.value_or(SshError{}), exitStatus);
    }
}

std::optional<SshError> SshSession::terminalLoop(SshChannel& channel, SshConnection& connection, std::stop_token stop,
                                                 std::optional<int>& exitStatus) {
    std::vector<char> buffer(kReadChunk);
    std::string outgoing;
    std::size_t outgoingPos = 0;
    std::ofstream recording;
    std::uint64_t recorded = 0;
    if (!m_config.recordOutputPath.empty()) {
        recording.open(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(m_config.recordOutputPath.data()),
                                                           m_config.recordOutputPath.size())),
                       std::ios::binary | std::ios::trunc);
        if (!recording) {
            notice("Cannot open the diagnostic recording file; recording is disabled.");
        } else {
            ST_WARN(kLog, "raw server output is being recorded to a file (diagnostics enabled)");
        }
    }

    // Forwarded agent channels (only when the server accepted agent forwarding). Requests are filtered here and
    // answered by ForwardedAgent on its own thread; replies come back through takeReplies() and a waiter wake-up.
    struct AgentStream {
        int id = 0;
        std::unique_ptr<SshChannel> channel;
        agent::FrameReader reader;
        std::string out;
        std::size_t outPos = 0;
    };
    std::vector<AgentStream> agentStreams;
    std::unique_ptr<agent::ForwardedAgent> forwardedAgent;
    int nextStream = 0;
    std::uint64_t agentRequests = 0;
    std::size_t reportedStreams = 0;
    auto reportAgent = [&] {
        if (m_callbacks.onAgentForwarding) {
            m_callbacks.onAgentForwarding(true, static_cast<int>(agentStreams.size()), agentRequests);
        }
    };
    auto serviceAgent = [&]() -> bool {
        bool moved = false;
        for (auto& c : connection.takeAgentChannels()) {
            if (!forwardedAgent) {
                forwardedAgent = std::make_unique<agent::ForwardedAgent>(m_config.agentSource, std::chrono::seconds(30),
                                                                         [this] { m_waiter.wake(); });
            }
            if (nextStream == 0) {
                notice("The server is using the forwarded agent.");
            }
            AgentStream s;
            s.id = ++nextStream;
            s.channel = std::move(c);
            agentStreams.push_back(std::move(s));
            moved = true;
        }
        if (forwardedAgent) {
            for (auto& [id, frame] : forwardedAgent->takeReplies()) {
                for (auto& s : agentStreams) {
                    if (s.id == id) s.out += frame;
                }
            }
        }
        std::vector<char> chunk(8192);
        for (auto it = agentStreams.begin(); it != agentStreams.end();) {
            bool closed = false;
            for (int i = 0; i < 4; ++i) {
                std::size_t produced = 0;
                const auto st = it->channel->read(chunk.data(), chunk.size(), produced);
                if (st == SshChannel::ReadStatus::Data) {
                    it->reader.append(chunk.data(), produced);
                    moved = true;
                } else {
                    closed = st == SshChannel::ReadStatus::Eof || st == SshChannel::ReadStatus::Error;
                    break;
                }
            }
            std::string body;
            for (;;) {
                const auto fs = it->reader.next(body);
                if (fs == agent::FrameReader::Status::NeedMore) break;
                if (fs == agent::FrameReader::Status::TooLarge) {
                    closed = true;
                    break;
                }
                ++agentRequests;
                if (fs == agent::FrameReader::Status::Frame && agent::isAllowedRequest(static_cast<std::uint8_t>(body[0]))) {
                    forwardedAgent->submit(it->id, std::move(body));
                } else {
                    it->out += agent::failureFrame();  // add/remove/lock/extension requests never reach the agent
                }
                reportAgent();
            }
            while (!closed && it->outPos < it->out.size()) {
                const long w = it->channel->write(it->out.data() + it->outPos, it->out.size() - it->outPos);
                if (w < 0) {
                    closed = true;
                } else if (w == 0) {
                    break;
                } else {
                    it->outPos += static_cast<std::size_t>(w);
                    moved = true;
                }
            }
            if (it->outPos >= it->out.size()) {
                it->out.clear();
                it->outPos = 0;
            }
            if (closed) {
                forwardedAgent->close(it->id);
                it->channel->sendEofAndClose();
                connection.agentChannelClosed();
                it = agentStreams.erase(it);
                moved = true;
            } else {
                ++it;
            }
        }
        if (agentStreams.size() != reportedStreams) {
            reportedStreams = agentStreams.size();
            reportAgent();
        }
        return moved;
    };

    bool eof = false;
    auto lastActivity = std::chrono::steady_clock::now();
    while (!stop.stop_requested()) {
        bool progress = false;
        if (m_agentForwardingActive && serviceAgent()) {
            progress = true;
        }
        if (m_config.keepalive.enabled && std::chrono::steady_clock::now() - lastActivity >= m_config.keepalive.interval) {
            lastActivity = std::chrono::steady_clock::now();
            if (!connection.sendKeepalive()) {
                return connection.describeFailure(SshErrorKind::ConnectionLost, "The connection was lost (keepalive failed)");
            }
        }
        if (!m_readPaused.load()) {
            for (int i = 0; i < 16 && !m_readPaused.load(); ++i) {
                std::size_t produced = 0;
                const auto status = channel.read(buffer.data(), buffer.size(), produced);
                if (status == SshChannel::ReadStatus::Data) {
                    progress = true;
                    m_bytesIn.fetch_add(produced);
                    if (m_callbacks.onOutput) {
                        m_callbacks.onOutput(buffer.data(), produced);
                    }
                    if (recording && recorded < kRecordLimit) {
                        recording.write(buffer.data(), static_cast<std::streamsize>(produced));
                        recorded += produced;
                    }
                } else if (status == SshChannel::ReadStatus::Eof) {
                    eof = true;
                    break;
                } else if (status == SshChannel::ReadStatus::Error) {
                    return connection.describeFailure(SshErrorKind::ConnectionLost, "The connection was lost");
                } else {
                    break;
                }
            }
        }
        if (eof) {
            break;
        }

        if (outgoingPos >= outgoing.size()) {
            st::security::secureZero(outgoing.data(), outgoing.size());
            outgoing.clear();
            outgoingPos = 0;
            std::lock_guard lock(m_inputMutex);
            // Not all of it at once: what is still here can be discarded.
            const std::size_t n = std::min(kTakeAtOnce, m_input.size());
            outgoing.assign(m_input, 0, n);
            st::security::secureZero(m_input.data(), n);
            m_input.erase(0, n);
            m_taken = n;
        }
        if (outgoingPos < outgoing.size()) {
            const std::size_t chunk = std::min(kWriteChunk, outgoing.size() - outgoingPos);
            const long written = channel.write(outgoing.data() + outgoingPos, chunk);
            if (written < 0) {
                return connection.describeFailure(SshErrorKind::ConnectionLost, "Writing to the connection failed");
            }
            if (written > 0) {
                outgoingPos += static_cast<std::size_t>(written);
                m_taken = outgoing.size() - outgoingPos;
                m_bytesOut.fetch_add(static_cast<std::uint64_t>(written));
                progress = true;
            }
        }

        if (m_resizeDirty.exchange(false)) {
            const std::uint32_t size = m_pendingSize.load();
            bool failed = false;
            if (!channel.resize(static_cast<std::uint16_t>(size >> 16), static_cast<std::uint16_t>(size & 0xffff), failed)) {
                m_resizeDirty.store(true);  // would block: retry
            } else if (failed) {
                notice("The server did not accept the terminal resize.");
            }
        }

        if (progress) {
            lastActivity = std::chrono::steady_clock::now();
        }
        if (!progress) {
            const bool inputWaiting = outgoingPos < outgoing.size();
            // A paused reader must not poll the socket: pending data would make wait() return at once.
            m_waiter.setWatching(!m_readPaused.load());
            (void)m_waiter.wait(std::chrono::milliseconds(inputWaiting || m_resizeDirty.load() ? 5 : 100));
        }
    }

    st::security::secureZero(outgoing.data(), outgoing.size());
    if (eof) {
        // The exit status arrives with (or shortly after) the channel close.
        for (int i = 0; i < 25 && !stop.stop_requested(); ++i) {
            exitStatus = channel.exitStatus();
            if (exitStatus) {
                break;
            }
            std::size_t produced = 0;
            (void)channel.read(buffer.data(), buffer.size(), produced);
            (void)m_waiter.wait(std::chrono::milliseconds(20));
        }
    }
    return std::nullopt;
}

}  // namespace st::ssh
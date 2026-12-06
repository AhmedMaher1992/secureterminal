#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "forwarding/ForwardTypes.h"
#include "forwarding/Socks5.h"
#include "security/HostKeyStore.h"
#include "ssh/SshConfig.h"
#include "ssh/SshInteraction.h"
#include "ssh/net/Net.h"

namespace st::ssh {
class SshConnection;
class SshChannel;
}  // namespace st::ssh

namespace st::forwarding {

/// State of the SSH connection that carries the rules. Independent of the state of any individual rule.
enum class ServiceState { Created, Connecting, Ready, Closing, Closed, Failed };

[[nodiscard]] const char* toString(ServiceState state) noexcept;
/// Created -> Connecting | Closed; Connecting -> Ready | Failed | Closing; Ready -> Closing | Failed;
/// Closing -> Closed | Failed; Failed -> Closed.
[[nodiscard]] bool canTransition(ServiceState from, ServiceState to) noexcept;

/// All callbacks run on the worker thread, must be quick and non-blocking, and are never called after onFinished.
struct ForwardingCallbacks {
    std::function<void(ServiceState)> onState;
    std::function<void(st::ssh::SshState)> onSshState;  // finer progress while Connecting
    std::function<void(const std::string&)> onNotice;   // user-visible remarks, e.g. "Connecting to jump host 1/2"
    /// Every state change of a rule, and counter updates at most ~4 times per second.
    std::function<void(const std::string& ruleId, const ForwardStatus&)> onRuleStatus;
    /// Exactly once, last. Empty error = clean close.
    std::function<void(const st::ssh::SshError&)> onFinished;
};

/// One SSH connection (own socket, own libssh session, own worker thread; through the session's jump chain when
/// configured) that carries any number of forwarding rules as direct-tcpip / forwarded-tcpip channels.
///
/// UI independent: no Qt. Threading: every public method may be called from any thread and never blocks; commands are
/// queued (bounded) and executed by the worker, the only thread that touches the libssh session and every forwarding
/// socket. A rule failing (bind error, server rejection, refused destination) never affects the other rules. When the
/// SSH connection is lost every rule becomes Failed, all sockets and channels are closed and the service finishes;
/// restarting means creating a new service (the controller does this on a manual restart).
///
/// Resource limits (ForwardLimits): connections per rule, SOCKS connections, per-stream buffers and the total buffered
/// bytes are all bounded; new connections beyond a limit are refused, existing ones are unaffected.
class ForwardingService {
public:
    ForwardingService(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                      std::shared_ptr<st::ssh::SshInteraction> interaction, ForwardingCallbacks callbacks,
                      ForwardLimits limits = {});
    ~ForwardingService();
    ForwardingService(const ForwardingService&) = delete;
    ForwardingService& operator=(const ForwardingService&) = delete;

    void start();
    /// Graceful: stops every rule (cancelling remote forwards), then disconnects. Does not wait.
    void close();
    /// Immediate: stops the worker as soon as possible. Does not wait.
    void requestDisconnect();
    bool waitForFinished(std::chrono::milliseconds timeout);
    [[nodiscard]] ServiceState state() const noexcept { return m_state.load(); }
    [[nodiscard]] bool finished() const noexcept { return m_finished.load(); }
    [[nodiscard]] const st::ssh::SshSessionConfig& config() const noexcept { return m_config; }

    // ---- rules. All return false / an error text instead of blocking. A rule only starts with startRule/startAll.
    /// Validates and adds a rule in state Disabled; assigns an id when empty. Returns an error message or nullopt.
    [[nodiscard]] std::optional<std::string> addRule(ForwardRule rule);
    [[nodiscard]] bool startRule(const std::string& id);
    [[nodiscard]] bool stopRule(const std::string& id);
    /// Stops the rule (if running) and forgets it.
    [[nodiscard]] bool removeRule(const std::string& id);
    void startAll();
    void stopAll();
    [[nodiscard]] std::vector<ForwardRule> rules() const;
    [[nodiscard]] std::optional<ForwardStatus> status(const std::string& id) const;

    // ---- observability (thread-safe)
    [[nodiscard]] std::uint32_t activeStreams() const noexcept { return m_activeStreams.load(); }
    [[nodiscard]] std::size_t bufferedBytes() const noexcept { return m_bufferedBytes.load(); }
    [[nodiscard]] std::uint64_t bytesForwarded() const noexcept { return m_bytes.load(); }
    [[nodiscard]] const ForwardLimits& limits() const noexcept { return m_limits; }

private:
    struct Command {
        enum class Kind { Start, Stop, Remove, StartAll, StopAll, Add };
        Kind kind = Kind::Start;
        std::string id;
    };
    struct Runtime;
    struct Stream;

    bool enqueue(Command command);
    void run(std::stop_token stop);
    void workerLoop(st::ssh::SshConnection& connection, std::stop_token stop, st::ssh::SshError& error);
    void setState(ServiceState next);
    void notice(const std::string& text);

    // worker-thread only
    void applyCommand(const Command& command, st::ssh::SshConnection& connection, std::stop_token stop);
    void startRuntime(Runtime& rt, st::ssh::SshConnection& connection, std::stop_token stop);
    void stopRuntime(Runtime& rt, st::ssh::SshConnection& connection, bool connectionAlive);
    void failAll(const st::ssh::SshError& error);
    void acceptLocal(Runtime& rt, st::ssh::SshConnection& connection);
    void acceptRemote(st::ssh::SshConnection& connection, std::stop_token stop);
    bool serviceStream(Stream& s, st::ssh::SshConnection& connection, std::stop_token stop);
    void closeStream(Stream& s);
    void closeStreamsOf(const std::string& ruleId);
    void setRuleState(Runtime& rt, ForwardState next, const st::ssh::SshError& error = {});
    void publish(Runtime& rt, bool force);
    bool admit(Runtime& rt);

    st::ssh::SshSessionConfig m_config;
    std::shared_ptr<st::security::HostKeyStore> m_hostKeys;
    std::shared_ptr<st::ssh::SshInteraction> m_interaction;
    ForwardingCallbacks m_callbacks;
    ForwardLimits m_limits;

    std::atomic<ServiceState> m_state{ServiceState::Created};
    std::atomic<bool> m_finished{false};
    std::atomic<bool> m_closeRequested{false};
    std::stop_source m_stopSource;
    st::ssh::net::SocketWaiter m_waiter;
    std::jthread m_thread;
    std::mutex m_doneMutex;
    std::condition_variable m_doneCv;

    mutable std::mutex m_mutex;  // commands + snapshot
    std::deque<Command> m_commands;
    // Set (under m_mutex) once the worker takes its last look at m_commands: later commands are refused instead of
    // being accepted and never processed.
    bool m_commandsClosed = false;
    std::map<std::string, std::pair<ForwardRule, ForwardStatus>> m_snapshot;
    std::uint64_t m_nextRuleId = 1;

    // worker-only state
    std::map<std::string, std::unique_ptr<Runtime>> m_runtime;
    std::vector<std::unique_ptr<Stream>> m_streams;
    std::uint64_t m_nextStream = 1;
    std::uint32_t m_socksActive = 0;

    std::atomic<std::uint32_t> m_activeStreams{0};
    std::atomic<std::size_t> m_bufferedBytes{0};
    std::atomic<std::uint64_t> m_bytes{0};
};

}  // namespace st::forwarding

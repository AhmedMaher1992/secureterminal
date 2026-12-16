#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <vector>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>

#include "security/HostKeyStore.h"
#include "ssh/SshConfig.h"
#include "ssh/SshInteraction.h"
#include "ssh/SshTypes.h"
#include "ssh/net/Net.h"

namespace st::ssh {

class SshConnection;
class SshChannel;

// Callbacks run on the session's worker thread. They must be quick and must not touch
// widgets; SshTransport turns them into queued Qt calls.
struct SshSessionCallbacks {
    std::function<void(SshState)> onState;
    std::function<void(const char* data, std::size_t size)> onOutput;
    std::function<void(const std::string&)> onNotice;
    // Agent forwarding (Phase 9): `active` once the server accepted it; open forwarded channels; requests answered.
    std::function<void(bool active, int channels, std::uint64_t requests)> onAgentForwarding;
    // Environment variables the server refused (AcceptEnv), reported once after the channel opened.
    std::function<void(const std::vector<std::string>& names)> onEnvironmentRefused;
    // Called exactly once, last. `error` is empty for a clean end (remote exit or local disconnect).
    std::function<void(const SshError& error, std::optional<int> exitStatus)> onFinished;
};

/// Owns the worker thread of one SSH terminal session and runs the connection state machine:
///
///   Disconnected -> Connecting -> TransportEstablished -> KeyExchange -> HostKeyVerification
///   -> Authenticating -> Authenticated -> ChannelOpening -> Running -> Closing -> Disconnected
///
/// Any state falls into Closing on failure or on requestDisconnect(). A session object is
/// single-use; reconnecting creates a new SshSession from the same configuration (a later
/// phase can add backoff on top without changing this class).
///
/// Threading: start(), write(), resize(), setReadPaused(), requestDisconnect() may be called from
/// any thread and never block. Everything else runs on the worker thread.
class SshSession {
public:
    static constexpr std::size_t kInputCapacity = 16 * 1024 * 1024;  // bounded: write() fails when full
    /// Bytes accepted by write() and not yet sent on the channel.
    [[nodiscard]] std::size_t pendingInput() const;
    /// Drops input not yet given to the channel (returns the bytes dropped; they are wiped).
    std::size_t discardPendingInput();

    SshSession(SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
               std::shared_ptr<SshInteraction> interaction, SshSessionCallbacks callbacks);
    ~SshSession();
    SshSession(const SshSession&) = delete;
    SshSession& operator=(const SshSession&) = delete;

    void start();
    // Queues input for the remote side. Returns false when the session is not running or the bounded queue is full.
    [[nodiscard]] bool write(const char* data, std::size_t size);
    void resize(std::uint16_t columns, std::uint16_t rows);
    void setReadPaused(bool paused);
    // Asks the worker to close the channel and disconnect. Does not wait.
    void requestDisconnect();
    // Waits for the worker to finish (it always does promptly after requestDisconnect()).
    bool waitForFinished(std::chrono::milliseconds timeout);

    [[nodiscard]] SshState state() const noexcept { return m_state.load(); }
    [[nodiscard]] bool finished() const noexcept { return m_finished.load(); }
    [[nodiscard]] const SshSessionConfig& config() const noexcept { return m_config; }
    [[nodiscard]] std::uint64_t bytesReceived() const noexcept { return m_bytesIn.load(); }
    [[nodiscard]] std::uint64_t bytesSent() const noexcept { return m_bytesOut.load(); }

private:
    void run(std::stop_token stop);
    void setState(SshState next);
    [[nodiscard]] std::optional<SshError> terminalLoop(SshChannel& channel, SshConnection& connection, std::stop_token stop,
                                                       std::optional<int>& exitStatus);
    void notice(const std::string& text);

    const SshSessionConfig m_config;
    std::shared_ptr<st::security::HostKeyStore> m_hostKeys;
    std::shared_ptr<SshInteraction> m_interaction;
    SshSessionCallbacks m_callbacks;

    std::atomic<SshState> m_state{SshState::Disconnected};
    std::atomic<bool> m_finished{false};
    std::atomic<bool> m_readPaused{false};
    std::atomic<std::uint64_t> m_bytesIn{0};
    std::atomic<std::uint64_t> m_bytesOut{0};

    net::SocketWaiter m_waiter;
    std::stop_source m_stopSource;
    std::jthread m_thread;
    std::mutex m_doneMutex;
    std::condition_variable m_doneCv;

    mutable std::mutex m_inputMutex;
    std::string m_input;  // bounded by kInputCapacity; wiped after it is consumed
    std::atomic<std::size_t> m_taken{0};  // of it, what the worker has taken and the channel has not accepted yet
    std::atomic<std::uint32_t> m_pendingSize{0};
    std::atomic<bool> m_resizeDirty{false};
    std::atomic<bool> m_accepting{false};
    bool m_agentForwardingActive = false;  // worker thread only
};

}  // namespace st::ssh

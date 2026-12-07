#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <random>
#include <string>

#include "ssh/SshTypes.h"

namespace st::ssh {

/// What a connection does after it ends unexpectedly (per saved session; Quick Connect is always Off).
enum class ReconnectMode {
    Off,        // show the failure, nothing else (manual Reconnect still works)
    Ask,        // offer Reconnect now / Cancel; never retries on its own
    Automatic   // retry with exponential backoff and jitter, up to maxAttempts, with a visible countdown
};

[[nodiscard]] const char* toString(ReconnectMode mode) noexcept;
[[nodiscard]] std::optional<ReconnectMode> reconnectModeFromString(const std::string& text) noexcept;

struct ReconnectSettings {
    ReconnectMode mode = ReconnectMode::Off;
    int maxAttempts = 8;                              // attempts after one loss; a successful connection resets the count
    std::chrono::milliseconds initialDelay{1000};     // before the first attempt
    std::chrono::milliseconds maxDelay{60000};        // cap of the exponential growth
    double factor = 2.0;
    double jitter = 0.25;                             // each delay is scaled by a uniform factor in [1 - j, 1 + j]

    static constexpr int kMinAttempts = 1;
    static constexpr int kMaxAttempts = 100;
};

/// How a connection ended, as far as the reconnect policy cares.
enum class EndCause {
    RemoteExit,      // the remote program ended with an exit status (the user typed `exit`): never reconnect
    LocalRequest,    // the user closed or disconnected it: never reconnect
    UnexpectedEnd,   // the channel or connection closed without an exit status and without a local request
    Failure          // a classified error (see `error`)
};

struct ConnectionEnd {
    EndCause cause = EndCause::Failure;
    SshErrorKind error = SshErrorKind::None;
};

/// True for failures a later attempt can plausibly fix (network, server restarting, timeouts). False for everything that
/// needs the user: authentication, host keys (changed, revoked, rejected), cancelled prompts, configuration, key files.
[[nodiscard]] bool isRetryable(SshErrorKind kind) noexcept;

/// nullopt when the end may be retried; otherwise a short sentence saying why it is not.
[[nodiscard]] std::optional<std::string> whyNotRetried(const ConnectionEnd& end);

/// Delays of successive attempts: initialDelay * factor^(n-1), capped at maxDelay, times a jitter factor, so that many
/// sessions lost at the same moment do not reconnect in lockstep. Deterministic for a given seed (tests).
class ReconnectBackoff {
public:
    explicit ReconnectBackoff(ReconnectSettings settings, std::uint64_t seed = std::random_device{}());

    /// Delay before the next attempt and counts it; nullopt once maxAttempts attempts were handed out.
    [[nodiscard]] std::optional<std::chrono::milliseconds> next();
    /// The delay attempt `n` (1-based) would get without jitter.
    [[nodiscard]] std::chrono::milliseconds nominalDelay(int n) const noexcept;
    void reset() noexcept { m_attempts = 0; }
    [[nodiscard]] int attempts() const noexcept { return m_attempts; }
    [[nodiscard]] const ReconnectSettings& settings() const noexcept { return m_settings; }

private:
    ReconnectSettings m_settings;
    std::mt19937_64 m_rng;
    int m_attempts = 0;
};

}  // namespace st::ssh

#include "ssh/Reconnect.h"

#include <algorithm>
#include <cmath>

namespace st::ssh {

const char* toString(ReconnectMode mode) noexcept {
    switch (mode) {
        case ReconnectMode::Off: return "off";
        case ReconnectMode::Ask: return "ask";
        case ReconnectMode::Automatic: return "automatic";
    }
    return "off";
}

std::optional<ReconnectMode> reconnectModeFromString(const std::string& text) noexcept {
    if (text == "off") return ReconnectMode::Off;
    if (text == "ask") return ReconnectMode::Ask;
    if (text == "automatic") return ReconnectMode::Automatic;
    return std::nullopt;
}

bool isRetryable(SshErrorKind kind) noexcept {
    switch (kind) {
        case SshErrorKind::DnsFailure:
        case SshErrorKind::ConnectionRefused:
        case SshErrorKind::NetworkUnreachable:
        case SshErrorKind::ConnectTimeout:
        case SshErrorKind::HandshakeTimeout:
        case SshErrorKind::HandshakeFailed:  // e.g. a server that accepts TCP while still starting and then drops it
        case SshErrorKind::ChannelTimeout:
        case SshErrorKind::ConnectionReset:
        case SshErrorKind::ConnectionLost:
        case SshErrorKind::ServerDisconnected:
        case SshErrorKind::JumpHostFailed: return true;
        case SshErrorKind::None:
        case SshErrorKind::InvalidConfiguration:
        case SshErrorKind::AuthTimeout:
        case SshErrorKind::HostKeyRejected:
        case SshErrorKind::HostKeyChanged:
        case SshErrorKind::HostKeyRevoked:
        case SshErrorKind::AuthenticationFailed:
        case SshErrorKind::NoAuthMethods:
        case SshErrorKind::AuthCancelled:
        case SshErrorKind::KeyFileError:
        case SshErrorKind::ChannelOpenFailed:
        case SshErrorKind::PtyFailed:
        case SshErrorKind::ShellFailed:
        case SshErrorKind::Cancelled:
        case SshErrorKind::LocalBindFailed:
        case SshErrorKind::ForwardRejected:
        case SshErrorKind::ChannelRefused:
        case SshErrorKind::Internal: return false;
    }
    return false;
}

std::optional<std::string> whyNotRetried(const ConnectionEnd& end) {
    switch (end.cause) {
        case EndCause::RemoteExit: return "the remote session ended normally";
        case EndCause::LocalRequest: return "it was closed on request";
        case EndCause::UnexpectedEnd: return std::nullopt;
        case EndCause::Failure: break;
    }
    if (isRetryable(end.error)) {
        return std::nullopt;
    }
    switch (end.error) {
        case SshErrorKind::HostKeyChanged: return "the server's host key changed";
        case SshErrorKind::HostKeyRevoked: return "the server's host key is revoked";
        case SshErrorKind::HostKeyRejected: return "the host key was not accepted";
        case SshErrorKind::AuthenticationFailed:
        case SshErrorKind::NoAuthMethods:
        case SshErrorKind::AuthTimeout: return "authentication failed";
        case SshErrorKind::AuthCancelled:
        case SshErrorKind::Cancelled: return "it was cancelled";
        case SshErrorKind::KeyFileError: return "the key file cannot be used";
        case SshErrorKind::InvalidConfiguration: return "the configuration is invalid";
        default: return std::string("this failure needs attention (") + toString(end.error) + ")";
    }
}

ReconnectBackoff::ReconnectBackoff(ReconnectSettings settings, std::uint64_t seed) : m_settings(settings), m_rng(seed) {
    m_settings.maxAttempts = std::clamp(m_settings.maxAttempts, ReconnectSettings::kMinAttempts, ReconnectSettings::kMaxAttempts);
    m_settings.jitter = std::clamp(m_settings.jitter, 0.0, 0.9);
    m_settings.factor = std::max(1.0, m_settings.factor);
    m_settings.initialDelay = std::max(m_settings.initialDelay, std::chrono::milliseconds(0));
    m_settings.maxDelay = std::max(m_settings.maxDelay, m_settings.initialDelay);
}

std::chrono::milliseconds ReconnectBackoff::nominalDelay(int n) const noexcept {
    const double base = static_cast<double>(m_settings.initialDelay.count());
    const double grown = base * std::pow(m_settings.factor, std::max(0, n - 1));
    const double capped = std::min(grown, static_cast<double>(m_settings.maxDelay.count()));
    return std::chrono::milliseconds(static_cast<std::int64_t>(capped));
}

std::optional<std::chrono::milliseconds> ReconnectBackoff::next() {
    if (m_attempts >= m_settings.maxAttempts) {
        return std::nullopt;
    }
    ++m_attempts;
    const double nominal = static_cast<double>(nominalDelay(m_attempts).count());
    std::uniform_real_distribution<double> spread(1.0 - m_settings.jitter, 1.0 + m_settings.jitter);
    return std::chrono::milliseconds(static_cast<std::int64_t>(std::llround(nominal * spread(m_rng))));
}

}  // namespace st::ssh

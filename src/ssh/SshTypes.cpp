#include "ssh/SshTypes.h"

namespace st::ssh {

const char* toString(SshState state) noexcept {
    switch (state) {
        case SshState::Disconnected: return "Disconnected";
        case SshState::Connecting: return "Connecting";
        case SshState::TransportEstablished: return "TransportEstablished";
        case SshState::KeyExchange: return "KeyExchange";
        case SshState::HostKeyVerification: return "HostKeyVerification";
        case SshState::Authenticating: return "Authenticating";
        case SshState::Authenticated: return "Authenticated";
        case SshState::ChannelOpening: return "ChannelOpening";
        case SshState::Running: return "Running";
        case SshState::Closing: return "Closing";
    }
    return "?";
}

bool canTransition(SshState from, SshState to) noexcept {
    using S = SshState;
    if (to == S::Closing) {
        return from != S::Disconnected && from != S::Closing;
    }
    switch (from) {
        case S::Disconnected: return to == S::Connecting;
        case S::Connecting: return to == S::TransportEstablished;
        case S::TransportEstablished: return to == S::KeyExchange;
        case S::KeyExchange: return to == S::HostKeyVerification;
        case S::HostKeyVerification: return to == S::Authenticating;
        case S::Authenticating: return to == S::Authenticated;
        case S::Authenticated: return to == S::ChannelOpening;
        case S::ChannelOpening: return to == S::Running;
        case S::Running: return false;
        case S::Closing: return to == S::Disconnected;
    }
    return false;
}

const char* toString(SshErrorKind kind) noexcept {
    switch (kind) {
        case SshErrorKind::None: return "None";
        case SshErrorKind::InvalidConfiguration: return "InvalidConfiguration";
        case SshErrorKind::DnsFailure: return "DnsFailure";
        case SshErrorKind::ConnectionRefused: return "ConnectionRefused";
        case SshErrorKind::NetworkUnreachable: return "NetworkUnreachable";
        case SshErrorKind::ConnectTimeout: return "ConnectTimeout";
        case SshErrorKind::HandshakeTimeout: return "HandshakeTimeout";
        case SshErrorKind::AuthTimeout: return "AuthTimeout";
        case SshErrorKind::ChannelTimeout: return "ChannelTimeout";
        case SshErrorKind::HandshakeFailed: return "HandshakeFailed";
        case SshErrorKind::HostKeyRejected: return "HostKeyRejected";
        case SshErrorKind::HostKeyChanged: return "HostKeyChanged";
        case SshErrorKind::HostKeyRevoked: return "HostKeyRevoked";
        case SshErrorKind::AuthenticationFailed: return "AuthenticationFailed";
        case SshErrorKind::NoAuthMethods: return "NoAuthMethods";
        case SshErrorKind::AuthCancelled: return "AuthCancelled";
        case SshErrorKind::KeyFileError: return "KeyFileError";
        case SshErrorKind::ChannelOpenFailed: return "ChannelOpenFailed";
        case SshErrorKind::PtyFailed: return "PtyFailed";
        case SshErrorKind::ShellFailed: return "ShellFailed";
        case SshErrorKind::ConnectionReset: return "ConnectionReset";
        case SshErrorKind::ConnectionLost: return "ConnectionLost";
        case SshErrorKind::ServerDisconnected: return "ServerDisconnected";
        case SshErrorKind::Cancelled: return "Cancelled";
        case SshErrorKind::LocalBindFailed: return "LocalBindFailed";
        case SshErrorKind::ForwardRejected: return "ForwardRejected";
        case SshErrorKind::ChannelRefused: return "ChannelRefused";
        case SshErrorKind::JumpHostFailed: return "JumpHostFailed";
        case SshErrorKind::Internal: return "Internal";
    }
    return "?";
}

std::string SshError::describe() const {
    std::string out = message;
    if (!detail.empty()) {
        out += " (" + detail + ")";
    }
    return out;
}

}  // namespace st::ssh

#include "sftp/SftpTypes.h"

#include <algorithm>
#include <cctype>
#include <iterator>

namespace st::sftp {

const char* toString(SftpFileType type) noexcept {
    switch (type) {
        case SftpFileType::Regular: return "File";
        case SftpFileType::Directory: return "Directory";
        case SftpFileType::Symlink: return "Symbolic link";
        case SftpFileType::Other: return "Other";
        case SftpFileType::Unknown: return "Unknown";
    }
    return "?";
}

std::string SftpPermissions::symbolic() const {
    if (!known) {
        return "?????????";
    }
    std::string s(9, '-');
    const char* rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; ++i) {
        if ((mode >> (8 - i)) & 1u) {
            s[static_cast<std::size_t>(i)] = rwx[i];
        }
    }
    if (mode & 04000) s[2] = (s[2] == 'x') ? 's' : 'S';
    if (mode & 02000) s[5] = (s[5] == 'x') ? 's' : 'S';
    if (mode & 01000) s[8] = (s[8] == 'x') ? 't' : 'T';
    return s;
}

std::string SftpPermissions::octal() const {
    if (!known) {
        return {};
    }
    const std::uint32_t b = bits();
    std::string out;
    if (b > 0777) {
        out += static_cast<char>('0' + ((b >> 9) & 7));
    }
    out += static_cast<char>('0' + ((b >> 6) & 7));
    out += static_cast<char>('0' + ((b >> 3) & 7));
    out += static_cast<char>('0' + (b & 7));
    return out;
}

std::optional<std::uint32_t> SftpPermissions::parseOctal(std::string_view text) {
    if (text.empty() || text.size() > 5) {
        return std::nullopt;
    }
    std::uint32_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '7') {
            return std::nullopt;
        }
        value = value * 8 + static_cast<std::uint32_t>(c - '0');
    }
    return value <= 07777 ? std::optional<std::uint32_t>(value) : std::nullopt;
}

const char* toString(SftpErrorKind kind) noexcept {
    switch (kind) {
        case SftpErrorKind::None: return "None";
        case SftpErrorKind::PermissionDenied: return "PermissionDenied";
        case SftpErrorKind::NotFound: return "NotFound";
        case SftpErrorKind::AlreadyExists: return "AlreadyExists";
        case SftpErrorKind::NotADirectory: return "NotADirectory";
        case SftpErrorKind::DirectoryNotEmpty: return "DirectoryNotEmpty";
        case SftpErrorKind::InvalidPath: return "InvalidPath";
        case SftpErrorKind::Unsupported: return "Unsupported";
        case SftpErrorKind::RemoteIo: return "RemoteIo";
        case SftpErrorKind::LocalIo: return "LocalIo";
        case SftpErrorKind::DiskFull: return "DiskFull";
        case SftpErrorKind::ConnectionLost: return "ConnectionLost";
        case SftpErrorKind::NotConnected: return "NotConnected";
        case SftpErrorKind::AuthenticationFailed: return "AuthenticationFailed";
        case SftpErrorKind::HostKeyRejected: return "HostKeyRejected";
        case SftpErrorKind::HostKeyChanged: return "HostKeyChanged";
        case SftpErrorKind::Cancelled: return "Cancelled";
        case SftpErrorKind::QueueFull: return "QueueFull";
        case SftpErrorKind::ConnectFailed: return "ConnectFailed";
        case SftpErrorKind::Protocol: return "Protocol";
        case SftpErrorKind::Internal: return "Internal";
    }
    return "?";
}

const char* toString(SftpState state) noexcept {
    switch (state) {
        case SftpState::Created: return "Created";
        case SftpState::Connecting: return "Connecting";
        case SftpState::StartingSubsystem: return "StartingSubsystem";
        case SftpState::Ready: return "Ready";
        case SftpState::Busy: return "Busy";
        case SftpState::Cancelling: return "Cancelling";
        case SftpState::Closing: return "Closing";
        case SftpState::Closed: return "Closed";
        case SftpState::Failed: return "Failed";
    }
    return "?";
}

bool canTransition(SftpState from, SftpState to) noexcept {
    using S = SftpState;
    switch (from) {
        case S::Created: return to == S::Connecting || to == S::Closed;
        case S::Connecting: return to == S::StartingSubsystem || to == S::Closing || to == S::Failed;
        case S::StartingSubsystem: return to == S::Ready || to == S::Closing || to == S::Failed;
        case S::Ready: return to == S::Busy || to == S::Cancelling || to == S::Closing || to == S::Failed;
        case S::Busy: return to == S::Ready || to == S::Cancelling || to == S::Closing || to == S::Failed;
        case S::Cancelling: return to == S::Ready || to == S::Busy || to == S::Closing || to == S::Failed;
        case S::Closing: return to == S::Closed;
        case S::Failed: return to == S::Closed;
        case S::Closed: return false;
    }
    return false;
}

bool acceptsRequests(SftpState state) noexcept {
    return state == SftpState::Ready || state == SftpState::Busy || state == SftpState::Cancelling;
}

const char* toString(TransferState state) noexcept {
    switch (state) {
        case TransferState::Queued: return "Queued";
        case TransferState::Starting: return "Starting";
        case TransferState::Running: return "Running";
        case TransferState::Cancelling: return "Cancelling";
        case TransferState::Completed: return "Completed";
        case TransferState::Failed: return "Failed";
        case TransferState::Cancelled: return "Cancelled";
    }
    return "?";
}

bool isFinal(TransferState state) noexcept {
    return state == TransferState::Completed || state == TransferState::Failed || state == TransferState::Cancelled;
}

bool isSafeLocalFileName(std::string_view name) {
    if (!SftpPath::isValidName(name)) {
        return false;
    }
    for (unsigned char c : name) {
        if (c < 0x20 || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return false;
        }
    }
    if (name.back() == '.' || name.back() == ' ') {
        return false;
    }
    // Device names (Phase 11, measured on Windows 11 10.0.26300 and taken together with what older Windows versions
    // do): the part before the first dot, without trailing spaces ("CON .txt"), compared case-insensitively. Refused
    // everywhere, also where this Windows build would create a plain file, so a name is never a device on any system.
    std::string stem(name.substr(0, name.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return static_cast<char>(c < 0x80 ? std::toupper(c) : c); });
    static const char* const reserved[] = {
        "CON",  "PRN",  "AUX",  "NUL",  "CONIN$", "CONOUT$",
        "COM0", "COM1", "COM2", "COM3", "COM4",   "COM5",   "COM6", "COM7", "COM8", "COM9",
        "LPT0", "LPT1", "LPT2", "LPT3", "LPT4",   "LPT5",   "LPT6", "LPT7", "LPT8", "LPT9",
        // COM and LPT with a superscript digit (U+00B9, U+00B2, U+00B3 in UTF-8)
        "COM\xc2\xb9", "COM\xc2\xb2", "COM\xc2\xb3", "LPT\xc2\xb9", "LPT\xc2\xb2", "LPT\xc2\xb3"};
    return std::none_of(std::begin(reserved), std::end(reserved), [&](const char* r) { return stem == r; });
}

std::string numberedName(std::string_view name, int n) {
    const std::size_t dot = name.rfind('.');
    // A leading dot (".bashrc") is not an extension.
    if (dot == std::string_view::npos || dot == 0) {
        return std::string(name) + " (" + std::to_string(n) + ")";
    }
    return std::string(name.substr(0, dot)) + " (" + std::to_string(n) + ")" + std::string(name.substr(dot));
}

}  // namespace st::sftp

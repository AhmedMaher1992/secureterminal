#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sftp/SftpPath.h"
#include "ssh/SshTypes.h"

namespace st::sftp {

// --------------------------------------------------------------------------------------------- files

enum class SftpFileType { Regular, Directory, Symlink, Other, Unknown };
[[nodiscard]] const char* toString(SftpFileType type) noexcept;

/// POSIX mode bits as the server reports them (type bits excluded from `bits()`).
struct SftpPermissions {
    std::uint32_t mode = 0;
    bool known = false;

    [[nodiscard]] std::uint32_t bits() const noexcept { return mode & 07777; }
    /// "rwxr-xr-x" (with s/t for setuid/setgid/sticky); "?????????" when unknown.
    [[nodiscard]] std::string symbolic() const;
    /// "755" style, 3-4 octal digits; empty when unknown.
    [[nodiscard]] std::string octal() const;
    /// Parses "644", "0755", "4755". Nullopt for anything else (including values above 07777).
    [[nodiscard]] static std::optional<std::uint32_t> parseOctal(std::string_view text);
};

/// Metadata of one remote file system object, taken from the directory listing (no per-row stat).
struct SftpFileInfo {
    std::string name;  // UTF-8 as sent by the server
    SftpFileType type = SftpFileType::Unknown;
    std::uint64_t size = 0;
    bool hasSize = false;
    std::optional<std::int64_t> modified;  // seconds since the Unix epoch
    SftpPermissions permissions;
    std::string owner;  // names only when the server provides them (SFTP v4+/OpenSSH long names); else ids
    std::string group;
    std::optional<std::string> linkTarget;  // Symlink: the stored target (never followed automatically)
    bool linkTargetIsDirectory = false;     // Symlink: the target resolves to a directory (for navigation only)

    [[nodiscard]] bool isDirectory() const noexcept { return type == SftpFileType::Directory; }
    /// A symlink to a directory behaves like a directory for navigation, but is never recursed into by transfers.
    [[nodiscard]] bool isNavigable() const noexcept { return type == SftpFileType::Directory || (type == SftpFileType::Symlink && linkTargetIsDirectory); }
};
using SftpDirectoryEntry = SftpFileInfo;

// ---------------------------------------------------------------------------------------------- errors

enum class SftpErrorKind {
    None,
    PermissionDenied,
    NotFound,
    AlreadyExists,
    NotADirectory,
    DirectoryNotEmpty,
    InvalidPath,
    Unsupported,
    RemoteIo,
    LocalIo,
    DiskFull,
    ConnectionLost,   // the SSH connection ended while an operation was running
    NotConnected,     // the operation needs a Ready session
    AuthenticationFailed,
    HostKeyRejected,
    HostKeyChanged,
    Cancelled,
    QueueFull,
    ConnectFailed,    // any other failure to establish the SSH connection
    Protocol,
    Internal
};
[[nodiscard]] const char* toString(SftpErrorKind kind) noexcept;

/// `message` is a sentence for the user (may name the file); `detail` is for the log (library text, codes).
/// Neither ever contains credentials or file contents.
struct SftpError {
    SftpErrorKind kind = SftpErrorKind::None;
    std::string message;
    std::string detail;
    /// The SSH failure behind a connection error (None for SFTP-level errors); used by the reconnect policy.
    st::ssh::SshErrorKind sshKind = st::ssh::SshErrorKind::None;
    [[nodiscard]] explicit operator bool() const noexcept { return kind != SftpErrorKind::None; }
};

// ------------------------------------------------------------------------------------ session lifecycle

/// Created -> Connecting -> StartingSubsystem -> Ready <-> Busy; any live state can fall into Closing (on request) or
/// Failed (on error); Cancelling is the drain after "cancel everything"; Closing/Failed always end in Closed.
enum class SftpState { Created, Connecting, StartingSubsystem, Ready, Busy, Cancelling, Closing, Closed, Failed };
[[nodiscard]] const char* toString(SftpState state) noexcept;
[[nodiscard]] bool canTransition(SftpState from, SftpState to) noexcept;
/// True while requests can be submitted (Ready, Busy, Cancelling).
[[nodiscard]] bool acceptsRequests(SftpState state) noexcept;

// ----------------------------------------------------------------------------------------- transfers

using RequestId = std::uint64_t;
using TransferId = std::uint64_t;

enum class TransferDirection { Upload, Download };
enum class TransferState { Queued, Starting, Running, Cancelling, Completed, Failed, Cancelled };
[[nodiscard]] const char* toString(TransferState state) noexcept;
[[nodiscard]] bool isFinal(TransferState state) noexcept;

/// What to do when the destination already exists.
enum class ConflictPolicy {
    Overwrite,  // replace (the new data is written to a temporary name and swapped in on success)
    Skip,       // leave the existing file; the file counts as skipped, not failed
    Rename,     // keep both: "name (1).ext"
    Fail        // report AlreadyExists
};

/// Upload: `localPath` is the source (file or directory), `remotePath` the full destination path.
/// Download: `remotePath` is the source, `localPath` the full destination path. Directories are merged into an
/// existing destination directory (conflicts apply per file). Symlinks are never followed.
struct TransferRequest {
    TransferDirection direction = TransferDirection::Download;
    std::string localPath;  // UTF-8, native separators accepted
    SftpPath remotePath;
    bool isDirectory = false;
    ConflictPolicy conflict = ConflictPolicy::Fail;
};

struct TransferProgress {
    TransferId id = 0;
    TransferState state = TransferState::Queued;
    TransferDirection direction = TransferDirection::Download;
    std::string name;            // file or directory name shown to the user
    std::string currentFile;     // directory transfers: the file being copied (relative)
    std::uint64_t bytesDone = 0;
    std::uint64_t bytesTotal = 0;  // 0 = unknown
    std::uint32_t filesDone = 0;
    std::uint32_t filesSkipped = 0;  // conflicts (Skip) and symlinks/special files that are never transferred
    double bytesPerSecond = 0;
    std::chrono::milliseconds elapsed{0};
    SftpError error;             // Failed / Cancelled
    std::string keptPartial;     // non-empty when a partial file could not be removed (connection lost)
};

/// A remote name becomes a local file name only when Windows cannot read it as anything but one plain name. This is the
/// path-traversal guard for downloads: "..\\x", "C:", "a:b" (alternate stream), device names (CON, NUL, COM1...), control
/// characters, wildcard characters and a trailing dot/space are refused. Such entries are skipped, never altered.
[[nodiscard]] bool isSafeLocalFileName(std::string_view name);

/// "name (1).ext", "name (2).ext", ... Pure helper used by the Rename policy.
[[nodiscard]] std::string numberedName(std::string_view name, int n);

}  // namespace st::sftp

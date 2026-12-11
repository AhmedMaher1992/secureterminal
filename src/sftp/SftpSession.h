#pragma once

#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "sftp/SftpTypes.h"

struct sftp_session_struct;
struct sftp_file_struct;
struct sftp_dir_struct;
struct sftp_attributes_struct;

namespace st::ssh {
class SshConnection;
}

namespace st::sftp {

/// SFTP protocol state over one SSH channel (subsystem "sftp"): a thin, synchronous wrapper of libssh's sftp_* API that
/// translates errors into SftpError and attributes into SftpFileInfo.
///
/// Threading: libssh's SFTP layer needs a *blocking* session (a non-blocking one makes sftp_read fail with a fatal
/// "timeout while reading sftp packet"), so an SftpSession lives on a dedicated SSH connection that is switched to
/// blocking mode and used only by the single worker thread of its SftpService. Every method blocks until the server
/// answers; the service bounds that with chunked operations and by shutting the socket down on disconnect.
/// Never call it from the GUI thread.
class SftpSession {
public:
    /// An open remote file. Closed by the destructor if close() was not called.
    class File {
    public:
        ~File();
        File(const File&) = delete;
        File& operator=(const File&) = delete;
        /// >0 bytes read, 0 end of file, <0 error (see `error`).
        [[nodiscard]] long read(char* buffer, std::size_t capacity, SftpError& error);
        /// Writes everything or fails: returns the byte count (== size) or <0.
        [[nodiscard]] long write(const char* data, std::size_t size, SftpError& error);
        /// Moves the file position (resume).
        [[nodiscard]] bool seek(std::uint64_t offset);
        SftpError close();

    private:
        friend class SftpSession;
        File(SftpSession& owner, sftp_file_struct* handle, std::string path) : m_owner(&owner), m_handle(handle), m_path(std::move(path)) {}
        SftpSession* m_owner;
        sftp_file_struct* m_handle;
        std::string m_path;
    };

    /// A directory being listed. Entries arrive one at a time; "." and ".." are skipped.
    class Directory {
    public:
        ~Directory();
        Directory(const Directory&) = delete;
        Directory& operator=(const Directory&) = delete;
        /// nullopt with `error` empty: end of directory. nullopt with `error` set: failure.
        [[nodiscard]] std::optional<SftpFileInfo> next(SftpError& error);
        SftpError close();

    private:
        friend class SftpSession;
        Directory(SftpSession& owner, sftp_dir_struct* handle, SftpPath path) : m_owner(&owner), m_handle(handle), m_path(std::move(path)) {}
        SftpSession* m_owner;
        sftp_dir_struct* m_handle;
        SftpPath m_path;
    };

    /// Switches the authenticated connection to blocking mode, opens the sftp channel and negotiates the protocol.
    [[nodiscard]] static std::variant<std::unique_ptr<SftpSession>, SftpError> open(st::ssh::SshConnection& connection);
    ~SftpSession();
    SftpSession(const SftpSession&) = delete;
    SftpSession& operator=(const SftpSession&) = delete;

    [[nodiscard]] int protocolVersion() const;
    /// The server offers posix-rename@openssh.com, which libssh's sftp_rename() then uses: a rename onto an existing
    /// name replaces it atomically.
    [[nodiscard]] bool supportsAtomicRename() const;

    [[nodiscard]] std::variant<std::unique_ptr<Directory>, SftpError> openDirectory(const SftpPath& path);
    /// followLinks=false is lstat (describes a symlink itself).
    [[nodiscard]] std::variant<SftpFileInfo, SftpError> stat(const SftpPath& path, bool followLinks);
    [[nodiscard]] std::variant<std::unique_ptr<File>, SftpError> openRead(const SftpPath& path);
    /// exclusive: fail if it exists (used for temporary files, so we never clobber a stranger's file).
    [[nodiscard]] std::variant<std::unique_ptr<File>, SftpError> openWrite(const SftpPath& path, bool exclusive, std::uint32_t mode);
    /// Opens an existing file for writing without truncating it (resuming an upload).
    [[nodiscard]] std::variant<std::unique_ptr<File>, SftpError> openExisting(const SftpPath& path);
    /// Opens an existing file for appending (SSH_FXF_APPEND): writes go to the end, nothing is truncated or created.
    [[nodiscard]] std::variant<std::unique_ptr<File>, SftpError> openAppend(const SftpPath& path);

    [[nodiscard]] SftpError makeDirectory(const SftpPath& path, std::uint32_t mode);
    [[nodiscard]] SftpError removeFile(const SftpPath& path);
    [[nodiscard]] SftpError removeDirectory(const SftpPath& path);
    [[nodiscard]] SftpError rename(const SftpPath& from, const SftpPath& to);
    [[nodiscard]] SftpError setPermissions(const SftpPath& path, std::uint32_t mode);
    [[nodiscard]] std::variant<std::string, SftpError> readLink(const SftpPath& path);
    /// The server's absolute form of `path` ("." is the login directory, normally the home directory).
    [[nodiscard]] std::variant<SftpPath, SftpError> canonicalize(const std::string& path);

private:
    friend class File;
    friend class Directory;
    SftpSession(sftp_session_struct* sftp, st::ssh::SshConnection& connection) : m_sftp(sftp), m_connection(&connection) {}

    [[nodiscard]] SftpError lastError(const char* operation, const std::string& subject) const;
    [[nodiscard]] SftpFileInfo toInfo(const sftp_attributes_struct* attributes) const;

    sftp_session_struct* m_sftp;
    st::ssh::SshConnection* m_connection;
};

}  // namespace st::sftp

#include "sftp/SftpSession.h"

#include <algorithm>
#include <optional>

#include <libssh/libssh.h>
#include <libssh/sftp.h>

#include <fcntl.h>

#include <cstring>

#include "common/Logger.h"
#include "ssh/SshConnection.h"

namespace st::sftp {

namespace {

constexpr const char* kLog = "sftp";

constexpr std::uint32_t kAttrSize = 0x00000001;
constexpr std::uint32_t kAttrUidGid = 0x00000002;
constexpr std::uint32_t kAttrPermissions = 0x00000004;
constexpr std::uint32_t kAttrAcModTime = 0x00000008;
constexpr std::uint32_t kTypeMask = 0170000;

std::string q(const std::string& s) { return "\"" + s + "\""; }

// "drwxr-xr-x 2 owner group 4096 Jan  1 12:00 name": owner and group are the 3rd and 4th fields on OpenSSH servers.
bool allDigits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Owner and group from an "ls -l" style long name: permissions, links, owner, group, size, date... The format is not
// standardised, so it is used only when it has that exact shape (Phase 12: a server whose long name had no group
// column made the size show as the group, "0:48211004"); `size` is the size attribute when the server sent one.
void ownerFromLongName(const char* longname, std::optional<std::uint64_t> size, std::string& owner, std::string& group) {
    if (longname == nullptr) {
        return;
    }
    std::string fields[5];
    const char* p = longname;
    for (int i = 0; i < 5; ++i) {
        while (*p == ' ') ++p;
        const char* start = p;
        while (*p != '\0' && *p != ' ') ++p;
        if (p == start) {
            return;
        }
        fields[i].assign(start, p);
    }
    if (fields[0].size() < 10 || !allDigits(fields[1]) || !allDigits(fields[4])) return;
    if (size && fields[4] != std::to_string(*size)) return;
    owner = fields[2];
    group = fields[3];
}

}  // namespace

// ------------------------------------------------------------------------------------------------ open

std::variant<std::unique_ptr<SftpSession>, SftpError> SftpSession::open(st::ssh::SshConnection& connection) {
    ssh_session session = connection.handle();
    if (session == nullptr || !connection.isConnected()) {
        return SftpError{SftpErrorKind::NotConnected, "The SSH connection is not established.", {}};
    }
    ssh_set_blocking(session, 1);  // libssh's SFTP layer cannot work on a non-blocking session
    sftp_session sftp = sftp_new(session);
    if (sftp == nullptr) {
        const char* text = ssh_get_error(session);
        return SftpError{SftpErrorKind::Unsupported, "The server did not open an SFTP channel (is the SFTP subsystem enabled?).",
                         text != nullptr ? text : ""};
    }
    if (sftp_init(sftp) != SSH_OK) {
        const int fx = sftp_get_error(sftp);
        const char* text = ssh_get_error(session);
        sftp_free(sftp);
        return SftpError{SftpErrorKind::Unsupported, "The server did not accept the SFTP protocol handshake.",
                         "fx=" + std::to_string(fx) + " " + (text != nullptr ? text : "")};
    }
    ST_INFO(kLog, "SFTP subsystem ready (protocol version {})", sftp_server_version(sftp));
    return std::unique_ptr<SftpSession>(new SftpSession(sftp, connection));
}

SftpSession::~SftpSession() {
    if (m_sftp != nullptr) {
        sftp_free(m_sftp);
    }
}

int SftpSession::protocolVersion() const { return sftp_server_version(m_sftp); }
bool SftpSession::supportsAtomicRename() const { return sftp_extension_supported(m_sftp, "posix-rename@openssh.com", "1") != 0; }

// ----------------------------------------------------------------------------------------------- errors

SftpError SftpSession::lastError(const char* operation, const std::string& subject) const {
    ssh_session session = m_connection->handle();
    const int fx = sftp_get_error(m_sftp);
    const char* libText = session != nullptr ? ssh_get_error(session) : "";
    const int sshCode = session != nullptr ? ssh_get_error_code(session) : SSH_FATAL;
    SftpError e;
    e.detail = std::string(operation) + ": fx=" + std::to_string(fx) + " ssh=" + std::to_string(sshCode) + " " + (libText != nullptr ? libText : "");
    // SSH_FATAL alone is not proof: libssh also uses it for status codes it does not know. A dead transport is one that\r
    // libssh itself no longer considers connected.
    const bool transportGone = session == nullptr || !ssh_is_connected(session);
    if (fx == SSH_FX_CONNECTION_LOST || fx == SSH_FX_NO_CONNECTION || (transportGone && fx != SSH_FX_NO_SUCH_FILE && fx != SSH_FX_PERMISSION_DENIED)) {
        e.kind = SftpErrorKind::ConnectionLost;
        e.message = "The connection to the server was lost.";
        return e;
    }
    switch (fx) {
        case SSH_FX_PERMISSION_DENIED:
        case SSH_FX_WRITE_PROTECT:
            e.kind = SftpErrorKind::PermissionDenied;
            e.message = "Permission denied: " + q(subject);
            break;
        case SSH_FX_NO_SUCH_FILE:
        case SSH_FX_NO_SUCH_PATH:
            e.kind = SftpErrorKind::NotFound;
            e.message = "No such file or directory: " + q(subject);
            break;
        case SSH_FX_FILE_ALREADY_EXISTS:
            e.kind = SftpErrorKind::AlreadyExists;
            e.message = "Already exists: " + q(subject);
            break;
        case SSH_FX_OP_UNSUPPORTED:
            e.kind = SftpErrorKind::Unsupported;
            e.message = "The server does not support this operation.";
            break;
        case SSH_FX_BAD_MESSAGE:
        case SSH_FX_INVALID_HANDLE:
            e.kind = SftpErrorKind::Protocol;
            e.message = "The server sent an unexpected SFTP response.";
            break;
        default:
            e.kind = SftpErrorKind::RemoteIo;
            e.message = std::string("The server could not complete the operation on ") + q(subject) + ".";
            break;
    }
    return e;
}

// ------------------------------------------------------------------------------------------- attributes

SftpFileInfo SftpSession::toInfo(const sftp_attributes_struct* a) const {
    SftpFileInfo info;
    if (a->name != nullptr) {
        info.name = a->name;
    }
    if (a->flags & kAttrPermissions) {
        info.permissions.mode = a->permissions;
        info.permissions.known = true;
        switch (a->permissions & kTypeMask) {
            case 0040000: info.type = SftpFileType::Directory; break;
            case 0100000: info.type = SftpFileType::Regular; break;
            case 0120000: info.type = SftpFileType::Symlink; break;
            default: info.type = SftpFileType::Other; break;
        }
    } else {
        switch (a->type) {
            case SSH_FILEXFER_TYPE_REGULAR: info.type = SftpFileType::Regular; break;
            case SSH_FILEXFER_TYPE_DIRECTORY: info.type = SftpFileType::Directory; break;
            case SSH_FILEXFER_TYPE_SYMLINK: info.type = SftpFileType::Symlink; break;
            case SSH_FILEXFER_TYPE_SPECIAL: info.type = SftpFileType::Other; break;
            default: info.type = SftpFileType::Unknown; break;
        }
    }
    if (a->flags & kAttrSize) {
        info.size = a->size;
        info.hasSize = true;
    }
    if (a->flags & kAttrAcModTime) {
        info.modified = static_cast<std::int64_t>(a->mtime64 != 0 ? a->mtime64 : a->mtime);
    }
    if (a->owner != nullptr) {
        info.owner = a->owner;
    }
    if (a->group != nullptr) {
        info.group = a->group;
    }
    if (info.owner.empty()) {
        ownerFromLongName(a->longname, info.hasSize ? std::optional<std::uint64_t>(info.size) : std::nullopt, info.owner, info.group);
    }
    if (info.owner.empty() && (a->flags & kAttrUidGid) != 0) {
        info.owner = std::to_string(a->uid);
        info.group = std::to_string(a->gid);
    }
    return info;
}

// --------------------------------------------------------------------------------------------- queries

std::variant<std::unique_ptr<SftpSession::Directory>, SftpError> SftpSession::openDirectory(const SftpPath& path) {
    sftp_dir dir = sftp_opendir(m_sftp, path.str().c_str());
    if (dir == nullptr) {
        return lastError("opendir", path.str());
    }
    return std::unique_ptr<Directory>(new Directory(*this, dir, path));
}

std::variant<SftpFileInfo, SftpError> SftpSession::stat(const SftpPath& path, bool followLinks) {
    sftp_attributes a = followLinks ? sftp_stat(m_sftp, path.str().c_str()) : sftp_lstat(m_sftp, path.str().c_str());
    if (a == nullptr) {
        return lastError(followLinks ? "stat" : "lstat", path.str());
    }
    SftpFileInfo info = toInfo(a);
    sftp_attributes_free(a);
    if (info.name.empty()) {
        info.name = std::string(path.name());
    }
    return info;
}

std::variant<std::string, SftpError> SftpSession::readLink(const SftpPath& path) {
    char* target = sftp_readlink(m_sftp, path.str().c_str());
    if (target == nullptr) {
        return lastError("readlink", path.str());
    }
    std::string out(target);
    ssh_string_free_char(target);
    return out;
}

std::variant<SftpPath, SftpError> SftpSession::canonicalize(const std::string& path) {
    char* real = sftp_canonicalize_path(m_sftp, path.c_str());
    if (real == nullptr) {
        return lastError("realpath", path);
    }
    std::string text(real);
    ssh_string_free_char(real);
    if (auto parsed = SftpPath::parse(text)) {
        return *parsed;
    }
    return SftpError{SftpErrorKind::Protocol, "The server returned an invalid path.", {}};
}

// ------------------------------------------------------------------------------------------- mutations

std::variant<std::unique_ptr<SftpSession::File>, SftpError> SftpSession::openRead(const SftpPath& path) {
    sftp_file f = sftp_open(m_sftp, path.str().c_str(), O_RDONLY, 0);
    if (f == nullptr) {
        return lastError("open(read)", path.str());
    }
    return std::unique_ptr<File>(new File(*this, f, path.str()));
}

std::variant<std::unique_ptr<SftpSession::File>, SftpError> SftpSession::openWrite(const SftpPath& path, bool exclusive, std::uint32_t mode) {
    int flags = O_WRONLY | O_CREAT;
    flags |= exclusive ? O_EXCL : O_TRUNC;
    sftp_file f = sftp_open(m_sftp, path.str().c_str(), flags, static_cast<mode_t>(mode));
    if (f == nullptr) {
        return lastError("open(write)", path.str());
    }
    return std::unique_ptr<File>(new File(*this, f, path.str()));
}

std::variant<std::unique_ptr<SftpSession::File>, SftpError> SftpSession::openExisting(const SftpPath& path) {
    sftp_file f = sftp_open(m_sftp, path.str().c_str(), O_WRONLY, 0);
    if (f == nullptr) {
        return lastError("open(resume)", path.str());
    }
    return std::unique_ptr<File>(new File(*this, f, path.str()));
}

std::variant<std::unique_ptr<SftpSession::File>, SftpError> SftpSession::openAppend(const SftpPath& path) {
    sftp_file f = sftp_open(m_sftp, path.str().c_str(), O_WRONLY | O_APPEND, 0);
    if (f == nullptr) {
        return lastError("open(append)", path.str());
    }
    return std::unique_ptr<File>(new File(*this, f, path.str()));
}

bool SftpSession::File::seek(std::uint64_t offset) { return sftp_seek64(m_handle, offset) == 0; }

SftpError SftpSession::makeDirectory(const SftpPath& path, std::uint32_t mode) {
    if (sftp_mkdir(m_sftp, path.str().c_str(), static_cast<mode_t>(mode)) != SSH_OK) {
        SftpError e = lastError("mkdir", path.str());
        if (e.kind == SftpErrorKind::RemoteIo) {
            // OpenSSH answers a plain "failure" when the name is taken.
            e.message = "Could not create the directory " + q(path.str()) + " (it may already exist).";
        }
        return e;
    }
    return {};
}

SftpError SftpSession::removeFile(const SftpPath& path) {
    return sftp_unlink(m_sftp, path.str().c_str()) == SSH_OK ? SftpError{} : lastError("unlink", path.str());
}

SftpError SftpSession::removeDirectory(const SftpPath& path) {
    if (sftp_rmdir(m_sftp, path.str().c_str()) != SSH_OK) {
        SftpError e = lastError("rmdir", path.str());
        if (e.kind == SftpErrorKind::RemoteIo) {
            e.kind = SftpErrorKind::DirectoryNotEmpty;
            e.message = "Could not remove the directory " + q(path.str()) + " (it may not be empty).";
        }
        return e;
    }
    return {};
}

SftpError SftpSession::rename(const SftpPath& from, const SftpPath& to) {
    if (sftp_rename(m_sftp, from.str().c_str(), to.str().c_str()) != SSH_OK) {
        SftpError e = lastError("rename", from.str());
        if (e.kind == SftpErrorKind::RemoteIo) {
            e.message = "Could not rename " + q(from.str()) + " (the target may already exist).";
        }
        return e;
    }
    return {};
}

SftpError SftpSession::setPermissions(const SftpPath& path, std::uint32_t mode) {
    return sftp_chmod(m_sftp, path.str().c_str(), static_cast<mode_t>(mode)) == SSH_OK ? SftpError{} : lastError("chmod", path.str());
}

// ------------------------------------------------------------------------------------------------ File

SftpSession::File::~File() {
    if (m_handle != nullptr) {
        sftp_close(m_handle);
    }
}

long SftpSession::File::read(char* buffer, std::size_t capacity, SftpError& error) {
    const ssize_t n = sftp_read(m_handle, buffer, capacity);
    if (n < 0) {
        error = m_owner->lastError("read", m_path);
        if (error.kind == SftpErrorKind::RemoteIo) {
            error.message = "The server reported a read error on " + q(m_path) + ".";
        }
        return -1;
    }
    return static_cast<long>(n);
}

long SftpSession::File::write(const char* data, std::size_t size, SftpError& error) {
    std::size_t done = 0;
    while (done < size) {
        const ssize_t n = sftp_write(m_handle, data + done, size - done);
        if (n <= 0) {
            error = m_owner->lastError("write", m_path);
            if (error.kind == SftpErrorKind::RemoteIo) {
                error.kind = SftpErrorKind::RemoteIo;
                error.message = "The server reported a write error on " + q(m_path) + " (disk full or quota exceeded?).";
            }
            return -1;
        }
        done += static_cast<std::size_t>(n);
    }
    return static_cast<long>(done);
}

SftpError SftpSession::File::close() {
    if (m_handle == nullptr) {
        return {};
    }
    const int rc = sftp_close(m_handle);
    m_handle = nullptr;  // libssh frees the handle whatever the result
    return rc == SSH_OK ? SftpError{} : m_owner->lastError("close", m_path);
}

// ------------------------------------------------------------------------------------------- Directory

SftpSession::Directory::~Directory() {
    if (m_handle != nullptr) {
        sftp_closedir(m_handle);
    }
}

std::optional<SftpFileInfo> SftpSession::Directory::next(SftpError& error) {
    error = {};
    while (true) {
        sftp_attributes a = sftp_readdir(m_owner->m_sftp, m_handle);
        if (a == nullptr) {
            if (!sftp_dir_eof(m_handle)) {
                error = m_owner->lastError("readdir", m_path.str());
            }
            return std::nullopt;
        }
        SftpFileInfo info = m_owner->toInfo(a);
        sftp_attributes_free(a);
        if (info.name == "." || info.name == "..") {
            continue;
        }
        if (info.type == SftpFileType::Symlink) {
            // The only per-entry round trips: a link's stored target and whether it points at a directory.
            if (auto child = m_path.child(info.name)) {
                if (auto target = m_owner->readLink(*child); std::holds_alternative<std::string>(target)) {
                    info.linkTarget = std::get<std::string>(target);
                }
                if (auto resolved = m_owner->stat(*child, true); std::holds_alternative<SftpFileInfo>(resolved)) {
                    info.linkTargetIsDirectory = std::get<SftpFileInfo>(resolved).type == SftpFileType::Directory;
                }
            }
        }
        return info;
    }
}

SftpError SftpSession::Directory::close() {
    if (m_handle == nullptr) {
        return {};
    }
    const int rc = sftp_closedir(m_handle);
    m_handle = nullptr;
    return rc == SSH_OK ? SftpError{} : m_owner->lastError("closedir", m_path.str());
}

}  // namespace st::sftp

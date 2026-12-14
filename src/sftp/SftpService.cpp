#include <winsock2.h>

#include "sftp/SftpService.h"

#include <libssh/libssh.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <unordered_map>

#include "common/Logger.h"
#include "sftp/SftpSession.h"
#include "ssh/AuthorizedKeys.h"
#include "ssh/SshConnection.h"
#include "ssh/SshHandshake.h"

namespace st::sftp {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr const char* kLog = "sftp";
constexpr int kMaxDepth = 32;           // directory transfers
constexpr int kMaxRemoveDepth = 64;
constexpr std::size_t kMaxPrescanEntries = 1'000'000;

fs::path toLocal(const std::string& utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string toUtf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// '/'-separated UTF-8 form of a relative path (the key of a directory transfer's completed files).
std::string genericUtf8(const fs::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

std::string randomHex() {
    thread_local std::mt19937_64 rng{std::random_device{}()};
    static constexpr char digits[] = "0123456789abcdef";
    std::uint64_t v = rng();
    std::string s(8, '0');
    for (char& c : s) {
        c = digits[v & 15];
        v >>= 4;
    }
    return s;
}

// True when the server has closed (or reset) the TCP connection. Non-consuming: data waiting for libssh is left alone.
bool peerClosed(const st::ssh::SshConnection& connection) {
    const SOCKET fd = static_cast<SOCKET>(ssh_get_fd(connection.handle()));
    if (fd == INVALID_SOCKET) {
        return true;
    }
    WSAPOLLFD pfd{fd, POLLRDNORM, 0};
    if (WSAPoll(&pfd, 1, 0) <= 0) {
        return false;
    }
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        return true;
    }
    char byte;
    const int n = ::recv(fd, &byte, 1, MSG_PEEK);
    return n == 0 || (n == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK);
}

SftpError localError(SftpErrorKind kind, std::string message, std::string detail = {}) {
    return SftpError{kind, std::move(message), std::move(detail)};
}

SftpError mapSshError(const st::ssh::SshError& e) {
    using K = st::ssh::SshErrorKind;
    SftpError out;
    out.message = e.message;
    out.detail = e.detail.empty() ? std::string(st::ssh::toString(e.kind)) : e.detail;
    out.sshKind = e.kind;
    switch (e.kind) {
        case K::HostKeyRejected: out.kind = SftpErrorKind::HostKeyRejected; break;
        case K::HostKeyChanged:
        case K::HostKeyRevoked: out.kind = SftpErrorKind::HostKeyChanged; break;
        case K::AuthenticationFailed:
        case K::NoAuthMethods:
        case K::AuthCancelled:
        case K::KeyFileError: out.kind = SftpErrorKind::AuthenticationFailed; break;
        case K::ConnectionReset:
        case K::ConnectionLost:
        case K::ServerDisconnected: out.kind = SftpErrorKind::ConnectionLost; break;
        case K::Cancelled: out.kind = SftpErrorKind::Cancelled; break;
        default: out.kind = SftpErrorKind::ConnectFailed; break;
    }
    return out;
}

}  // namespace

// ================================================================================== transfer job

/// Execution state of one transfer. One chunk (or one small metadata operation) per step() so the worker can interleave
/// transfers and requests. Only the worker thread touches it.
class SftpService::Job {
public:
    enum class Result { More, Done, Failed };

    Job(TransferId id, TransferRequest request, std::size_t chunk, LocalFiles& localFiles)
        : m_id(id), m_req(std::move(request)), m_localFiles(localFiles), m_buffer(chunk), m_started(Clock::now()), m_sample(m_started), m_lastEmit(m_started) {}

    [[nodiscard]] TransferId id() const noexcept { return m_id; }
    [[nodiscard]] bool started() const noexcept { return m_began; }
    [[nodiscard]] const SftpError& error() const noexcept { return m_error; }
    [[nodiscard]] const std::string& keptPartial() const noexcept { return m_kept; }
    [[nodiscard]] const std::optional<ResumeInfo>& resumeInfo() const noexcept { return m_resume; }
    [[nodiscard]] std::uint64_t resumedFrom() const noexcept { return m_resumedFrom; }
    [[nodiscard]] bool restarted() const noexcept { return m_restarted; }
    [[nodiscard]] std::uint64_t done() const noexcept { return m_done; }
    [[nodiscard]] std::uint64_t total() const noexcept { return m_total; }
    [[nodiscard]] std::uint32_t files() const noexcept { return m_files; }
    [[nodiscard]] std::uint32_t skipped() const noexcept { return m_skipped; }
    [[nodiscard]] std::uint32_t permissionsLost() const noexcept { return m_permissionsLost; }
    [[nodiscard]] const std::string& current() const noexcept { return m_current; }
    [[nodiscard]] double rate() const noexcept { return m_rate; }
    [[nodiscard]] std::chrono::milliseconds elapsed() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - m_started);
    }

    /// True (and resets the timer) when a progress notification is due.
    bool progressDue(std::chrono::milliseconds interval) {
        const auto now = Clock::now();
        if (now - m_lastEmit < interval) {
            return false;
        }
        m_lastEmit = now;
        const double dt = std::chrono::duration<double>(now - m_sample).count();
        if (dt >= 0.2) {
            const double instant = static_cast<double>(m_done - m_sampleBytes) / dt;
            m_rate = m_rate == 0 ? instant : 0.5 * m_rate + 0.5 * instant;
            m_sample = now;
            m_sampleBytes = m_done;
        }
        return true;
    }

    Result step(SftpSession& s, std::uint64_t& bytesCounter) {
        if (!m_began) {
            m_began = true;
            return begin(s);
        }
        if (m_copy) {
            return stepCopy(s, bytesCounter);
        }
        return m_req.isDirectory ? walk(s) : Result::Done;
    }

    /// Releases partial results after a failure, cancellation or shutdown. `connectionAlive` tells whether remote
    /// clean-up can be attempted; otherwise the leftover remote temporary is reported in keptPartial().
    void abort(SftpSession* s, bool connectionAlive) {
        // A directory transfer interrupted by a lost connection remembers what it finished and keeps the partial of the
        // file in progress, so a retry continues where it stopped (Phase 10).
        const bool keepTree = !connectionAlive && m_req.isDirectory && m_treeReady;
        if (!m_copy) {
            // Nothing in progress: carry a partial not reached yet forward. abort() runs twice after a failed copy
            // (failCopy, then the service), so a record made by the first call is kept.
            if (keepTree && !m_resume) {
                m_resume = directoryResume(m_pending);
            }
            return;
        }
        Copy& c = *m_copy;
        // A single file interrupted by a lost connection keeps its partial so a retry can continue it (Phase 9).
        const bool keepForResume = !connectionAlive && ((!m_req.isDirectory && m_haveSource) || (keepTree && c.sourceKnown));
        if (keepTree && !keepForResume) {
            m_resume = directoryResume(std::nullopt);
        }
        if (keepTree && m_pending) {
            m_kept = m_pending->partialPath;  // a partial of an earlier attempt that this attempt never reached
        }
        if (m_req.direction == TransferDirection::Download) {
            c.out.close();
            if (keepForResume) {
                const ResumeInfo file{toUtf8(c.localTemp), toUtf8(c.localFinal), c.sourcePath, c.sourceSize, c.sourceMtime, c.copied};
                m_resume = keepTree ? directoryResume(file) : file;
            } else {
                std::error_code ec;
                fs::remove(c.localTemp, ec);
                if (ec) {
                    m_kept = toUtf8(c.localTemp);
                }
            }
        } else {
            c.remote.reset();  // closes the handle
            bool removed = false;
            if (s != nullptr && connectionAlive) {
                removed = !s->removeFile(c.remoteTemp);
            }
            if (keepForResume) {
                const ResumeInfo file{c.remoteTemp.str(), c.remoteFinal.str(), c.sourcePath, c.sourceSize, c.sourceMtime, c.copied};
                m_resume = keepTree ? directoryResume(file) : file;
            } else if (!removed) {
                m_kept = c.remoteTemp.str();
            }
        }
        m_copy.reset();
    }

private:
    struct Copy {
        bool replace = false;
        std::ifstream in;
        std::ofstream out;
        std::unique_ptr<SftpSession::File> remote;
        fs::path localFinal, localTemp;
        SftpPath remoteFinal, remoteTemp;
        std::uint64_t expected = 0;
        std::uint64_t copied = 0;
        std::optional<std::int64_t> remoteModified;
        // The source as it was when the copy began (what a resume verifies against).
        std::string sourcePath;
        std::uint64_t sourceSize = 0;
        std::optional<std::int64_t> sourceMtime;
        bool sourceKnown = false;
    };
    struct DownFrame {
        std::unique_ptr<SftpSession::Directory> dir;
        SftpPath remote;
        fs::path local;
        int depth = 0;
    };
    enum class Began { Copying, Skipped, Error };

    Result fail(SftpError e) {
        m_error = std::move(e);
        return Result::Failed;
    }

    Result begin(SftpSession& s) {
        const bool upload = m_req.direction == TransferDirection::Upload;
        if (!m_req.isDirectory) {
            Began b = Began::Error;
            if (m_req.resume) {
                const ResumeInfo r = *m_req.resume;
                b = upload ? resumeUpload(s, r, toLocal(m_req.localPath)) : resumeDownload(s, r, m_req.remotePath);
            } else {
                b = upload ? beginUpload(s, toLocal(m_req.localPath), m_req.remotePath, m_req.conflict)
                           : beginDownload(s, m_req.remotePath, toLocal(m_req.localPath), m_req.conflict);
            }
            if (b == Began::Error) {
                return Result::Failed;
            }
            return b == Began::Skipped ? Result::Done : Result::More;
        }
        m_conflict = m_req.conflict;
        if (m_req.resume && m_req.resume->directory) {
            m_permissionsLost = m_req.resume->permissionsLost;
            const ResumeInfo& r = *m_req.resume;
            m_resumedTree = true;
            m_conflict = r.conflict;
            for (const CompletedFile& f : r.completed) recordCompleted(f.relative, f.target, f.size);
            if (!r.fileRelative.empty() && !r.partialPath.empty()) m_pending = r;
        }
        return upload ? beginUploadTree(s) : beginDownloadTree(s);
    }

    // ------------------------------------------------------------------------------- single file copies

    // Remote existence probe for the conflict policy. Returns nullopt-error when the name is free.
    std::optional<SftpError> remoteExists(SftpSession& s, const SftpPath& path, bool& exists, bool& isDir) {
        exists = false;
        isDir = false;
        auto r = s.stat(path, false);
        if (std::holds_alternative<SftpFileInfo>(r)) {
            exists = true;
            isDir = std::get<SftpFileInfo>(r).type == SftpFileType::Directory;
            return std::nullopt;
        }
        const SftpError& e = std::get<SftpError>(r);
        if (e.kind == SftpErrorKind::NotFound) {
            return std::nullopt;
        }
        return e;
    }

    Began beginUpload(SftpSession& s, const fs::path& local, SftpPath remote, ConflictPolicy policy) {
        std::error_code ec;
        const auto size = fs::file_size(local, ec);
        if (ec) {
            fail(localError(SftpErrorKind::LocalIo, "Cannot read the local file \"" + toUtf8(local.filename()) + "\".", ec.message()));
            return Began::Error;
        }
        if (!m_req.isDirectory) {
            m_haveSource = true;
            m_srcSize = size;
            m_srcMtime = localModified(local);
        }
        auto copy = std::make_unique<Copy>();
        copy->in.open(local, std::ios::binary);
        if (!copy->in) {
            fail(localError(SftpErrorKind::LocalIo, "Cannot open the local file \"" + toUtf8(local.filename()) + "\" for reading."));
            return Began::Error;
        }
        bool exists = false, isDir = false;
        if (auto e = remoteExists(s, remote, exists, isDir)) {
            fail(*e);
            return Began::Error;
        }
        if (exists) {
            if (isDir) {
                fail(localError(SftpErrorKind::AlreadyExists, "A directory named \"" + std::string(remote.name()) + "\" already exists on the server."));
                return Began::Error;
            }
            switch (policy) {
                case ConflictPolicy::Skip: ++m_skipped; return Began::Skipped;
                case ConflictPolicy::Fail:
                    fail(localError(SftpErrorKind::AlreadyExists, "\"" + std::string(remote.name()) + "\" already exists on the server."));
                    return Began::Error;
                case ConflictPolicy::Overwrite: copy->replace = true; break;
                case ConflictPolicy::Rename: {
                    bool found = false;
                    for (int n = 1; n < 1000 && !found; ++n) {
                        auto candidate = remote.parent().child(numberedName(remote.name(), n));
                        if (!candidate) {
                            break;
                        }
                        bool e2 = false, d2 = false;
                        if (auto err = remoteExists(s, *candidate, e2, d2)) {
                            fail(*err);
                            return Began::Error;
                        }
                        if (!e2) {
                            remote = *candidate;
                            found = true;
                        }
                    }
                    if (!found) {
                        fail(localError(SftpErrorKind::AlreadyExists, "No free name was found for \"" + std::string(remote.name()) + "\"."));
                        return Began::Error;
                    }
                    break;
                }
            }
        }
        const auto temp = remote.parent().child("." + std::string(remote.name()) + "." + randomHex() + ".stpart");
        if (!temp) {
            fail(localError(SftpErrorKind::InvalidPath, "The remote file name is too long."));
            return Began::Error;
        }
        // Phase 13: a temporary that will replace an existing file starts user-only (0600, further narrowed by the
        // server's umask) and gets the old file's bits just before the rename (finishUpload), so the new content is
        // never readable by an account that could not read the old file: not during the upload and not in a temporary
        // a cut connection leaves behind. A new file keeps the usual 0644 (umask applies).
        auto opened = s.openWrite(*temp, true, copy->replace ? 0600 : 0644);
        if (std::holds_alternative<SftpError>(opened)) {
            fail(std::get<SftpError>(opened));
            return Began::Error;
        }
        copy->remote = std::move(std::get<std::unique_ptr<SftpSession::File>>(opened));
        copy->remoteFinal = remote;
        copy->remoteTemp = *temp;
        copy->localFinal = local;
        copy->expected = size;
        copy->sourcePath = toUtf8(local);
        copy->sourceSize = size;
        copy->sourceMtime = localModified(local);
        copy->sourceKnown = true;
        m_current = toUtf8(local.filename());
        if (!m_req.isDirectory) {
            m_total = size;
        }
        m_copy = std::move(copy);
        return Began::Copying;
    }

    Began beginDownload(SftpSession& s, const SftpPath& remote, fs::path local, ConflictPolicy policy) {
        auto info = s.stat(remote, true);
        if (std::holds_alternative<SftpError>(info)) {
            fail(std::get<SftpError>(info));
            return Began::Error;
        }
        const SftpFileInfo& meta = std::get<SftpFileInfo>(info);
        if (meta.type == SftpFileType::Directory) {
            fail(localError(SftpErrorKind::InvalidPath, "\"" + std::string(remote.name()) + "\" is a directory."));
            return Began::Error;
        }
        auto copy = std::make_unique<Copy>();
        std::error_code ec;
        if (fs::exists(local, ec)) {
            if (fs::is_directory(local, ec)) {
                fail(localError(SftpErrorKind::AlreadyExists, "A folder named \"" + toUtf8(local.filename()) + "\" already exists here."));
                return Began::Error;
            }
            switch (policy) {
                case ConflictPolicy::Skip: ++m_skipped; return Began::Skipped;
                case ConflictPolicy::Fail:
                    fail(localError(SftpErrorKind::AlreadyExists, "\"" + toUtf8(local.filename()) + "\" already exists."));
                    return Began::Error;
                case ConflictPolicy::Overwrite: copy->replace = true; break;
                case ConflictPolicy::Rename: {
                    bool found = false;
                    const std::string base = toUtf8(local.filename());
                    for (int n = 1; n < 1000 && !found; ++n) {
                        fs::path candidate = local.parent_path() / toLocal(numberedName(base, n));
                        if (!fs::exists(candidate, ec)) {
                            local = candidate;
                            found = true;
                        }
                    }
                    if (!found) {
                        fail(localError(SftpErrorKind::AlreadyExists, "No free name was found for \"" + base + "\"."));
                        return Began::Error;
                    }
                    break;
                }
            }
        }
        auto opened = s.openRead(remote);
        if (std::holds_alternative<SftpError>(opened)) {
            fail(std::get<SftpError>(opened));
            return Began::Error;
        }
        copy->remote = std::move(std::get<std::unique_ptr<SftpSession::File>>(opened));
        fs::create_directories(local.parent_path(), ec);
        copy->localFinal = local;
        copy->localTemp = local.parent_path() / toLocal("." + toUtf8(local.filename()) + "." + randomHex() + ".stpart");
        // Phase 14: like an upload, a temporary that will replace an existing file can be opened by this user only, from
        // its creation on; finishDownload gives it the old file's access rights. A new file inherits from its folder.
        if (copy->replace) {
            if (const auto e = m_localFiles.createPrivate(copy->localTemp)) {
                // Some network shares refuse access lists: the folder's permissions apply there, as before Phase 14.
                ST_WARN(kLog, "transfer {}: the temporary file could not be made private ({})", m_id, *e);
            }
        }
        copy->out.open(copy->localTemp, std::ios::binary | std::ios::app);
        if (!copy->out) {
            fail(localError(SftpErrorKind::LocalIo, "Cannot create the local file \"" + toUtf8(local.filename()) + "\" (is the folder writable?)."));
            return Began::Error;
        }
        copy->expected = meta.hasSize ? meta.size : 0;
        copy->remoteModified = meta.modified;
        copy->sourcePath = remote.str();
        copy->sourceSize = meta.hasSize ? meta.size : 0;
        copy->sourceMtime = meta.modified;
        copy->sourceKnown = meta.hasSize;
        if (!m_req.isDirectory && meta.hasSize) {
            m_haveSource = true;
            m_srcSize = meta.size;
            m_srcMtime = meta.modified;
        }
        m_current = toUtf8(local.filename());
        if (!m_req.isDirectory) {
            m_total = copy->expected;
        }
        m_copy = std::move(copy);
        return Began::Copying;
    }

    // ------------------------------------------------------------------------------------------- resume

    static std::optional<std::int64_t> localModified(const fs::path& p) {
        std::error_code ec;
        const auto t = fs::last_write_time(p, ec);
        if (ec) return std::nullopt;
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::clock_cast<std::chrono::system_clock>(t).time_since_epoch()).count();
    }

    // Reads exactly `n` bytes at `offset` from a remote file.
    static bool readRemote(SftpSession& s, const SftpPath& path, std::uint64_t offset, std::string& out, std::size_t n) {
        auto opened = s.openRead(path);
        if (std::holds_alternative<SftpError>(opened)) return false;
        auto& f = std::get<std::unique_ptr<SftpSession::File>>(opened);
        if (!f->seek(offset)) return false;
        out.resize(n);
        std::size_t got = 0;
        SftpError err;
        while (got < n) {
            const long r = f->read(out.data() + got, n - got, err);
            if (r <= 0) return false;
            got += static_cast<std::size_t>(r);
        }
        return true;
    }
    static bool readLocal(const fs::path& path, std::uint64_t offset, std::string& out, std::size_t n) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        in.seekg(static_cast<std::streamoff>(offset));
        out.resize(n);
        in.read(out.data(), static_cast<std::streamsize>(n));
        return static_cast<std::size_t>(in.gcount()) == n;
    }
    static constexpr std::size_t kVerifyBytes = 64 * 1024;

    // Falls back to a fresh transfer to the resolved target, telling the user it restarted.
    // The target was resolved by the first attempt, so the fresh copy overwrites it.
    Began restart(SftpSession& s, const ResumeInfo& r, const std::string& why) {
        ST_INFO(kLog, "transfer {}: restarting {} instead of resuming ({})", m_id, m_req.isDirectory ? "one file" : "the file", why);
        m_restarted = true;
        if (!m_req.isDirectory) m_req.resume.reset();
        if (m_req.direction == TransferDirection::Download) {
            std::error_code ec;
            fs::remove(toLocal(r.partialPath), ec);
            const auto source = SftpPath::parse(r.sourcePath);
            return beginDownload(s, source ? *source : m_req.remotePath, toLocal(r.targetPath), ConflictPolicy::Overwrite);
        }
        if (const auto partial = SftpPath::parse(r.partialPath)) (void)s.removeFile(*partial);
        const auto target = SftpPath::parse(r.targetPath);
        return beginUpload(s, toLocal(r.sourcePath), target ? *target : m_req.remotePath, ConflictPolicy::Overwrite);
    }

    // Progress bookkeeping for a continued file: a single file starts at its offset, a directory adds it.
    void countResumed(std::uint64_t have, std::uint64_t size, std::optional<std::int64_t> mtime) {
        if (m_req.isDirectory) {
            m_done += have;
            m_resumedFrom += have;
            return;
        }
        m_haveSource = true;
        m_srcSize = size;
        m_srcMtime = mtime;
        m_done = have;
        m_total = size;
        m_resumedFrom = have;
    }

    Began resumeDownload(SftpSession& s, const ResumeInfo& r, const SftpPath& remote) {
        auto info = s.stat(remote, true);
        if (std::holds_alternative<SftpError>(info)) {
            fail(std::get<SftpError>(info));
            return Began::Error;
        }
        const SftpFileInfo meta = std::get<SftpFileInfo>(info);
        const fs::path partial = toLocal(r.partialPath);
        std::error_code ec;
        const std::uint64_t have = fs::exists(partial, ec) ? fs::file_size(partial, ec) : 0;
        if (ec || have == 0 || !meta.hasSize || meta.size != r.sourceSize || meta.modified != r.sourceModified || have > meta.size) {
            return restart(s, r, "the remote file changed or the partial file is gone");
        }
        const std::size_t k = static_cast<std::size_t>(std::min<std::uint64_t>(have, kVerifyBytes));
        std::string mine, theirs;
        if (!readLocal(partial, have - k, mine, k) || !readRemote(s, remote, have - k, theirs, k) || mine != theirs) {
            return restart(s, r, "the end of the partial file does not match the remote file");
        }
        auto opened = s.openRead(remote);
        if (std::holds_alternative<SftpError>(opened)) {
            fail(std::get<SftpError>(opened));
            return Began::Error;
        }
        auto copy = std::make_unique<Copy>();
        copy->remote = std::move(std::get<std::unique_ptr<SftpSession::File>>(opened));
        if (!copy->remote->seek(have)) {
            return restart(s, r, "the server cannot seek");
        }
        copy->localFinal = toLocal(r.targetPath);
        copy->localTemp = partial;
        if (fs::exists(copy->localFinal, ec)) {
            // The partial of an older version, or one whose target appeared since the first attempt.
            if (const auto e = m_localFiles.restrictToUser(partial)) {
                return restart(s, r, "the partial file could not be made private: " + *e);
            }
        }
        copy->out.open(partial, std::ios::binary | std::ios::app);
        if (!copy->out) {
            fail(localError(SftpErrorKind::LocalIo, "Cannot reopen the partial download \"" + toUtf8(partial.filename()) + "\"."));
            return Began::Error;
        }
        copy->replace = true;
        copy->expected = meta.size;
        copy->remoteModified = meta.modified;
        copy->copied = have;
        copy->sourcePath = remote.str();
        copy->sourceSize = meta.size;
        copy->sourceMtime = meta.modified;
        copy->sourceKnown = true;
        countResumed(have, meta.size, meta.modified);
        m_current = toUtf8(copy->localFinal.filename());
        m_copy = std::move(copy);
        ST_INFO(kLog, "transfer {}: download resumed at {} of {} bytes", m_id, have, meta.size);
        return Began::Copying;
    }

    Began resumeUpload(SftpSession& s, const ResumeInfo& r, const fs::path& local) {
        std::error_code ec;
        const std::uint64_t size = fs::file_size(local, ec);
        if (ec) {
            fail(localError(SftpErrorKind::LocalIo, "Cannot read the local file \"" + toUtf8(local.filename()) + "\".", ec.message()));
            return Began::Error;
        }
        const auto partial = SftpPath::parse(r.partialPath);
        const auto target = SftpPath::parse(r.targetPath);
        if (!partial || !target) {
            return restart(s, r, "invalid resume paths");
        }
        auto pinfo = s.stat(*partial, false);
        const std::uint64_t have = std::holds_alternative<SftpFileInfo>(pinfo) && std::get<SftpFileInfo>(pinfo).hasSize
                                       ? std::get<SftpFileInfo>(pinfo).size
                                       : 0;
        if (size != r.sourceSize || localModified(local) != r.sourceModified || have == 0 || have > size) {
            return restart(s, r, "the local file changed or the remote partial is gone");
        }
        const std::size_t k = static_cast<std::size_t>(std::min<std::uint64_t>(have, kVerifyBytes));
        std::string mine, theirs;
        if (!readLocal(local, have - k, mine, k) || !readRemote(s, *partial, have - k, theirs, k) || mine != theirs) {
            return restart(s, r, "the end of the remote partial does not match the local file");
        }
        const bool replacing = m_req.isDirectory || m_req.conflict == ConflictPolicy::Overwrite;
        if (replacing) {
            // Phase 13/14: when a file will be replaced, a partial that other accounts can read (the target appeared
            // after the first attempt, or the partial is of an older version) is narrowed before more of the new content
            // goes into it; finishUpload gives it the replaced file's bits. Without a file of that name this is a new
            // file, and the partial keeps the bits it was created with.
            bool exists = false, isDir = false;
            if (auto e = remoteExists(s, *target, exists, isDir)) {
                fail(*e);
                return Began::Error;
            }
            const SftpPermissions& bits = std::get<SftpFileInfo>(pinfo).permissions;
            if (exists && (!bits.known || (bits.bits() & 077) != 0) && s.setPermissions(*partial, 0600)) {
                return restart(s, r, "the server refused to make the partial file private");
            }
        }
        auto opened = s.openExisting(*partial);
        if (std::holds_alternative<SftpError>(opened)) {
            fail(std::get<SftpError>(opened));
            return Began::Error;
        }
        auto copy = std::make_unique<Copy>();
        copy->remote = std::move(std::get<std::unique_ptr<SftpSession::File>>(opened));
        if (!copy->remote->seek(have)) {
            return restart(s, r, "the server cannot seek");
        }
        copy->in.open(local, std::ios::binary);
        copy->in.seekg(static_cast<std::streamoff>(have));
        if (!copy->in) {
            fail(localError(SftpErrorKind::LocalIo, "Cannot open the local file \"" + toUtf8(local.filename()) + "\" for reading."));
            return Began::Error;
        }
        copy->remoteTemp = *partial;
        copy->remoteFinal = *target;
        // The target was resolved (and its conflict decided) by the first attempt.
        copy->replace = replacing;
        copy->localFinal = local;
        copy->expected = size;
        copy->copied = have;
        copy->sourcePath = toUtf8(local);
        copy->sourceSize = size;
        copy->sourceMtime = r.sourceModified;
        copy->sourceKnown = true;
        countResumed(have, size, r.sourceModified);
        m_current = toUtf8(local.filename());
        m_copy = std::move(copy);
        ST_INFO(kLog, "transfer {}: upload resumed at {} of {} bytes", m_id, have, size);
        return Began::Copying;
    }

    Result stepCopy(SftpSession& s, std::uint64_t& bytesCounter) {
        Copy& c = *m_copy;
        SftpError err;
        if (m_req.direction == TransferDirection::Upload) {
            c.in.read(m_buffer.data(), static_cast<std::streamsize>(m_buffer.size()));
            const std::streamsize n = c.in.gcount();
            if (c.in.bad()) {
                return failCopy(s, localError(SftpErrorKind::LocalIo, "Reading the local file failed."));
            }
            if (n > 0) {
                if (c.remote->write(m_buffer.data(), static_cast<std::size_t>(n), err) < 0) {
                    return failCopy(s, err);
                }
                m_done += static_cast<std::uint64_t>(n);
                bytesCounter += static_cast<std::uint64_t>(n);
                c.copied += static_cast<std::uint64_t>(n);
            }
            if (c.in.eof() || n == 0) {
                return finishUpload(s);
            }
            return Result::More;
        }
        const long n = c.remote->read(m_buffer.data(), m_buffer.size(), err);
        if (n < 0) {
            return failCopy(s, err);
        }
        if (n == 0) {
            return finishDownload(s);
        }
        c.out.write(m_buffer.data(), n);
        if (!c.out) {
            std::error_code ec;
            const auto space = fs::space(c.localTemp.parent_path(), ec);
            const bool full = !ec && space.available < m_buffer.size();
            return failCopy(s, full ? localError(SftpErrorKind::DiskFull, "The local disk is full.")
                                    : localError(SftpErrorKind::LocalIo, "Writing the local file failed."));
        }
        m_done += static_cast<std::uint64_t>(n);
        bytesCounter += static_cast<std::uint64_t>(n);
        c.copied += static_cast<std::uint64_t>(n);
        return Result::More;
    }

    Result failCopy(SftpSession& s, SftpError e) {
        abort(&s, e.kind != SftpErrorKind::ConnectionLost);
        return fail(std::move(e));
    }

    Result finishUpload(SftpSession& s) {
        Copy& c = *m_copy;
        if (SftpError e = c.remote->close()) {
            return failCopy(s, e);
        }
        c.remote.reset();
        if (c.replace) {
            // Phase 12: the replaced file keeps its permission bits (an edited script stays executable), set on the
            // temporary before it takes the name, so the final name never has other permissions.
            const auto old = s.stat(c.remoteFinal, false);
            if (std::holds_alternative<SftpFileInfo>(old)) {
                const SftpFileInfo& info = std::get<SftpFileInfo>(old);
                if (info.type == SftpFileType::Regular && info.permissions.known) {
                    if (SftpError e = s.setPermissions(c.remoteTemp, info.permissions.bits())) {
                        // The file is replaced anyway: it stays user-only (0600), never more open than before. The user is
                        // told in the transfer's result (Phase 14).
                        ++m_permissionsLost;
                        ST_WARN(kLog, "transfer {}: the replaced file's permission bits could not be kept ({})", m_id, e.message);
                    }
                } else if (info.type == SftpFileType::Regular) {
                    ++m_permissionsLost;
                    ST_WARN(kLog, "transfer {}: the server did not say which permission bits the replaced file has", m_id);
                }
            } else if (const SftpError& e = std::get<SftpError>(old); e.kind != SftpErrorKind::NotFound) {
                ++m_permissionsLost;
                ST_WARN(kLog, "transfer {}: the replaced file's permission bits could not be read ({})", m_id, e.message);
            }
            // With posix-rename@openssh.com (OpenSSH) the rename replaces the file atomically: the old content stays
            // in place until the new one is complete, also when the connection drops. Only servers without it need
            // the old file removed first.
            if (!s.supportsAtomicRename()) {
                const SftpError removed = s.removeFile(c.remoteFinal);
                if (removed && removed.kind != SftpErrorKind::NotFound) {
                    return failCopy(s, removed);
                }
            }
        }
        if (SftpError e = s.rename(c.remoteTemp, c.remoteFinal)) {
            m_copy->remote.reset();
            return failCopy(s, e);
        }
        if (m_req.isDirectory) recordCompleted(m_rel, c.remoteFinal.str(), c.copied);
        ++m_files;
        m_copy.reset();
        return m_req.isDirectory ? Result::More : Result::Done;
    }

    Result finishDownload(SftpSession& s) {
        Copy& c = *m_copy;
        c.out.flush();
        c.out.close();
        if (c.out.fail()) {
            return failCopy(s, localError(SftpErrorKind::LocalIo, "Finishing the local file failed."));
        }
        c.remote.reset();
        std::error_code ec;
        // Phase 14: an existing file keeps its access rights, and its content until this moment.
        const auto replaced = m_localFiles.replaceKeepingAccess(c.localFinal, c.localTemp);
        if (replaced.error) {
            return failCopy(s, localError(SftpErrorKind::LocalIo, "Could not move the downloaded file into place.", *replaced.error));
        }
        if (!replaced.accessKept) {
            ++m_permissionsLost;
            ST_WARN(kLog, "transfer {}: the replaced local file's access rights could not be kept", m_id);
        }
        if (c.remoteModified) {  // keep the remote modification time (best effort)
            const auto ft = std::chrono::clock_cast<fs::file_time_type::clock>(std::chrono::sys_seconds(std::chrono::seconds(*c.remoteModified)));
            fs::last_write_time(c.localFinal, ft, ec);
        }
        if (m_req.isDirectory) recordCompleted(m_rel, toUtf8(c.localFinal), c.copied);
        ++m_files;
        m_copy.reset();
        return m_req.isDirectory ? Result::More : Result::Done;
    }

    // ---------------------------------------------------------------------------------- directory trees

    Result beginUploadTree(SftpSession& s) {
        m_localRoot = toLocal(m_req.localPath);
        std::error_code ec;
        if (!fs::is_directory(m_localRoot, ec)) {
            return fail(localError(SftpErrorKind::LocalIo, "The local folder cannot be read."));
        }
        // Pre-scan for the progress total: bounded, cheap (local metadata only), symlinks not followed.
        std::size_t entries = 0;
        for (fs::recursive_directory_iterator it(m_localRoot, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (++entries > kMaxPrescanEntries) {
                m_total = 0;
                break;
            }
            std::error_code e2;
            if (!it->is_symlink(e2) && it->is_regular_file(e2)) {
                m_total += it->file_size(e2);
            }
        }
        auto info = s.stat(m_req.remotePath, false);
        if (std::holds_alternative<SftpFileInfo>(info)) {
            if (std::get<SftpFileInfo>(info).type != SftpFileType::Directory) {
                return fail(localError(SftpErrorKind::AlreadyExists, "\"" + std::string(m_req.remotePath.name()) + "\" exists on the server and is not a directory."));
            }
        } else if (std::get<SftpError>(info).kind == SftpErrorKind::NotFound) {
            if (SftpError e = s.makeDirectory(m_req.remotePath, 0755)) {
                return fail(e);
            }
        } else {
            return fail(std::get<SftpError>(info));
        }
        m_upIter.emplace(m_localRoot, fs::directory_options::skip_permission_denied, ec);
        if (ec) {
            return fail(localError(SftpErrorKind::LocalIo, "The local folder cannot be listed.", ec.message()));
        }
        m_treeReady = true;
        return Result::More;
    }

    Result beginDownloadTree(SftpSession& s) {
        auto info = s.stat(m_req.remotePath, true);
        if (std::holds_alternative<SftpError>(info)) {
            return fail(std::get<SftpError>(info));
        }
        if (std::get<SftpFileInfo>(info).type != SftpFileType::Directory) {
            return fail(localError(SftpErrorKind::InvalidPath, "\"" + std::string(m_req.remotePath.name()) + "\" is not a directory."));
        }
        m_localRoot = toLocal(m_req.localPath);
        std::error_code ec;
        if (fs::exists(m_localRoot, ec) && !fs::is_directory(m_localRoot, ec)) {
            return fail(localError(SftpErrorKind::AlreadyExists, "A file with the folder's name already exists here."));
        }
        fs::create_directories(m_localRoot, ec);
        if (ec) {
            return fail(localError(SftpErrorKind::LocalIo, "Cannot create the local folder.", ec.message()));
        }
        const Result pushed = pushRemoteDir(s, m_req.remotePath, m_localRoot, 0);
        m_treeReady = pushed == Result::More;
        return pushed;
    }

    Result pushRemoteDir(SftpSession& s, const SftpPath& remote, const fs::path& local, int depth) {
        if (depth > kMaxDepth) {
            return fail(localError(SftpErrorKind::InvalidPath, "The folder tree is nested too deeply."));
        }
        auto dir = s.openDirectory(remote);
        if (std::holds_alternative<SftpError>(dir)) {
            return fail(std::get<SftpError>(dir));
        }
        m_stack.push_back({std::move(std::get<std::unique_ptr<SftpSession::Directory>>(dir)), remote, local, depth});
        return Result::More;
    }

    Result walk(SftpSession& s) {
        return m_req.direction == TransferDirection::Upload ? walkUpload(s) : walkDownload(s);
    }

    Result walkUpload(SftpSession& s) {
        std::error_code ec;
        if (!m_upIter || *m_upIter == fs::recursive_directory_iterator()) {
            return treeDone(s);
        }
        const fs::directory_entry entry = **m_upIter;
        m_upIter->increment(ec);
        if (ec) {
            return fail(localError(SftpErrorKind::LocalIo, "The local folder cannot be listed.", ec.message()));
        }
        std::error_code e2;
        const fs::path rel = fs::relative(entry.path(), m_localRoot, e2);
        SftpPath remote = m_req.remotePath;
        bool valid = !e2;
        for (const fs::path& part : rel) {
            const auto child = valid ? remote.child(toUtf8(part)) : std::nullopt;
            if (!child) {
                valid = false;
                break;
            }
            remote = *child;
        }
        if (!valid || entry.is_symlink(e2)) {
            ++m_skipped;  // symlinks are never followed, and names the server cannot represent are not invented
            return Result::More;
        }
        if (entry.is_directory(e2)) {
            const SftpError e = s.makeDirectory(remote, 0755);
            if (e) {
                auto exists = s.stat(remote, false);  // an existing directory is fine (merge)
                if (!(std::holds_alternative<SftpFileInfo>(exists) && std::get<SftpFileInfo>(exists).type == SftpFileType::Directory)) {
                    return fail(e);
                }
            }
            return Result::More;
        }
        if (entry.is_regular_file(e2)) {
            return treeFile(s, genericUtf8(rel), entry.path(), remote, std::nullopt, std::nullopt);
        }
        ++m_skipped;
        return Result::More;
    }

    Result walkDownload(SftpSession& s) {
        if (m_stack.empty()) {
            return treeDone(s);
        }
        DownFrame& top = m_stack.back();
        SftpError err;
        auto entry = top.dir->next(err);
        if (!entry) {
            if (err) {
                return fail(err);
            }
            m_stack.pop_back();
            return m_stack.empty() ? treeDone(s) : Result::More;
        }
        const auto remote = top.remote.child(entry->name);
        if (!remote || !isSafeLocalFileName(entry->name)) {
            ++m_skipped;  // a name that is not safe as a Windows file name is skipped, never altered
            return Result::More;
        }
        const fs::path local = top.local / toLocal(entry->name);
        const int depth = top.depth;
        switch (entry->type) {
            case SftpFileType::Directory: {
                std::error_code ec;
                fs::create_directory(local, ec);
                if (ec && !fs::is_directory(local, ec)) {
                    return fail(localError(SftpErrorKind::LocalIo, "Cannot create the local folder \"" + entry->name + "\".", ec.message()));
                }
                return pushRemoteDir(s, *remote, local, depth + 1);
            }
            case SftpFileType::Regular: {
                std::error_code ec;
                const fs::path rel = fs::relative(local, m_localRoot, ec);
                if (ec) return fail(localError(SftpErrorKind::LocalIo, "Cannot compute the local path of \"" + entry->name + "\".", ec.message()));
                return treeFile(s, genericUtf8(rel), local, *remote,
                                entry->hasSize ? std::optional<std::uint64_t>(entry->size) : std::nullopt, entry->modified);
            }
            default: ++m_skipped; return Result::More;  // symlinks and special files are never followed or copied
        }
    }

    // ------------------------------------------------------------------ directory resume (Phase 10)

    void recordCompleted(const std::string& rel, const std::string& target, std::uint64_t size) {
        if (const auto it = m_completedIndex.find(rel); it != m_completedIndex.end()) {
            m_completed[it->second] = CompletedFile{rel, target, size};
            return;
        }
        m_completedIndex.emplace(rel, m_completed.size());
        m_completed.push_back(CompletedFile{rel, target, size});
    }

    ResumeInfo directoryResume(const std::optional<ResumeInfo>& file) const {
        ResumeInfo r = file.value_or(ResumeInfo{});
        const bool download = m_req.direction == TransferDirection::Download;
        r.directory = true;
        r.rootSource = download ? m_req.remotePath.str() : m_req.localPath;
        r.rootTarget = download ? m_req.localPath : m_req.remotePath.str();
        r.conflict = m_conflict;
        r.completed = m_completed;
        r.permissionsLost = m_permissionsLost;
        r.fileRelative = file ? (file.value().fileRelative.empty() ? m_rel : file.value().fileRelative) : std::string();
        return r;
    }

    // A completed file is kept when its destination still has the recorded size (downloads: and the source's
    // modification time, which the download copied) and the source still has that size.
    bool stillComplete(SftpSession& s, const CompletedFile& done, const fs::path& local, std::optional<std::uint64_t> remoteSize,
                       std::optional<std::int64_t> remoteMtime) {
        std::error_code ec;
        if (m_req.direction == TransferDirection::Download) {
            const fs::path target = toLocal(done.target);
            if (!remoteSize || *remoteSize != done.size || !fs::is_regular_file(target, ec) || fs::file_size(target, ec) != done.size || ec) return false;
            return !remoteMtime || localModified(target) == remoteMtime;
        }
        if (fs::file_size(local, ec) != done.size || ec) return false;
        const auto target = SftpPath::parse(done.target);
        if (!target) return false;
        auto info = s.stat(*target, false);
        return std::holds_alternative<SftpFileInfo>(info) && std::get<SftpFileInfo>(info).hasSize && std::get<SftpFileInfo>(info).size == done.size;
    }

    // One regular file of a directory transfer. In a resumed transfer, files finished earlier are kept, the file that
    // was in progress continues from its verified offset, and the rest are copied under the original conflict policy.
    Result treeFile(SftpSession& s, const std::string& rel, const fs::path& local, const SftpPath& remote,
                    std::optional<std::uint64_t> remoteSize, std::optional<std::int64_t> remoteMtime) {
        m_rel = rel;
        const bool upload = m_req.direction == TransferDirection::Upload;
        Began b = Began::Error;
        if (m_resumedTree) {
            if (const auto it = m_completedIndex.find(rel); it != m_completedIndex.end()) {
                const CompletedFile done = m_completed[it->second];
                if (stillComplete(s, done, local, remoteSize, remoteMtime)) {
                    m_done += done.size;
                    m_resumedFrom += done.size;
                    ++m_files;
                    return Result::More;
                }
                const auto remoteTarget = SftpPath::parse(done.target);
                b = upload ? beginUpload(s, local, remoteTarget ? *remoteTarget : remote, ConflictPolicy::Overwrite)
                           : beginDownload(s, remote, toLocal(done.target), ConflictPolicy::Overwrite);
                m_restarted = true;
                return b == Began::Error ? Result::Failed : Result::More;
            }
            if (m_pending && m_pending->fileRelative == rel) {
                const ResumeInfo r = *m_pending;
                m_pending.reset();
                b = upload ? resumeUpload(s, r, local) : resumeDownload(s, r, remote);
                return b == Began::Error ? Result::Failed : Result::More;
            }
        }
        b = upload ? beginUpload(s, local, remote, m_conflict) : beginDownload(s, remote, local, m_conflict);
        return b == Began::Error ? Result::Failed : Result::More;
    }

    // End of a directory walk: a partial of an earlier attempt whose source is gone is removed.
    Result treeDone(SftpSession& s) {
        if (m_pending) {
            if (m_req.direction == TransferDirection::Download) {
                std::error_code ec;
                fs::remove(toLocal(m_pending->partialPath), ec);
                if (ec) m_kept = m_pending->partialPath;
            } else if (const auto partial = SftpPath::parse(m_pending->partialPath)) {
                if (s.removeFile(*partial)) m_kept = m_pending->partialPath;
            }
            m_pending.reset();
        }
        return Result::Done;
    }

    TransferId m_id;
    TransferRequest m_req;
    LocalFiles& m_localFiles;  // the service's, which outlives every job
    std::vector<char> m_buffer;
    bool m_began = false;
    std::string m_current;
    std::uint64_t m_done = 0, m_total = 0;
    std::uint32_t m_files = 0, m_skipped = 0;
    std::uint32_t m_permissionsLost = 0;  // replaced files whose old permissions could not be restored (Phase 14)
    SftpError m_error;
    std::string m_kept;
    std::optional<ResumeInfo> m_resume;
    std::uint64_t m_resumedFrom = 0;
    bool m_restarted = false;
    bool m_haveSource = false;  // single-file transfer whose source size/mtime are known (resume)
    std::uint64_t m_srcSize = 0;
    std::optional<std::int64_t> m_srcMtime;
    Clock::time_point m_started, m_sample, m_lastEmit;
    std::uint64_t m_sampleBytes = 0;
    double m_rate = 0;
    fs::path m_localRoot;
    std::unique_ptr<Copy> m_copy;
    std::optional<fs::recursive_directory_iterator> m_upIter;
    std::vector<DownFrame> m_stack;
    // Directory resume (Phase 10).
    ConflictPolicy m_conflict = ConflictPolicy::Fail;  // policy for files not finished by an earlier attempt
    bool m_treeReady = false;                          // the walk has begun (a lost connection can be resumed)
    bool m_resumedTree = false;
    std::string m_rel;                                 // relative path of the file being copied
    std::vector<CompletedFile> m_completed;
    std::unordered_map<std::string, std::size_t> m_completedIndex;
    std::optional<ResumeInfo> m_pending;               // the partial of an earlier attempt, until the walk reaches it
};

// ================================================================================== service

SftpService::SftpService(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                         std::shared_ptr<st::ssh::SshInteraction> interaction, SftpCallbacks callbacks, SftpServiceOptions options)
    : m_config(std::move(config)),
      m_hostKeys(std::move(hostKeys)),
      m_interaction(std::move(interaction)),
      m_callbacks(std::move(callbacks)),
      m_options(std::move(options)) {
    if (!m_options.localFiles) m_options.localFiles = systemLocalFiles();
}

SftpService::~SftpService() {
    requestDisconnect();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void SftpService::start() {
    if (m_thread.joinable()) {
        return;
    }
    m_thread = std::jthread([this] { run(m_stopSource.get_token()); });
}

void SftpService::requestDisconnect() {
    m_stopSource.request_stop();
    m_waiter.wake();
    m_cv.notify_all();
    shutdownSocket();
}

void SftpService::shutdownSocket() noexcept {
    std::lock_guard lock(m_fdMutex);
    if (m_fd != -1) {
        ::shutdown(static_cast<SOCKET>(m_fd), SD_BOTH);  // makes any blocked libssh call return at once
    }
}

bool SftpService::waitForFinished(std::chrono::milliseconds timeout) {
    std::unique_lock lock(m_doneMutex);
    return m_doneCv.wait_for(lock, timeout, [this] { return m_finished.load(); });
}

void SftpService::notice(const std::string& text) {
    if (m_callbacks.onNotice) {
        m_callbacks.onNotice(text);
    }
}

void SftpService::setState(SftpState next) {
    const SftpState current = m_state.load();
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

// ----------------------------------------------------------------------------------------- submission

std::variant<RequestId, SftpError> SftpService::enqueue(Request request) {
    if (!acceptsRequests(m_state.load())) {
        return SftpError{SftpErrorKind::NotConnected, "The SFTP session is not connected.", {}};
    }
    request.id = m_nextRequest.fetch_add(1);
    const RequestId id = request.id;
    {
        std::lock_guard lock(m_mutex);
        if (m_requests.size() >= m_options.maxQueuedRequests) {
            return SftpError{SftpErrorKind::QueueFull, "Too many operations are pending; try again in a moment.", {}};
        }
        m_requests.push_back(std::move(request));
    }
    m_cv.notify_all();
    return id;
}

std::variant<RequestId, SftpError> SftpService::listDirectory(const SftpPath& path) {
    Request r;
    r.kind = Request::Kind::List;
    r.path = path;
    return enqueue(std::move(r));
}
std::variant<RequestId, SftpError> SftpService::stat(const SftpPath& path, bool followLinks) {
    Request r;
    r.kind = Request::Kind::Stat;
    r.path = path;
    r.flag = followLinks;
    return enqueue(std::move(r));
}
std::variant<RequestId, SftpError> SftpService::makeDirectory(const SftpPath& path, std::uint32_t mode) {
    Request r;
    r.kind = Request::Kind::Mkdir;
    r.path = path;
    r.mode = mode;
    return enqueue(std::move(r));
}
std::variant<RequestId, SftpError> SftpService::remove(const SftpPath& path, bool recursive) {
    if (path.isRoot()) {
        return SftpError{SftpErrorKind::InvalidPath, "The root directory cannot be deleted.", {}};
    }
    Request r;
    r.kind = Request::Kind::Remove;
    r.path = path;
    r.flag = recursive;
    return enqueue(std::move(r));
}
std::variant<RequestId, SftpError> SftpService::rename(const SftpPath& from, const SftpPath& to) {
    Request r;
    r.kind = Request::Kind::Rename;
    r.path = from;
    r.path2 = to;
    return enqueue(std::move(r));
}
std::variant<RequestId, SftpError> SftpService::setPermissions(const SftpPath& path, std::uint32_t mode) {
    Request r;
    r.kind = Request::Kind::Chmod;
    r.path = path;
    r.mode = mode;
    return enqueue(std::move(r));
}
std::variant<RequestId, SftpError> SftpService::canonicalize(const std::string& path) {
    Request r;
    r.kind = Request::Kind::Canonicalize;
    r.text = path;
    return enqueue(std::move(r));
}
std::variant<RequestId, SftpError> SftpService::installPublicKey(const std::string& publicKeyLine) {
    if (!st::ssh::parsePublicKeyLine(publicKeyLine)) {
        return SftpError{SftpErrorKind::InvalidPath, "This is not a valid OpenSSH public key line.", {}};
    }
    Request r;
    r.kind = Request::Kind::InstallPublicKey;
    r.text = publicKeyLine;
    return enqueue(std::move(r));
}

void SftpService::cancelRequest(RequestId id) {
    {
        std::lock_guard lock(m_mutex);
        if (m_cancelledRequests.size() < 4096) {
            m_cancelledRequests.insert(id);
        }
    }
    m_cv.notify_all();
}

bool SftpService::requestCancelled(RequestId id) {
    std::lock_guard lock(m_mutex);
    return m_cancelledRequests.contains(id);
}

std::variant<TransferId, SftpError> SftpService::startTransfer(const TransferRequest& request) {
    if (!acceptsRequests(m_state.load())) {
        return SftpError{SftpErrorKind::NotConnected, "The SFTP session is not connected.", {}};
    }
    if (request.localPath.empty()) {
        return SftpError{SftpErrorKind::InvalidPath, "No local path was given.", {}};
    }
    if (request.remotePath.isRoot() && !request.isDirectory) {
        return SftpError{SftpErrorKind::InvalidPath, "A file needs a remote name.", {}};
    }
    Command c;
    c.kind = Command::Kind::Submit;
    c.id = m_nextTransfer.fetch_add(1);
    c.request = request;
    c.name = request.direction == TransferDirection::Upload ? toUtf8(toLocal(request.localPath).filename())
                                                            : std::string(request.remotePath.name());
    if (c.name.empty()) {
        c.name = request.direction == TransferDirection::Upload ? request.localPath : request.remotePath.str();
    }
    const TransferId id = c.id;
    {
        std::lock_guard lock(m_mutex);
        if (m_commands.size() >= m_options.maxQueuedTransfers) {
            return SftpError{SftpErrorKind::QueueFull, "Too many transfers are waiting; try again when some have finished.", {}};
        }
        m_commands.push_back(std::move(c));
    }
    m_cv.notify_all();
    return id;
}

void SftpService::cancelTransfer(TransferId id) {
    {
        std::lock_guard lock(m_mutex);
        Command c;
        c.kind = Command::Kind::Cancel;
        c.id = id;
        m_commands.push_back(std::move(c));
    }
    m_cv.notify_all();
}

void SftpService::cancelAllTransfers() {
    {
        std::lock_guard lock(m_mutex);
        Command c;
        c.kind = Command::Kind::CancelAll;
        m_commands.push_back(std::move(c));
    }
    m_cv.notify_all();
}

void SftpService::close() {
    {
        std::lock_guard lock(m_mutex);
        Command c;
        c.kind = Command::Kind::Close;
        m_commands.push_back(std::move(c));
    }
    m_cv.notify_all();
}

void SftpService::setMaxActiveTransfers(int n) {
    {
        std::lock_guard lock(m_mutex);
        Command c;
        c.kind = Command::Kind::SetMax;
        c.value = n;
        m_commands.push_back(std::move(c));
    }
    m_cv.notify_all();
}

// ------------------------------------------------------------------------------------------ worker

void SftpService::run(std::stop_token stop) {
    SftpError error;
    bool failed = false;
    {
        st::ssh::SshConnection connection(m_waiter, stop);
        std::unique_ptr<SftpSession> session;
        setState(SftpState::Connecting);
        const st::ssh::HandshakeEnv env{m_config, *m_hostKeys, *m_interaction, [this](const std::string& t) { notice(t); }};
        auto sshError = st::ssh::establish(env, connection, stop, [this](st::ssh::SshState s) {
            if (m_callbacks.onSshState) {
                m_callbacks.onSshState(s);
            }
        });
        if (sshError) {
            error = mapSshError(*sshError);
            failed = error.kind != SftpErrorKind::Cancelled;
            if (failed) {
                ST_INFO(kLog, "SFTP connection failed: {}", sshError->describe());
            }
        } else {
            {
                std::lock_guard lock(m_fdMutex);
                m_fd = static_cast<std::intptr_t>(ssh_get_fd(connection.handle()));
                if (stop.stop_requested()) {
                    ::shutdown(static_cast<SOCKET>(m_fd), SD_BOTH);
                }
            }
            setState(SftpState::StartingSubsystem);
            auto opened = SftpSession::open(connection);
            if (std::holds_alternative<SftpError>(opened)) {
                error = std::get<SftpError>(opened);
                failed = !stop.stop_requested();
                if (stop.stop_requested()) {
                    error = {};
                }
            } else {
                session = std::move(std::get<std::unique_ptr<SftpSession>>(opened));
                setState(SftpState::Ready);
                workerLoop(*session, connection, stop, error);
                failed = static_cast<bool>(error);
            }
        }
        if (failed) {
            setState(SftpState::Failed);
        } else {
            setState(SftpState::Closing);
        }
        session.reset();  // sftp_free before the connection goes away
        {
            std::lock_guard lock(m_fdMutex);
            m_fd = -1;
        }
        connection.disconnect();
    }
    setState(SftpState::Closed);
    {
        std::lock_guard lock(m_doneMutex);
        m_finished.store(true);
    }
    m_doneCv.notify_all();
    if (m_callbacks.onFinished) {
        m_callbacks.onFinished(failed ? error : SftpError{});
    }
}

void SftpService::workerLoop(SftpSession& session, st::ssh::SshConnection& connection, std::stop_token stop, SftpError& error) {
    SftpTransferManager::Options mo;
    mo.maxActive = m_options.maxActiveTransfers;
    mo.maxPending = m_options.maxQueuedTransfers;
    SftpTransferManager manager(mo);
    std::vector<std::unique_ptr<Job>> jobs;
    auto lastKeepalive = Clock::now();

    const auto updateState = [&] {
        bool cancelling = false;
        for (TransferId id : manager.active()) {
            const auto* item = manager.find(id);
            cancelling = cancelling || (item != nullptr && item->progress.state == TransferState::Cancelling);
        }
        const SftpState target = cancelling ? SftpState::Cancelling : (manager.idle() ? SftpState::Ready : SftpState::Busy);
        if (target != m_state.load() && acceptsRequests(m_state.load())) {
            setState(target);
        }
    };

    while (!stop.stop_requested()) {
        drainCommands(manager, jobs);
        if (m_closeWhenIdle.load() && manager.idle()) {
            break;  // graceful close: every transfer has been cancelled and cleaned up
        }
        std::optional<Request> request;
        {
            std::lock_guard lock(m_mutex);
            if (!m_requests.empty()) {
                request = std::move(m_requests.front());
                m_requests.pop_front();
            }
        }
        if (request) {
            processRequest(session, *request, stop);
            if (!connection.isConnected() && !stop.stop_requested()) {
                error = SftpError{SftpErrorKind::ConnectionLost, "The connection to the server was lost.", "session closed during a request"};
                break;
            }
            continue;
        }
        bool worked = false;
        if (!manager.idle()) {
            SftpError fatal;
            stepTransfers(session, manager, jobs, stop, fatal);
            worked = true;
            updateState();
            if (fatal) {
                error = fatal;
                break;
            }
        } else {
            updateState();
        }
        if (worked) {
            continue;
        }
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait_for(lock, stop, m_options.idleCheck, [&] { return !m_requests.empty() || !m_commands.empty(); });
        }
        if (stop.stop_requested()) {
            break;
        }
        // Idle: pick up a server-side disconnect even when the user does nothing, and keep NATs alive.
        if (peerClosed(connection) || !connection.isConnected()) {
            error = SftpError{SftpErrorKind::ConnectionLost, "The server closed the connection.", "detected while idle"};
            break;
        }
        if (m_config.keepalive.enabled && Clock::now() - lastKeepalive >= m_config.keepalive.interval) {
            lastKeepalive = Clock::now();
            (void)connection.sendKeepalive();
        }
    }

    // Leaving: every transfer ends in a final state, partial files are cleaned up where the connection allows it.
    const bool alive = connection.isConnected() && !error;
    for (auto& job : jobs) {
        job->abort(&session, alive);
        if (const auto* item = manager.find(job->id()); item != nullptr && !isFinal(item->progress.state)) {
            auto* m = manager.find(job->id());
            m->progress.bytesDone = job->done();
            if (error) {
                manager.fail(job->id(), error, job->keptPartial());
                manager.find(job->id())->progress.resume = job->resumeInfo();
            } else {
                manager.markCancelled(job->id(), job->keptPartial());
            }
            emitTransfer(manager, job->id());
        }
    }
    jobs.clear();
    for (TransferId id : manager.nonFinal()) {  // transfers that never started
        if (error) {
            manager.fail(id, error);
        } else {
            manager.cancel(id);
        }
        emitTransfer(manager, id);
    }
}
void SftpService::drainCommands(SftpTransferManager& manager, std::vector<std::unique_ptr<Job>>& jobs) {
    std::deque<Command> commands;
    {
        std::lock_guard lock(m_mutex);
        commands.swap(m_commands);
    }
    for (Command& c : commands) {
        switch (c.kind) {
            case Command::Kind::Submit: {
                auto r = manager.submit(std::move(c.request), std::move(c.name), c.id);
                if (std::holds_alternative<SftpError>(r)) {
                    TransferProgress p;
                    p.id = c.id;
                    p.state = TransferState::Failed;
                    p.error = std::get<SftpError>(r);
                    if (m_callbacks.onTransfer) {
                        m_callbacks.onTransfer(p);
                    }
                } else {
                    emitTransfer(manager, c.id);
                }
                break;
            }
            case Command::Kind::Cancel:
                if (manager.cancel(c.id)) {
                    ST_INFO(kLog, "transfer {} cancellation requested", c.id);
                    emitTransfer(manager, c.id);
                }
                break;
            case Command::Kind::CancelAll: {
                const auto affected = manager.cancelAll();
                if (!affected.empty() && acceptsRequests(m_state.load())) {
                    setState(SftpState::Cancelling);
                }
                for (TransferId id : affected) {
                    emitTransfer(manager, id);
                }
                break;
            }
            case Command::Kind::SetMax: manager.setMaxActive(c.value); break;
            case Command::Kind::Close:
                m_closeWhenIdle.store(true);
                {
                    const auto affected = manager.cancelAll();
                    if (!affected.empty() && acceptsRequests(m_state.load())) {
                        setState(SftpState::Cancelling);
                    }
                    for (TransferId id : affected) {
                        emitTransfer(manager, id);
                    }
                }
                break;
        }
    }
    (void)jobs;
}

void SftpService::emitTransfer(SftpTransferManager& manager, TransferId id) {
    if (const auto* item = manager.find(id); item != nullptr && m_callbacks.onTransfer) {
        m_callbacks.onTransfer(item->progress);
    }
}

void SftpService::stepTransfers(SftpSession& session, SftpTransferManager& manager, std::vector<std::unique_ptr<Job>>& jobs,
                                std::stop_token stop, SftpError& fatal) {
    for (TransferId id : manager.promote()) {
        jobs.push_back(std::make_unique<Job>(id, manager.find(id)->request, m_options.chunkBytes, *m_options.localFiles));
        emitTransfer(manager, id);
    }
    // Round-robin: every active job gets one chunk per turn.
    for (std::size_t i = 0; i < jobs.size() && !stop.stop_requested();) {
        Job& job = *jobs[i];
        auto* item = manager.find(job.id());
        if (item == nullptr) {
            jobs.erase(jobs.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (item->cancelRequested) {
            job.abort(&session, true);
            manager.update(job.id(), job.done(), job.total(), job.files(), job.skipped(), job.current(), 0, job.elapsed());
            manager.markCancelled(job.id(), job.keptPartial());
            ST_INFO(kLog, "transfer {} cancelled after {} bytes", job.id(), job.done());
            emitTransfer(manager, job.id());
            jobs.erase(jobs.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (!job.started()) {
            manager.markRunning(job.id());
            emitTransfer(manager, job.id());
        }
        std::uint64_t counted = 0;
        const Job::Result result = job.step(session, counted);
        m_bytes.fetch_add(counted);
        const bool due = job.progressDue(m_options.progressInterval);
        manager.update(job.id(), job.done(), job.total(), job.files(), job.skipped(), job.current(), job.rate(), job.elapsed());
        item->progress.resumedFrom = job.resumedFrom();
        item->progress.restarted = job.restarted();
        item->progress.permissionsLost = job.permissionsLost();
        if (result == Job::Result::Done) {
            ST_INFO(kLog, "transfer {} completed: {} bytes, {} files, {} skipped", job.id(), job.done(), job.files(), job.skipped());
            manager.complete(job.id());
            emitTransfer(manager, job.id());
            jobs.erase(jobs.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (result == Job::Result::Failed) {
            const SftpError error = job.error();
            ST_INFO(kLog, "transfer {} failed: {}", job.id(), toString(error.kind));
            job.abort(&session, error.kind != SftpErrorKind::ConnectionLost);
            manager.fail(job.id(), error, job.keptPartial());
            manager.find(job.id())->progress.resume = job.resumeInfo();
            emitTransfer(manager, job.id());
            jobs.erase(jobs.begin() + static_cast<std::ptrdiff_t>(i));
            if (error.kind == SftpErrorKind::ConnectionLost) {
                fatal = error;
                return;
            }
            continue;
        }
        if (due) {
            emitTransfer(manager, job.id());
        }
        ++i;
    }
}

// ----------------------------------------------------------------------------------------- requests

void SftpService::processRequest(SftpSession& session, const Request& r, std::stop_token stop) {
    SftpOperationResult out;
    out.path = r.path;
    switch (r.kind) {
        case Request::Kind::List: performList(session, r, stop); return;
        case Request::Kind::Stat: {
            out.kind = SftpOperationResult::Kind::Stat;
            auto v = session.stat(r.path, r.flag);
            if (std::holds_alternative<SftpFileInfo>(v)) {
                out.info = std::get<SftpFileInfo>(v);
            } else {
                out.error = std::get<SftpError>(v);
            }
            break;
        }
        case Request::Kind::Mkdir:
            out.kind = SftpOperationResult::Kind::MakeDirectory;
            out.error = session.makeDirectory(r.path, r.mode);
            break;
        case Request::Kind::Remove: {
            out.kind = SftpOperationResult::Kind::Remove;
            if (r.flag) {
                out.error = removeTree(session, r.path, 0, stop, r.id);
            } else {
                auto info = session.stat(r.path, false);
                if (std::holds_alternative<SftpError>(info)) {
                    out.error = std::get<SftpError>(info);
                } else {
                    out.error = std::get<SftpFileInfo>(info).type == SftpFileType::Directory ? session.removeDirectory(r.path)
                                                                                                : session.removeFile(r.path);
                }
            }
            break;
        }
        case Request::Kind::Rename:
            out.kind = SftpOperationResult::Kind::Rename;
            out.error = session.rename(r.path, r.path2);
            out.text = r.path2.str();
            break;
        case Request::Kind::Chmod:
            out.kind = SftpOperationResult::Kind::SetPermissions;
            out.error = session.setPermissions(r.path, r.mode);
            break;
        case Request::Kind::InstallPublicKey:
            out.kind = SftpOperationResult::Kind::InstallPublicKey;
            out.error = installPublicKey(session, r.text, out);
            break;
        case Request::Kind::Canonicalize: {
            out.kind = SftpOperationResult::Kind::Canonicalize;
            auto v = session.canonicalize(r.text);
            if (std::holds_alternative<SftpPath>(v)) {
                out.text = std::get<SftpPath>(v).str();
                out.path = std::get<SftpPath>(v);
            } else {
                out.error = std::get<SftpError>(v);
            }
            break;
        }
    }
    {
        std::lock_guard lock(m_mutex);
        m_cancelledRequests.erase(r.id);
    }
    if (m_callbacks.onResult) {
        m_callbacks.onResult(r.id, out);
    }
}

// ----------------------------------------------------------------------------- public key upload (Phase 12)

namespace {

/// Reads a whole remote file of at most `limit` bytes; nullopt with `error` set on failure or when it is larger.
std::optional<std::string> readSmallFile(SftpSession& session, const SftpPath& path, std::size_t limit, SftpError& error) {
    auto opened = session.openRead(path);
    if (std::holds_alternative<SftpError>(opened)) {
        error = std::get<SftpError>(opened);
        return std::nullopt;
    }
    auto& file = *std::get<std::unique_ptr<SftpSession::File>>(opened);
    std::string data;
    char buffer[16 * 1024];
    for (;;) {
        const long n = file.read(buffer, sizeof buffer, error);
        if (n < 0) return std::nullopt;
        if (n == 0) break;
        data.append(buffer, static_cast<std::size_t>(n));
        if (data.size() > limit) {
            error = SftpError{SftpErrorKind::Unsupported, path.str() + " is larger than " + std::to_string(limit / 1024) +
                                                              " KiB; it was left unchanged.", {}};
            return std::nullopt;
        }
    }
    error = file.close();
    if (error) return std::nullopt;
    return data;
}

SftpError writeAll(SftpSession::File& file, std::string_view bytes) {
    SftpError error;
    if (file.write(bytes.data(), bytes.size(), error) != static_cast<long>(bytes.size())) {
        return error ? error : SftpError{SftpErrorKind::RemoteIo, "The server did not accept the write.", {}};
    }
    return file.close();
}

}  // namespace

SftpError SftpService::installPublicKey(SftpSession& session, const std::string& line, SftpOperationResult& out) {
    const auto key = st::ssh::parsePublicKeyLine(line);
    if (!key) return SftpError{SftpErrorKind::InvalidPath, "This is not a valid OpenSSH public key line.", {}};
    auto home = session.canonicalize(".");
    if (std::holds_alternative<SftpError>(home)) return std::get<SftpError>(home);
    const auto dir = std::get<SftpPath>(home).child(".ssh");
    const auto path = dir ? dir->child("authorized_keys") : std::nullopt;
    if (!dir || !path) return SftpError{SftpErrorKind::InvalidPath, "The home folder's path is too long.", {}};
    out.path = *path;

    // ~/.ssh: create it (0700) when missing; otherwise it must be a folder (a link to one is followed, as sshd does).
    auto dirInfo = session.stat(*dir, true);
    if (std::holds_alternative<SftpError>(dirInfo)) {
        const SftpError e = std::get<SftpError>(dirInfo);
        if (e.kind != SftpErrorKind::NotFound) return e;
        if (SftpError made = session.makeDirectory(*dir, 0700)) return made;
        out.createdDirectory = true;
    } else if (std::get<SftpFileInfo>(dirInfo).type != SftpFileType::Directory) {
        return SftpError{SftpErrorKind::NotADirectory, dir->str() + " exists but is not a folder; nothing was changed.", {}};
    }

    // authorized_keys: create it (0600, exclusive) when missing ...
    auto fileInfo = session.stat(*path, true);
    if (std::holds_alternative<SftpError>(fileInfo)) {
        const SftpError e = std::get<SftpError>(fileInfo);
        if (e.kind != SftpErrorKind::NotFound) return e;
        auto created = session.openWrite(*path, true, 0600);
        if (std::holds_alternative<SftpError>(created)) {
            // Lost a race with another writer: fall through to the append path below.
            fileInfo = session.stat(*path, true);
            if (std::holds_alternative<SftpError>(fileInfo)) return std::get<SftpError>(created);
        } else {
            const auto plan = st::ssh::planAuthorizedKeysAppend({}, *key);
            if (SftpError w = writeAll(*std::get<std::unique_ptr<SftpSession::File>>(created), plan.append)) return w;
            out.createdFile = true;
            return {};
        }
    }
    // ... otherwise read it, and append only what is missing. Existing bytes are never rewritten.
    const SftpFileInfo& info = std::get<SftpFileInfo>(fileInfo);
    if (info.type != SftpFileType::Regular) {
        return SftpError{SftpErrorKind::Unsupported, path->str() + " is not a regular file; nothing was changed.", {}};
    }
    SftpError error;
    const auto existing = readSmallFile(session, *path, st::ssh::kMaxAuthorizedKeysSize, error);
    if (!existing) return error;
    const auto plan = st::ssh::planAuthorizedKeysAppend(*existing, *key);
    if (plan.alreadyPresent) {
        out.alreadyPresent = true;
        return {};
    }
    auto opened = session.openAppend(*path);
    if (std::holds_alternative<SftpError>(opened)) return std::get<SftpError>(opened);
    auto& file = *std::get<std::unique_ptr<SftpSession::File>>(opened);
    // With SSH_FXF_APPEND the server ignores the offset; a server that ignores the flag still writes at the end.
    if (!file.seek(existing->size())) return SftpError{SftpErrorKind::RemoteIo, "Could not move to the end of " + path->str() + ".", {}};
    if (SftpError w = writeAll(file, plan.append)) return w;

    // Check the result: the old bytes unchanged, the new line right after them.
    const auto after = readSmallFile(session, *path, st::ssh::kMaxAuthorizedKeysSize + plan.append.size(), error);
    if (!after) return error;
    if (after->size() < existing->size() + plan.append.size() || after->compare(0, existing->size(), *existing) != 0 ||
        after->compare(existing->size(), plan.append.size(), plan.append) != 0) {
        return SftpError{SftpErrorKind::RemoteIo,
                         path->str() + " changed while the key was being added. Please check the file.", {}};
    }
    if (info.permissions.known && (info.permissions.bits() & 022) != 0) {
        out.text = path->str() + " can be written by other accounts (" + info.permissions.octal() +
                   "); OpenSSH refuses to use a file that other accounts can change (StrictModes).";
    }
    return {};
}

void SftpService::performList(SftpSession& session, const Request& r, std::stop_token stop) {
    const auto finish = [&](std::vector<SftpFileInfo>&& entries, bool last, const SftpError& e) {
        if (m_callbacks.onDirectory) {
            m_callbacks.onDirectory(r.id, r.path, std::move(entries), last, e);
        }
    };
    auto opened = session.openDirectory(r.path);
    if (std::holds_alternative<SftpError>(opened)) {
        finish({}, true, std::get<SftpError>(opened));
        return;
    }
    auto& dir = std::get<std::unique_ptr<SftpSession::Directory>>(opened);
    std::vector<SftpFileInfo> chunk;
    chunk.reserve(m_options.listChunk);
    SftpError err;
    while (true) {
        if (stop.stop_requested() || requestCancelled(r.id)) {
            finish({}, true, SftpError{SftpErrorKind::Cancelled, "The listing was cancelled.", {}});
            break;
        }
        auto entry = dir->next(err);
        if (!entry) {
            finish(std::move(chunk), true, err);
            break;
        }
        chunk.push_back(std::move(*entry));
        if (chunk.size() >= m_options.listChunk) {
            finish(std::move(chunk), false, {});
            chunk = {};
            chunk.reserve(m_options.listChunk);
        }
    }
    {
        std::lock_guard lock(m_mutex);
        m_cancelledRequests.erase(r.id);
    }
    (void)dir->close();
}

SftpError SftpService::removeTree(SftpSession& session, const SftpPath& path, int depth, std::stop_token stop, RequestId id) {
    if (stop.stop_requested() || requestCancelled(id)) {
        return SftpError{SftpErrorKind::Cancelled, "The deletion was cancelled.", {}};
    }
    auto info = session.stat(path, false);  // lstat: a symlink is removed as a link, never followed
    if (std::holds_alternative<SftpError>(info)) {
        return std::get<SftpError>(info);
    }
    if (std::get<SftpFileInfo>(info).type != SftpFileType::Directory) {
        return session.removeFile(path);
    }
    if (depth > kMaxRemoveDepth) {
        return SftpError{SftpErrorKind::InvalidPath, "The folder tree is nested too deeply to delete.", {}};
    }
    auto opened = session.openDirectory(path);
    if (std::holds_alternative<SftpError>(opened)) {
        return std::get<SftpError>(opened);
    }
    std::vector<std::string> names;
    SftpError err;
    {
        auto& dir = std::get<std::unique_ptr<SftpSession::Directory>>(opened);
        while (auto entry = dir->next(err)) {
            names.push_back(entry->name);
        }
        if (err) {
            return err;
        }
    }  // directory handle closed before anything is deleted from it
    for (const std::string& name : names) {
        const auto child = path.child(name);
        if (!child) {
            return SftpError{SftpErrorKind::InvalidPath, "A name inside the folder cannot be handled safely; nothing more was deleted.", {}};
        }
        if (SftpError e = removeTree(session, *child, depth + 1, stop, id)) {
            return e;
        }
    }
    return session.removeDirectory(path);
}

}  // namespace st::sftp

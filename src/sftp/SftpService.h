#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "security/HostKeyStore.h"
#include "sftp/LocalFiles.h"
#include "sftp/SftpTransferManager.h"
#include "sftp/SftpTypes.h"
#include "ssh/SshConfig.h"
#include "ssh/SshInteraction.h"
#include "ssh/SshTypes.h"
#include "ssh/net/Net.h"

namespace st::ssh {
class SshConnection;
}

namespace st::sftp {

/// Result of a one-shot request other than a directory listing.
struct SftpOperationResult {
    enum class Kind { Stat, MakeDirectory, Remove, Rename, SetPermissions, Canonicalize, InstallPublicKey };
    Kind kind = Kind::Stat;
    SftpError error;
    SftpPath path;                      // the path the request was about
    std::optional<SftpFileInfo> info;   // Stat
    std::string text;                   // Canonicalize: the server's absolute path; InstallPublicKey: a warning or empty
    // InstallPublicKey (path = the authorized_keys file):
    bool alreadyPresent = false;        // the key was already authorized; nothing was written
    bool createdDirectory = false;      // ~/.ssh did not exist and was created (0700)
    bool createdFile = false;           // authorized_keys did not exist and was created (0600)
};

/// All callbacks run on the service's worker thread and must be quick and non-blocking (the Qt layer turns them into
/// queued GUI calls). They are never called after onFinished.
struct SftpCallbacks {
    std::function<void(SftpState)> onState;
    std::function<void(st::ssh::SshState)> onSshState;   // finer progress while Connecting
    std::function<void(const std::string&)> onNotice;
    /// Directory listing in bounded chunks. `last` marks the final chunk; `error` is set when the listing failed.
    std::function<void(RequestId, const SftpPath&, std::vector<SftpFileInfo>&&, bool last, const SftpError& error)> onDirectory;
    std::function<void(RequestId, const SftpOperationResult&)> onResult;
    /// Throttled progress and every state change of a transfer.
    std::function<void(const TransferProgress&)> onTransfer;
    /// Exactly once, last. Empty error = clean close requested by the user.
    std::function<void(const SftpError&)> onFinished;
};

struct SftpServiceOptions {
    int maxActiveTransfers = 2;                       // concurrent transfers (round-robin, one chunk each per turn)
    std::size_t maxQueuedRequests = 256;              // bounded request queue
    std::size_t maxQueuedTransfers = 1000;
    std::size_t listChunk = 500;                      // entries per onDirectory call
    std::size_t chunkBytes = 32 * 1024;               // one buffer of this size per active transfer, nothing larger
    std::chrono::milliseconds progressInterval{100};  // per-transfer progress throttle (~10 updates/s)
    std::chrono::milliseconds idleCheck{500};         // idle disconnect detection
    std::shared_ptr<LocalFiles> localFiles;           // access rights of downloaded files; null = the system's
};

/// One SFTP connection: a dedicated SSH connection (own TCP socket, own libssh session, own worker thread) that is
/// authenticated by the shared handshake code (same HostKeyStore, same policy, same authentication methods) and then
/// carries the "sftp" subsystem channel. It is independent of any terminal connection, so SFTP activity can neither
/// stall nor corrupt a terminal and closing either one never affects the other. See docs/sftp/architecture.md.
///
/// State machine: SftpState (Created -> Connecting -> StartingSubsystem -> Ready <-> Busy ...), illegal transitions are
/// rejected and logged.
///
/// Threading: every public method may be called from any thread and never blocks. A single worker thread is the only
/// user of the libssh session: it runs requests first (FIFO) and gives every active transfer one chunk per turn, so a
/// large transfer never delays a directory listing for more than one chunk. Cancellation is checked between chunks;
/// requestDisconnect() additionally shuts the socket down so a call stuck on a dead peer returns immediately.
/// Transfers copy through one bounded buffer per active transfer (SftpServiceOptions::chunkBytes): memory use does not
/// grow with file size.
class SftpService {
public:
    SftpService(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                std::shared_ptr<st::ssh::SshInteraction> interaction, SftpCallbacks callbacks, SftpServiceOptions options = {});
    ~SftpService();
    SftpService(const SftpService&) = delete;
    SftpService& operator=(const SftpService&) = delete;

    void start();
    /// Graceful close: cancels every transfer, lets the worker delete partial remote files, then disconnects. Does not wait;
    /// callers pair it with a timer that falls back to requestDisconnect().
    void close();
    /// Immediate: stops the worker at once and shuts the socket down. Does not wait.
    void requestDisconnect();
    bool waitForFinished(std::chrono::milliseconds timeout);
    [[nodiscard]] SftpState state() const noexcept { return m_state.load(); }
    [[nodiscard]] bool finished() const noexcept { return m_finished.load(); }
    [[nodiscard]] const st::ssh::SshSessionConfig& config() const noexcept { return m_config; }

    // ---- requests (results arrive through callbacks). NotConnected unless the session accepts requests; QueueFull when bounded.
    [[nodiscard]] std::variant<RequestId, SftpError> listDirectory(const SftpPath& path);
    [[nodiscard]] std::variant<RequestId, SftpError> stat(const SftpPath& path, bool followLinks = false);
    [[nodiscard]] std::variant<RequestId, SftpError> makeDirectory(const SftpPath& path, std::uint32_t mode = 0755);
    /// recursive=true deletes a directory tree (never following symlinks); false only removes a file/link/empty directory.
    [[nodiscard]] std::variant<RequestId, SftpError> remove(const SftpPath& path, bool recursive);
    [[nodiscard]] std::variant<RequestId, SftpError> rename(const SftpPath& from, const SftpPath& to);
    [[nodiscard]] std::variant<RequestId, SftpError> setPermissions(const SftpPath& path, std::uint32_t mode);
    /// "." resolves the login (home) directory.
    [[nodiscard]] std::variant<RequestId, SftpError> canonicalize(const std::string& path);
    /// Authorizes a public key for this login: appends `publicKeyLine` ("type base64 [comment]") to
    /// ~/.ssh/authorized_keys. Creates ~/.ssh (0700) and the file (0600) when missing, never replaces or rewrites the
    /// file (existing bytes stay as they are), and writes nothing when the key is already there. See docs/ssh/keys.md.
    [[nodiscard]] std::variant<RequestId, SftpError> installPublicKey(const std::string& publicKeyLine);
    void cancelRequest(RequestId id);

    // ---- transfers
    [[nodiscard]] std::variant<TransferId, SftpError> startTransfer(const TransferRequest& request);
    void cancelTransfer(TransferId id);
    void cancelAllTransfers();
    void setMaxActiveTransfers(int n);

    [[nodiscard]] std::uint64_t bytesTransferred() const noexcept { return m_bytes.load(); }

private:
    struct Request {
        enum class Kind { List, Stat, Mkdir, Remove, Rename, Chmod, Canonicalize, InstallPublicKey };
        Kind kind = Kind::List;
        RequestId id = 0;
        SftpPath path;
        SftpPath path2;
        std::string text;
        bool flag = false;
        std::uint32_t mode = 0;
    };
    struct Command {
        enum class Kind { Submit, Cancel, CancelAll, SetMax, Close } kind = Kind::Cancel;
        TransferId id = 0;
        TransferRequest request;
        std::string name;
        int value = 0;
    };
    class Job;  // one transfer's execution state (defined in the .cpp)

    void run(std::stop_token stop);
    void setState(SftpState next);
    void workerLoop(class SftpSession& session, st::ssh::SshConnection& connection, std::stop_token stop, SftpError& error);
    void processRequest(class SftpSession& session, const Request& request, std::stop_token stop);
    void performList(class SftpSession& session, const Request& request, std::stop_token stop);
    SftpError removeTree(class SftpSession& session, const SftpPath& path, int depth, std::stop_token stop, RequestId id);
    SftpError installPublicKey(class SftpSession& session, const std::string& line, SftpOperationResult& out);
    void drainCommands(SftpTransferManager& manager, std::vector<std::unique_ptr<Job>>& jobs);
    void stepTransfers(class SftpSession& session, SftpTransferManager& manager, std::vector<std::unique_ptr<Job>>& jobs,
                       std::stop_token stop, SftpError& fatal);
    void emitTransfer(SftpTransferManager& manager, TransferId id);
    [[nodiscard]] bool requestCancelled(RequestId id);
    [[nodiscard]] std::variant<RequestId, SftpError> enqueue(Request request);
    void notice(const std::string& text);
    void shutdownSocket() noexcept;

    const st::ssh::SshSessionConfig m_config;
    std::shared_ptr<st::security::HostKeyStore> m_hostKeys;
    std::shared_ptr<st::ssh::SshInteraction> m_interaction;
    SftpCallbacks m_callbacks;
    SftpServiceOptions m_options;

    std::atomic<SftpState> m_state{SftpState::Created};
    std::atomic<bool> m_finished{false};
    std::atomic<std::uint64_t> m_bytes{0};
    std::atomic<bool> m_closeWhenIdle{false};
    std::atomic<std::uint64_t> m_nextRequest{1};
    std::atomic<std::uint64_t> m_nextTransfer{1};

    st::ssh::net::SocketWaiter m_waiter;
    std::stop_source m_stopSource;
    std::jthread m_thread;
    std::mutex m_doneMutex;
    std::condition_variable m_doneCv;

    std::mutex m_mutex;                    // guards the queues below
    std::condition_variable_any m_cv;
    std::deque<Request> m_requests;
    std::deque<Command> m_commands;
    std::set<RequestId> m_cancelledRequests;
    std::size_t m_queuedTransferCount = 0;

    std::mutex m_fdMutex;
    std::intptr_t m_fd = -1;  // the connection's socket while it is valid, so disconnect can shut it down from any thread
};

}  // namespace st::sftp

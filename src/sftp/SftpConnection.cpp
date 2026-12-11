#include "sftp/SftpConnection.h"

#include <QMetaObject>

#include "common/Logger.h"
#include "ssh/SshTransport.h"

namespace st::sftp {

namespace {
constexpr const char* kLog = "sftp";
constexpr int kGracefulCloseMs = 3000;
}  // namespace

SftpConnection::SftpConnection(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                               SftpServiceOptions options, QObject* parent)
    : QObject(parent),
      m_config(std::move(config)),
      m_hostKeys(std::move(hostKeys)),
      m_interaction(std::make_shared<st::ssh::QtInteraction>()),
      m_options(options) {
    qRegisterMetaType<st::sftp::SftpState>();
    qRegisterMetaType<st::sftp::SftpPath>();
    qRegisterMetaType<st::sftp::SftpError>();
    qRegisterMetaType<st::sftp::SftpOperationResult>();
    qRegisterMetaType<st::sftp::TransferProgress>();
    qRegisterMetaType<std::vector<st::sftp::SftpFileInfo>>();
    qRegisterMetaType<st::ssh::SshState>();
    m_closeTimer.setSingleShot(true);
    m_closeTimer.setInterval(kGracefulCloseMs);
    connect(&m_closeTimer, &QTimer::timeout, this, [this] {
        if (!m_finished) {
            ST_WARN(kLog, "graceful SFTP close timed out; disconnecting immediately");
            abort();
        }
    });
}

SftpConnection::~SftpConnection() {
    // Joins the worker. Callbacks that fire during the join only post events to this object, which Qt discards.
    if (m_service) {
        m_service->requestDisconnect();
        m_service.reset();
    }
}

void SftpConnection::setHopCredentials(std::size_t hopIndex, st::security::SecureString password, st::security::SecureString passphrase) {
    m_interaction->setHopCredentials(hopIndex, std::move(password), std::move(passphrase));
}

void SftpConnection::setCredentials(st::security::SecureString password, st::security::SecureString passphrase) {
    m_interaction->setCredentials(std::move(password), std::move(passphrase));
}

template <class Fn>
void SftpConnection::post(Fn&& fn) {
    QMetaObject::invokeMethod(this, std::forward<Fn>(fn), Qt::QueuedConnection);
}

void SftpConnection::open() {
    if (m_opened) {
        return;  // single use
    }
    if (auto problem = st::ssh::validate(m_config)) {
        m_lastError = SftpError{SftpErrorKind::ConnectFailed, *problem, {}};
        m_state = SftpState::Failed;
        m_finished = true;
        m_opened = true;
        post([this] {
            emit stateChanged(SftpState::Failed);
            emit finished(m_lastError);
        });
        return;
    }
    m_opened = true;
    SftpCallbacks cb;
    cb.onState = [this](SftpState s) {
        post([this, s] {
            m_state = s;
            emit stateChanged(s);
        });
    };
    cb.onSshState = [this](st::ssh::SshState s) { post([this, s] { emit sshStateChanged(s); }); };
    cb.onNotice = [this](const std::string& t) {
        const QString text = QString::fromUtf8(t.data(), static_cast<qsizetype>(t.size()));
        post([this, text] { emit notice(text); });
    };
    cb.onDirectory = [this](RequestId id, const SftpPath& path, std::vector<SftpFileInfo>&& entries, bool last, const SftpError& e) {
        post([this, id, path, entries = std::move(entries), last, e] { emit directoryChunk(id, path, entries, last, e); });
    };
    cb.onResult = [this](RequestId id, const SftpOperationResult& r) { post([this, id, r] { emit operationFinished(id, r); }); };
    cb.onTransfer = [this](const TransferProgress& p) { post([this, p] { emit transferChanged(p); }); };
    cb.onFinished = [this](const SftpError& e) {
        post([this, e] {
            m_finished = true;
            m_lastError = e;
            m_closeTimer.stop();
            emit finished(e);
        });
    };
    m_service = std::make_unique<SftpService>(m_config, m_hostKeys, m_interaction, std::move(cb), m_options);
    ST_INFO(kLog, "opening SFTP connection to {}", st::ssh::displayName(m_config));
    m_service->start();
}

void SftpConnection::close() {
    if (!m_service || m_finished) {
        return;
    }
    m_service->close();
    m_closeTimer.start();
}

void SftpConnection::abort() {
    if (m_service) {
        m_service->requestDisconnect();
    }
}

bool SftpConnection::waitForStopped(int milliseconds) {
    return !m_service || m_service->waitForFinished(std::chrono::milliseconds(milliseconds));
}

RequestId SftpConnection::unwrap(const std::variant<RequestId, SftpError>& r) {
    if (std::holds_alternative<SftpError>(r)) {
        emit operationRefused(std::get<SftpError>(r));
        return 0;
    }
    return std::get<RequestId>(r);
}

#define ST_SFTP_REQUIRE_SERVICE()                                                                      \
    if (!m_service) {                                                                                   \
        emit operationRefused(SftpError{SftpErrorKind::NotConnected, "The SFTP session is not connected.", {}}); \
        return 0;                                                                                       \
    }

RequestId SftpConnection::list(const SftpPath& path) {
    ST_SFTP_REQUIRE_SERVICE();
    return unwrap(m_service->listDirectory(path));
}
RequestId SftpConnection::stat(const SftpPath& path, bool followLinks) {
    ST_SFTP_REQUIRE_SERVICE();
    return unwrap(m_service->stat(path, followLinks));
}
RequestId SftpConnection::makeDirectory(const SftpPath& path) {
    ST_SFTP_REQUIRE_SERVICE();
    return unwrap(m_service->makeDirectory(path));
}
RequestId SftpConnection::remove(const SftpPath& path, bool recursive) {
    ST_SFTP_REQUIRE_SERVICE();
    return unwrap(m_service->remove(path, recursive));
}
RequestId SftpConnection::rename(const SftpPath& from, const SftpPath& to) {
    ST_SFTP_REQUIRE_SERVICE();
    return unwrap(m_service->rename(from, to));
}
RequestId SftpConnection::setPermissions(const SftpPath& path, std::uint32_t mode) {
    ST_SFTP_REQUIRE_SERVICE();
    return unwrap(m_service->setPermissions(path, mode));
}
RequestId SftpConnection::canonicalize(const QString& path) {
    ST_SFTP_REQUIRE_SERVICE();
    return unwrap(m_service->canonicalize(path.toStdString()));
}
RequestId SftpConnection::installPublicKey(const QString& publicKeyLine) {
    ST_SFTP_REQUIRE_SERVICE();
    return unwrap(m_service->installPublicKey(publicKeyLine.toStdString()));
}
void SftpConnection::cancelRequest(RequestId id) {
    if (m_service) {
        m_service->cancelRequest(id);
    }
}

TransferId SftpConnection::submit(const TransferRequest& request) {
    ST_SFTP_REQUIRE_SERVICE();
    auto id = m_service->startTransfer(request);
    if (std::holds_alternative<SftpError>(id)) {
        emit operationRefused(std::get<SftpError>(id));
        return 0;
    }
    return std::get<TransferId>(id);
}

TransferId SftpConnection::upload(const QString& localPath, const SftpPath& remotePath, bool isDirectory, ConflictPolicy policy) {
    ST_SFTP_REQUIRE_SERVICE();
    TransferRequest r;
    r.direction = TransferDirection::Upload;
    r.localPath = localPath.toStdString();
    r.remotePath = remotePath;
    r.isDirectory = isDirectory;
    r.conflict = policy;
    auto id = m_service->startTransfer(r);
    if (std::holds_alternative<SftpError>(id)) {
        emit operationRefused(std::get<SftpError>(id));
        return 0;
    }
    return std::get<TransferId>(id);
}

TransferId SftpConnection::download(const SftpPath& remotePath, const QString& localPath, bool isDirectory, ConflictPolicy policy) {
    ST_SFTP_REQUIRE_SERVICE();
    TransferRequest r;
    r.direction = TransferDirection::Download;
    r.localPath = localPath.toStdString();
    r.remotePath = remotePath;
    r.isDirectory = isDirectory;
    r.conflict = policy;
    auto id = m_service->startTransfer(r);
    if (std::holds_alternative<SftpError>(id)) {
        emit operationRefused(std::get<SftpError>(id));
        return 0;
    }
    return std::get<TransferId>(id);
}

void SftpConnection::cancelTransfer(TransferId id) {
    if (m_service) {
        m_service->cancelTransfer(id);
    }
}
void SftpConnection::cancelAllTransfers() {
    if (m_service) {
        m_service->cancelAllTransfers();
    }
}
void SftpConnection::setMaxActiveTransfers(int n) {
    if (m_service) {
        m_service->setMaxActiveTransfers(n);
    }
}

}  // namespace st::sftp

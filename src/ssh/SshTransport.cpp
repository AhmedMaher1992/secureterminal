#include "ssh/SshTransport.h"

#include <QMetaObject>
#include <algorithm>
#include <condition_variable>
#include <map>
#include <variant>

#include "common/Logger.h"

namespace st::ssh {

using st::terminal::TransportState;

namespace {
constexpr const char* kLog = "ssh";
constexpr std::chrono::milliseconds kResizeCoalesce{30};

QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
}  // namespace

SshTransport::SshTransport(SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys, QObject* parent)
    : st::terminal::TerminalTransport(parent),
      m_config(std::move(config)),
      m_hostKeys(std::move(hostKeys)),
      m_interaction(std::make_shared<QtInteraction>()) {
    connect(m_interaction.get(), &QtInteraction::hostKeyDecisionRequested, this, &SshTransport::hostKeyDecisionRequested);
    connect(m_interaction.get(), &QtInteraction::passwordRequested, this, &SshTransport::passwordRequested);
    connect(m_interaction.get(), &QtInteraction::passphraseRequested, this, &SshTransport::passphraseRequested);
    connect(m_interaction.get(), &QtInteraction::keyboardInteractiveRequested, this, &SshTransport::keyboardInteractiveRequested);
    qRegisterMetaType<st::ssh::SshState>();
    qRegisterMetaType<st::ssh::HostKeyPrompt>();
    m_size = {m_config.columns, m_config.rows};
    m_resizeTimer.setSingleShot(true);
    m_resizeTimer.setInterval(kResizeCoalesce);
    connect(&m_resizeTimer, &QTimer::timeout, this, [this] {
        if (m_resizeDirty) {
            applyResize();
            m_resizeTimer.start();
        }
    });
}

SshTransport::~SshTransport() {
    // Joins the worker. Callbacks that fire during the join only post events to this object,
    // which Qt discards when it is destroyed.
    if (m_session) {
        m_session->requestDisconnect();
        m_session.reset();
    }
}

void SshTransport::setHopCredentials(std::size_t hopIndex, st::security::SecureString password, st::security::SecureString keyPassphrase) {
    m_interaction->setHopCredentials(hopIndex, std::move(password), std::move(keyPassphrase));
}

void SshTransport::setCredentials(st::security::SecureString password, st::security::SecureString keyPassphrase) {
    m_interaction->setCredentials(std::move(password), std::move(keyPassphrase));
}

void SshTransport::setTransportState(TransportState state) {
    if (m_state != state) {
        m_state = state;
        emit stateChanged(state);
    }
}

void SshTransport::open() {
    if (m_state != TransportState::Closed && m_state != TransportState::Failed) {
        return;
    }
    if (auto invalid = validate(m_config)) {
        m_lastError = SshError{SshErrorKind::InvalidConfiguration, *invalid, {}};
        setTransportState(TransportState::Failed);
        emit connectionFailed(static_cast<int>(SshErrorKind::InvalidConfiguration), q(*invalid));
        emit errorOccurred(q(*invalid));
        return;
    }
    if (m_session) {
        m_session->requestDisconnect();
        m_session.reset();
    }
    ++m_generation;
    m_closeRequested = false;
    m_lastError.reset();
    m_exitStatus.reset();
    m_finishPending = false;
    m_inputOverflowReported = false;
    {
        std::lock_guard lock(m_stageMutex);
        m_staging.clear();
        m_drainPosted = false;
        m_readPausedByStaging = false;
    }

    SshSessionConfig cfg = m_config;
    cfg.columns = static_cast<std::uint16_t>(std::min<unsigned>(m_size.columns, 65535));
    cfg.rows = static_cast<std::uint16_t>(std::min<unsigned>(m_size.rows, 65535));
    const quint64 gen = m_generation;

    SshSessionCallbacks cb;
    cb.onState = [this, gen](SshState s) {
        QMetaObject::invokeMethod(this, [this, gen, s] { handleState(gen, s); }, Qt::QueuedConnection);
    };
    cb.onOutput = [this](const char* data, std::size_t size) { onOutputFromWorker(data, size); };
    cb.onNotice = [this](const std::string& text) {
        const QString message = q(text);
        QMetaObject::invokeMethod(this, [this, message] { emit notice(message); }, Qt::QueuedConnection);
    };
    cb.onAgentForwarding = [this, gen](bool active, int channels, std::uint64_t requests) {
        QMetaObject::invokeMethod(this, [this, gen, active, channels, requests] {
            if (gen == m_generation) emit agentForwardingChanged(active, channels, static_cast<quint64>(requests));
        }, Qt::QueuedConnection);
    };
    cb.onEnvironmentRefused = [this, gen](const std::vector<std::string>& names) {
        QStringList list;
        for (const auto& n : names) list << q(n);
        QMetaObject::invokeMethod(this, [this, gen, list] {
            if (gen == m_generation) emit environmentRefused(list);
        }, Qt::QueuedConnection);
    };
    cb.onFinished = [this, gen](const SshError& error, std::optional<int> status) {
        QMetaObject::invokeMethod(this, [this, gen, error, status] { handleFinished(gen, error, status); }, Qt::QueuedConnection);
    };

    m_session = std::make_unique<SshSession>(std::move(cfg), m_hostKeys, m_interaction, std::move(cb));
    ST_INFO(kLog, "opening SSH session to {}", displayName(m_config));
    setTransportState(TransportState::Connecting);
    m_session->start();
}

void SshTransport::close() {
    if (m_state == TransportState::Connecting || m_state == TransportState::Open) {
        m_closeRequested = true;
        setTransportState(TransportState::Closing);
        if (m_session) {
            m_session->requestDisconnect();
        }
    }
}

bool SshTransport::waitForStopped(int milliseconds) {
    return !m_session || m_session->waitForFinished(std::chrono::milliseconds(std::max(milliseconds, 0)));
}

std::uint64_t SshTransport::bytesReceived() const noexcept { return m_session ? m_session->bytesReceived() : 0; }

void SshTransport::write(const QByteArray& data) {
    if (data.isEmpty() || !m_session || m_state == TransportState::Closed || m_state == TransportState::Failed) {
        return;
    }
    if (!m_session->write(data.constData(), static_cast<std::size_t>(data.size())) && !m_inputOverflowReported &&
        m_state == TransportState::Open) {
        m_inputOverflowReported = true;
        emit errorOccurred(tr("Input was dropped: the connection is not accepting input."));
    }
}

std::size_t SshTransport::pendingWrite() const { return m_session ? m_session->pendingInput() : 0; }

std::size_t SshTransport::discardPendingWrite() { return m_session ? m_session->discardPendingInput() : 0; }

void SshTransport::resize(st::terminal::TerminalSize size) {
    if (size.columns == 0 || size.rows == 0) {
        return;
    }
    m_size = size;
    m_resizeDirty = true;
    if (!m_session || m_state == TransportState::Closed || m_state == TransportState::Failed) {
        return;  // remembered for open()
    }
    if (!m_resizeTimer.isActive()) {
        applyResize();  // leading edge: the first change goes out immediately
        m_resizeTimer.start();
    }
}

void SshTransport::applyResize() {
    m_resizeDirty = false;
    ++m_resizeCalls;
    m_session->resize(static_cast<std::uint16_t>(std::min<unsigned>(m_size.columns, 65535)),
                      static_cast<std::uint16_t>(std::min<unsigned>(m_size.rows, 65535)));
}

void SshTransport::handleState(quint64 generation, SshState state) {
    if (generation != m_generation) {
        return;
    }
    m_sshState = state;
    emit sshStateChanged(state);
    switch (state) {
        case SshState::Connecting:
        case SshState::TransportEstablished:
        case SshState::KeyExchange:
        case SshState::HostKeyVerification:
        case SshState::Authenticating:
        case SshState::Authenticated:
        case SshState::ChannelOpening:
            if (m_state == TransportState::Closed) {
                setTransportState(TransportState::Connecting);
            }
            break;
        case SshState::Running:
            if (m_state != TransportState::Closing) {
                setTransportState(TransportState::Open);
            }
            break;
        case SshState::Closing:
            if (m_state != TransportState::Failed) {
                setTransportState(TransportState::Closing);
            }
            break;
        case SshState::Disconnected:
            break;  // reported through handleFinished() after the last output
    }
}

void SshTransport::handleFinished(quint64 generation, const SshError& error, std::optional<int> exitStatus) {
    if (generation != m_generation) {
        return;
    }
    m_finishPending = true;
    m_pendingError = error;
    m_pendingExit = exitStatus;
    drain();
}

void SshTransport::onOutputFromWorker(const char* data, std::size_t size) {
    bool pauseReads = false;
    bool post = false;
    {
        std::lock_guard lock(m_stageMutex);
        m_staging.append(data, size);
        if (m_staging.size() >= kStagingHighWater && !m_readPausedByStaging) {
            m_readPausedByStaging = true;
            pauseReads = true;
        }
        if (!m_drainPosted) {
            m_drainPosted = true;
            post = true;
        }
    }
    if (pauseReads && m_session) {
        m_session->setReadPaused(true);
    }
    if (post) {
        QMetaObject::invokeMethod(this, [this] { drain(); }, Qt::QueuedConnection);
    }
}

void SshTransport::setOutputPaused(bool paused) {
    m_sessionPaused = paused;
    if (!paused) {
        drain();
    }
}

void SshTransport::drain() {
    if (m_sessionPaused) {
        return;  // the terminal is behind; output stays staged and the worker throttled
    }
    QByteArray out;
    bool resumeReads = false;
    {
        std::lock_guard lock(m_stageMutex);
        if (!m_staging.empty()) {
            out = QByteArray(m_staging.data(), static_cast<qsizetype>(m_staging.size()));
            m_staging.clear();
        }
        m_drainPosted = false;
        if (m_readPausedByStaging) {
            m_readPausedByStaging = false;
            resumeReads = true;
        }
    }
    if (resumeReads && m_session) {
        m_session->setReadPaused(false);
    }
    if (!out.isEmpty()) {
        emit dataReceived(out);
    }
    if (!m_finishPending) {
        return;
    }
    m_finishPending = false;
    m_exitStatus = m_pendingExit;
    const bool failed = m_pendingError && !(m_closeRequested && m_pendingError.kind == SshErrorKind::Cancelled) && !m_closeRequested;
    if (failed) {
        m_lastError = m_pendingError;
        ST_ERROR(kLog, "connection failed: {} ({})", toString(m_pendingError.kind), m_pendingError.describe());
        setTransportState(TransportState::Failed);
        const QString message = q(m_pendingError.describe());
        emit connectionFailed(static_cast<int>(m_pendingError.kind), message);
        emit errorOccurred(message);
    } else {
        setTransportState(TransportState::Closed);
        emit disconnected(m_exitStatus.value_or(-1));
    }
}

void SshTransport::answerHostKey(quint64 id, HostKeyDecision decision) { m_interaction->answerHostKey(id, decision); }

void SshTransport::answerSecret(quint64 id, std::optional<st::security::SecureString> secret) {
    m_interaction->answerSecret(id, std::move(secret));
}

void SshTransport::answerKeyboardInteractive(quint64 id, std::optional<std::vector<st::security::SecureString>> answers) {
    m_interaction->answerKeyboardInteractive(id, std::move(answers));
}

}  // namespace st::ssh

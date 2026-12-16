#include "shell/LocalShellTransport.h"

#include <QMetaObject>
#include <algorithm>

#include "common/Logger.h"
#include "platform/windows/ConPtySession.h"
#include "platform/windows/WinError.h"
#include "shell/CommandLine.h"

#include <windows.h>

namespace st::shell {

using st::platform::win::ConPtyCallbacks;
using st::platform::win::ConPtyOptions;
using st::platform::win::ConPtySession;
using st::terminal::TransportState;

namespace {

constexpr int kResizeCoalesceMs = 30;

std::wstring homeDirectory() {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = ::GetEnvironmentVariableW(L"USERPROFILE", buf, static_cast<DWORD>(std::size(buf)));
    return n > 0 && n < std::size(buf) ? std::wstring(buf, n) : std::wstring();
}

bool isDirectory(const std::wstring& path) {
    const DWORD a = ::GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::vector<EnvVar> currentEnvironment() {
    LPWCH block = ::GetEnvironmentStringsW();
    std::vector<EnvVar> vars = parseEnvironmentBlock(block);
    if (block != nullptr) {
        ::FreeEnvironmentStringsW(block);
    }
    return vars;
}

}  // namespace

LocalShellTransport::LocalShellTransport(LocalShellConfig config, QObject* parent)
    : TerminalTransport(parent), m_config(std::move(config)), m_session(std::make_unique<ConPtySession>()) {
    m_sessionPtr = m_session.get();
    m_size = st::terminal::TerminalSize{m_config.columns, m_config.rows};
    m_resizeTimer.setSingleShot(true);
    m_resizeTimer.setInterval(kResizeCoalesceMs);
    connect(&m_resizeTimer, &QTimer::timeout, this, [this] {
        if (m_resizeDirty) {
            applyResize();
            m_resizeTimer.start();  // keep coalescing while resizes keep arriving
        }
    });
}

LocalShellTransport::~LocalShellTransport() {
    // Kill first so joining the I/O thread is fast; callbacks that fire during
    // the join only post events to this object, which Qt discards.
    m_session->kill();
    m_session.reset();
}

void LocalShellTransport::setState(TransportState state) {
    if (m_state != state) {
        m_state = state;
        emit stateChanged(state);
    }
}

void LocalShellTransport::fail(const QString& message) {
    m_lastError = message;
    ST_ERROR("localshell", "{}", message.toStdString());
    setState(TransportState::Failed);
    emit errorOccurred(message);
}

void LocalShellTransport::open() {
    if (m_state != TransportState::Closed || m_exitCode.has_value()) {
        return;  // a session object runs one process; create a new transport to restart
    }
    if (!ConPtySession::isSupported()) {
        fail(tr("Local terminals need the Windows Pseudoconsole API (Windows 10 version 1809 or later)."));
        return;
    }
    setState(TransportState::Connecting);

    const ResolvedDirectory dir =
        resolveWorkingDirectory(m_config.workingDirectoryMode, m_config.workingDirectory, homeDirectory(), isDirectory);
    if (!dir.warning.empty()) {
        emit warning(QString::fromStdWString(dir.warning));
    }

    const std::vector<std::wstring> args = m_config.arguments.value_or(m_config.shell.defaultArguments);
    const CommandLineResult cl = buildCommandLine(m_config.shell.executablePath, args);
    if (!cl.ok) {
        fail(tr("Cannot build the shell command line: %1").arg(QString::fromStdString(cl.error)));
        return;
    }

    std::vector<EnvOverride> overrides = m_config.environment;
    if (m_config.advertiseTrueColor) {
        overrides.insert(overrides.begin(), EnvOverride{L"COLORTERM", std::wstring(L"truecolor")});
    }
    EnvironmentResult env = buildEnvironmentBlock(currentEnvironment(), overrides);
    if (!env.ok) {
        fail(tr("Invalid environment configuration: %1").arg(QString::fromStdString(env.error)));
        return;
    }

    ConPtyOptions options;
    options.applicationName = m_config.shell.executablePath;
    options.commandLine = cl.commandLine;
    options.workingDirectory = dir.path;
    options.environment = std::move(env.block);
    options.columns = static_cast<short>(std::min<unsigned>(m_size.columns, 32767));
    options.rows = static_cast<short>(std::min<unsigned>(m_size.rows, 32767));
    options.preferPassthrough = m_config.preferPassthrough;

    // Callbacks run on the I/O thread; they only stage data or post to the GUI thread.
    ConPtyCallbacks cb;
    cb.onStarted = [this](unsigned long pid) {
        QMetaObject::invokeMethod(this, [this, pid] {
            m_pid = static_cast<quint32>(pid);
            if (m_state == TransportState::Connecting) {
                setState(TransportState::Open);
            }
            emit started(m_pid);
        }, Qt::QueuedConnection);
    };
    cb.onStartFailed = [this](const st::platform::win::WinError& e) {
        const QString msg = tr("Could not start the shell: %1").arg(QString::fromStdString(e.describe()));
        QMetaObject::invokeMethod(this, [this, msg] { fail(msg); }, Qt::QueuedConnection);
    };
    cb.onOutput = [this](const char* data, std::size_t size) { onOutputFromIoThread(data, size); };
    cb.onIoError = [this](const st::platform::win::WinError& e) {
        const QString msg = QString::fromStdString(e.describe());
        QMetaObject::invokeMethod(this, [this, msg] {
            m_lastError = msg;
            emit errorOccurred(msg);
        }, Qt::QueuedConnection);
    };
    cb.onFinished = [this](unsigned long code) {
        QMetaObject::invokeMethod(this, [this, code] {
            m_pendingExitCode = static_cast<quint32>(code);
            m_exitPending = true;
            drain();  // delivers any remaining output, then reports the exit
        }, Qt::QueuedConnection);
    };

    ST_INFO("localshell", "starting '{}' ({} argument(s), cwd {})", st::platform::win::wideToUtf8(m_config.shell.executablePath),
            args.size(), dir.path.empty() ? "inherited" : "set");
    m_session->start(std::move(options), std::move(cb));
}

void LocalShellTransport::close() {
    if (m_state == TransportState::Open || m_state == TransportState::Connecting) {
        setState(TransportState::Closing);
        m_session->requestStop();
    }
}

void LocalShellTransport::kill() { m_session->kill(); }

bool LocalShellTransport::passthroughActive() const noexcept { return m_session && m_session->passthroughActive(); }

bool LocalShellTransport::waitForStopped(int milliseconds) {
    return m_session->waitForFinished(static_cast<unsigned>(std::max(milliseconds, 0)));
}

void LocalShellTransport::write(const QByteArray& data) {
    if (data.isEmpty() || m_state == TransportState::Closed || m_state == TransportState::Failed) {
        return;
    }
    if (!m_session->write(data.constData(), static_cast<std::size_t>(data.size())) && !m_inputOverflowReported &&
        m_state == TransportState::Open) {
        m_inputOverflowReported = true;
        emit errorOccurred(tr("Input was dropped: the shell is not accepting input."));
    }
}

std::size_t LocalShellTransport::pendingWrite() const { return m_session ? m_session->pendingInput() : 0; }

std::size_t LocalShellTransport::discardPendingInput() { return m_session ? m_session->discardPendingInput() : 0; }

void LocalShellTransport::resize(st::terminal::TerminalSize size) {
    if (size.columns == 0 || size.rows == 0) {
        return;
    }
    m_size = size;
    m_resizeDirty = true;
    if (m_state == TransportState::Closed || m_state == TransportState::Failed) {
        return;  // remembered for open()
    }
    if (!m_resizeTimer.isActive()) {
        applyResize();  // leading edge: the first change is applied immediately
        m_resizeTimer.start();
    }
}

void LocalShellTransport::applyResize() {
    m_resizeDirty = false;
    ++m_resizeCalls;
    if (auto err = m_session->resize(static_cast<short>(std::min<unsigned>(m_size.columns, 32767)),
                                     static_cast<short>(std::min<unsigned>(m_size.rows, 32767)))) {
        const QString msg = QString::fromStdString(err->describe());
        m_lastError = msg;
        emit errorOccurred(msg);
    }
}

void LocalShellTransport::onOutputFromIoThread(const char* data, std::size_t size) {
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
    if (pauseReads) {
        m_sessionPtr->setReadPaused(true);
    }
    if (post) {
        QMetaObject::invokeMethod(this, [this] { drain(); }, Qt::QueuedConnection);
    }
}

void LocalShellTransport::setOutputPaused(bool paused) {
    m_sessionPaused = paused;
    if (!paused) {
        drain();
    }
}

void LocalShellTransport::drain() {
    if (m_sessionPaused) {
        return;  // the terminal is behind; output stays staged (and the I/O thread throttled)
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
    if (resumeReads) {
        m_sessionPtr->setReadPaused(false);
    }
    if (!out.isEmpty()) {
        emit dataReceived(out);
    }
    if (m_exitPending) {
        m_exitPending = false;
        m_exitCode = m_pendingExitCode;
        ST_INFO("localshell", "shell exited with code {}", m_pendingExitCode);
        if (m_state != TransportState::Failed) {
            setState(TransportState::Closed);
        }
        emit exited(m_pendingExitCode);
    }
}

}  // namespace st::shell

#include "ui/ActiveTerminal.h"

#include "conn/StreamTransport.h"
#include "conn/TelnetTransport.h"

#include <QCoreApplication>
#include <QDir>
#include <QLocale>
#include <QDir>
#include <algorithm>
#include <cwchar>
#include <QEvent>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTimer>

#include "common/Logger.h"
#include "security/HostKeyStore.h"
#include "shell/LocalShellTransport.h"
#include "terminal/LogFileName.h"
#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "sessions/Escapes.h"
#include "ui/TextFileIo.h"
#include "ui/TerminalTransfer.h"
#include "ui/ShortcutRegistry.h"
#include "ui/terminal/TerminalFont.h"
#include "ui/terminal/TerminalPalette.h"
#include "ui/terminal/TerminalView.h"
#ifdef ST_HAVE_SSH
#include "ssh/SshTransport.h"
#include "ui/SshDialogs.h"
#endif

namespace st::ui {

TerminalPalette paletteFor(const st::sessions::TerminalProfile& profile) {
    using st::sessions::ColorScheme;
    switch (profile.colorScheme) {
        case ColorScheme::Dark: return TerminalPalette::dark();
        case ColorScheme::Light: return TerminalPalette::light();
        case ColorScheme::SolarizedDark: return TerminalPalette::solarizedDark();
        case ColorScheme::SolarizedLight: return TerminalPalette::solarizedLight();
        case ColorScheme::HighContrast: return TerminalPalette::highContrast();
        case ColorScheme::Custom:
            if (const auto colors = st::sessions::parseCustomPalette(profile.customPalette)) return TerminalPalette::fromCustom(*colors);
            return TerminalPalette::dark();  // validation prevents this; never show an unreadable palette
    }
    return TerminalPalette::dark();
}

using st::terminal::TerminalSession;
using st::terminal::TerminalTransport;
using st::terminal::TransportState;
using st::workspace::PaneStatus;

ActiveTerminal::ActiveTerminal(st::workspace::PaneId pane, const st::sessions::TerminalProfile& profile, QObject* parent)
    : QObject(parent), m_pane(pane), m_profile(profile) {
    st::term::TerminalConfig engine;
    engine.scrollbackLines = static_cast<std::size_t>(profile.scrollbackLines);
    m_session = std::make_unique<TerminalSession>(engine);
    m_transfer = std::make_unique<TerminalTransfer>(m_session.get());
    m_send = std::make_unique<SendQueue>(SendQueue::Rules{
        [this]() -> std::optional<QString> {
            if (m_sendRefusal) {
                if (auto why = m_sendRefusal()) return why;
            }
            if (!st::workspace::isLive(m_status) || m_transport == nullptr) return tr("the session is not connected");
            if (m_session->inputBlocked()) return tr("a file transfer is running");
            return std::nullopt;
        },
        [this] {
            // Output that arrived but is not on the screen yet may be the prompt.
            return m_session->pendingBytes() > 0 ? SendQueue::Prompt::Unknown : showsSecretPrompt() ? SendQueue::Prompt::Secret : SendQueue::Prompt::None;
        },
        [this](const QByteArray& bytes, bool binary) {
            if (binary && m_transport) m_transport->writeBinary(bytes);
            else m_session->sendBytes(bytes);
            m_secretInput.sent(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
        },
        [this] { return m_transport ? m_transport->pendingWrite() : std::size_t(0); },
        [this] { return m_transport ? m_transport->discardPendingInput() : std::size_t(0); },
    });
    connect(&m_captureTick, &QTimer::timeout, this, &ActiveTerminal::captureChanged);
    m_idle.setTimerType(Qt::CoarseTimer);
    m_idle.setSingleShot(true);
    connect(&m_idle, &QTimer::timeout, this, &ActiveTerminal::sendAgainstIdle);
    connect(m_session.get(), &TerminalSession::outputReady, this, [this] {
        if (!m_idleText.isEmpty()) m_idle.start();
    });
    connect(m_send.get(), &SendQueue::stopped, this, [this](const QString& text) { note(QStringLiteral("[%1]").arg(text), 33); });

    m_view = new TerminalView();
    m_view->setSession(m_session.get());
    TerminalFontConfig font = m_view->fontConfig();
    font.family = QString::fromStdString(profile.fontFamily);
    font.pointSize = profile.fontPointSize;
    m_view->setFontConfig(font);
    m_view->setPalette(paletteFor(profile));
    m_view->setCopyOnSelect(profile.copyOnSelect);
    m_view->setHighlightRules(profile.highlights);
    m_view->setLinksEnabled(profile.linksEnabled);
    m_view->highlighter().setDisabledCallback([this](const QString& pattern) {
        note(tr("[Highlighting rule \"%1\" was switched off for this terminal: too slow on this output]").arg(pattern), 33);
    });
    st::term::CursorShape shape = st::term::CursorShape::Block;
    if (profile.cursorShape == st::sessions::CursorShape::Underline) shape = st::term::CursorShape::Underline;
    if (profile.cursorShape == st::sessions::CursorShape::Bar) shape = st::term::CursorShape::Bar;
    m_session->terminal().setDefaultCursorStyle(shape, profile.cursorBlink);
    switch (profile.bell) {
        case st::sessions::BellMode::None: m_view->setBellMode(TerminalView::BellMode::None); break;
        case st::sessions::BellMode::Visual: m_view->setBellMode(TerminalView::BellMode::Visual); break;
        case st::sessions::BellMode::Audible: m_view->setBellMode(TerminalView::BellMode::Audible); break;
    }
    connect(m_session.get(), &TerminalSession::bell, m_view.data(), &TerminalView::ringBell);
    m_view->installEventFilter(this);
    m_view->setApplicationChordPredicate([this](const QKeyEvent& e) { return isApplicationChord(e, st::workspace::isLive(m_status)); });

    connect(m_session.get(), &TerminalSession::titleChanged, this, [this](const QString& t) {
        if (!t.isEmpty() && t != m_title) {
            m_title = t;
            emit titleChanged(t);
        }
    });
}

ActiveTerminal::~ActiveTerminal() {
    // Order matters: the view must stop reading the session before either goes away, and destroying the transport
    // kills the shell's process tree / joins the SSH worker. A running file transfer is cancelled first.
    stopCapture(tr("the session was closed"));
    m_idle.stop();
    m_send.reset();
    m_transfer.reset();
    if (m_view) {
        m_view->setSession(nullptr);
        delete m_view.data();
    }
    m_transport.reset();
    m_session.reset();
}

bool ActiveTerminal::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_view.data() && event->type() == QEvent::FocusIn) {
        emit focused();
    }
    return QObject::eventFilter(watched, event);
}

void ActiveTerminal::setStatus(PaneStatus status) {
    if (status != m_status) {
        m_status = status;
        if (status == PaneStatus::Running) {
            startAutomaticLogging();
        }
        emit statusChanged(status);
    }
}

void ActiveTerminal::startAutomaticLogging() {
    if (!m_profile.logAutoStart || m_autoLogDone) return;
    m_autoLogDone = true;
    const auto state = m_session->recordingState();
    using RS = st::terminal::TerminalRecorder::State;
    if (state == RS::Recording || state == RS::Paused || state == RS::Starting) return;  // a manual log is running
    const QString directory = m_profile.logDirectory.empty()
                                  ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SecureTerminalLogs")
                                  : QString::fromStdString(m_profile.logDirectory);
    if (!QDir().mkpath(directory)) {
        emit loggingFailed(tr("Automatic logging could not create the folder %1").arg(directory));
        return;
    }
    const QString name = st::terminal::expandLogFileName(QString::fromStdString(m_profile.logFileTemplate), m_logHost,
                                                         m_logSessionName.isEmpty() ? m_title : m_logSessionName,
                                                         QDateTime::currentDateTime());
    const QString path = st::terminal::uniqueLogPath(directory, name);
    TerminalSession::RecordingOptions options;
    options.format = m_profile.logFormat == st::sessions::LogFormat::PlainText ? TerminalSession::RecordingOptions::Format::PlainText
                                                                                : TerminalSession::RecordingOptions::Format::Raw;
    options.timestamps = m_profile.logTimestamps;
    if (!m_session->startRecording(path, options)) {
        emit loggingFailed(tr("Automatic logging could not open %1").arg(path));
        return;
    }
    emit loggingStarted(path);
}

bool ActiveTerminal::atSecretPrompt() { return m_secretInput.check(cursorLineAsks()); }

bool ActiveTerminal::showsSecretPrompt() const { return m_secretInput.secret() || cursorLineAsks(); }

bool ActiveTerminal::cursorLineAsks() const {
    const auto& terminal = m_session->terminal();
    const auto& cursor = terminal.cursor();
    const std::int64_t lineId = terminal.screenTopLine() + cursor.row;
    bool wrapped = false;
    std::vector<st::term::Cell> scratch;
    std::string text;
    for (const auto& cell : terminal.line(lineId, scratch, wrapped)) {
        if (!cell.isContinuation()) st::term::appendCellText(text, cell, terminal.clusters());
    }
    return st::terminal::looksLikeSecretPrompt(text);
}

// ------------------------------------------------------------------------------------- receiving into a file

void ActiveTerminal::startCapture(const QString& path, bool plain) {
    if (m_capture != nullptr) return;
    m_captureNotice.clear();
    m_capture = new OutputCapture(path, plain, QCoreApplication::instance());
    OutputCapture* capture = m_capture;
    connect(m_session.get(), &TerminalSession::received, capture, &OutputCapture::feed);
    connect(capture, &OutputCapture::finished, capture, &QObject::deleteLater);
    connect(capture, &OutputCapture::finished, this, [this, capture](const QString& problem, const QString& why) {
        m_capture = nullptr;
        m_captureTick.stop();
        const QString name = QDir::toNativeSeparators(capture->path());
        if (!problem.isEmpty()) m_captureNotice = tr("Receiving into %1 failed: %2.").arg(name, problem);
        else if (!why.isEmpty()) m_captureNotice = tr("%1 was written (%2); it ended because %3.").arg(name, QLocale().formattedDataSize(capture->bytes()), why);
        emit captureChanged();
    });
    emit captureChanged();
    m_captureTick.start(500);
}

void ActiveTerminal::stopCapture(const QString& why) {
    if (m_capture != nullptr) m_capture->stop(why);
}

QString ActiveTerminal::captureText() const {
    if (m_capture == nullptr) return m_captureNotice;
    return tr("Receiving into %1: %2").arg(QDir::toNativeSeparators(m_capture->path()), QLocale().formattedDataSize(m_capture->bytes()));
}

void ActiveTerminal::dismissCapture() {
    m_captureNotice.clear();
    emit captureChanged();
}

// ------------------------------------------------------------------------------------------------- anti-idle

void ActiveTerminal::setAntiIdle(const st::sessions::AntiIdle& settings, std::function<bool()> held) {
    m_idle.stop();
    m_idleHeld = std::move(held);
    const auto text = st::sessions::unescape(settings.text);
    m_idleText = settings.enabled && text.bytes ? QByteArray::fromStdString(*text.bytes) : QByteArray();
    if (!m_idleText.isEmpty()) m_idle.start(settings.seconds * 1000);
}

// Nothing was sent for the whole time. Whatever is in the way now, the time starts again.
void ActiveTerminal::sendAgainstIdle() {
    if (m_idleText.isEmpty()) return;
    const bool may = m_status == PaneStatus::Running && !m_session->inputBlocked() && !m_send->busy() && !(m_idleHeld && m_idleHeld()) &&
                     m_session->pendingBytes() == 0 && !showsSecretPrompt();
    if (may) m_session->sendBytes(m_idleText);  // starts the time again, like everything that is sent
    else m_idle.start();
}

void ActiveTerminal::sendTyped(const QByteArray& bytes) {
    if (m_send->typed(bytes)) return;
    m_session->sendBytes(bytes);
    m_secretInput.sent(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
}

void ActiveTerminal::note(const QString& text, int sgrColor) {
    m_session->enqueue(QStringLiteral("\r\n\x1b[%1m%2\x1b[0m\r\n").arg(sgrColor).arg(text).toUtf8());
}

void ActiveTerminal::attach(std::unique_ptr<TerminalTransport> transport, bool transfers, bool escapeControl) {
    m_transfer->setTransport(nullptr, false);  // a transfer over the previous connection ends with it
    m_transport = std::move(transport);
    m_session->attachTransport(m_transport.get());
    connect(m_transport.get(), &TerminalTransport::dataReceived, m_send.get(), &SendQueue::feed);
    // File transfers need a byte-exact connection: SSH, Telnet, raw TCP, serial. A local shell's ConPTY re-renders output.
    if (transfers) m_transfer->setTransport(m_transport.get(), escapeControl);
}

void ActiveTerminal::markQueued() {
    note(tr("Waiting for a free connection slot ..."), 2);
    setStatus(PaneStatus::Queued);
}

void ActiveTerminal::fail(const QString& message) {
    m_failed = true;
    m_lastMessage = message;
    note(tr("[%1]").arg(message), 31);
    setStatus(PaneStatus::Failed);
}

void ActiveTerminal::requestShutdown() {
    m_shutdownRequested = true;
    if (m_local) {
        m_local->kill();
    }
#ifdef ST_HAVE_SSH
    if (m_ssh) {
        m_ssh->close();
    }
#endif
    if (m_transport && !m_local
#ifdef ST_HAVE_SSH
        && !m_ssh
#endif
    ) {
        m_transport->close();
    }
}

st::conn::StreamTransport* ActiveTerminal::streamTransport() const noexcept { return m_stream.data(); }

void ActiveTerminal::setSecurity(bool unencrypted, const QString& description) {
    if (m_unencrypted == unencrypted && m_securityNote == description) return;
    m_unencrypted = unencrypted;
    m_securityNote = description;
    emit securityChanged(unencrypted, description);
}

void ActiveTerminal::startConnection(std::unique_ptr<st::conn::StreamTransport> transport, const QString& logHost, bool unencrypted) {
    using st::conn::StreamTransport;
    m_autoLogDone = false;
    m_failed = false;
    m_ended = false;
    m_shutdownRequested = false;
    m_logHost = logHost;
    StreamTransport* stream = transport.get();
    m_stream = stream;
    connect(stream, &StreamTransport::notice, this, [this](const QString& m) { note(m, 33); });
    connect(stream, &TerminalTransport::stateChanged, this, [this](TransportState s) {
        switch (s) {
            case TransportState::Connecting: setStatus(PaneStatus::Connecting); break;
            case TransportState::Open: setStatus(PaneStatus::Running); break;
            case TransportState::Closing: setStatus(PaneStatus::Disconnecting); break;
            case TransportState::Failed: m_failed = true; setStatus(PaneStatus::Failed); break;
            case TransportState::Closed: setStatus(m_failed ? PaneStatus::Failed : PaneStatus::Disconnected); break;
        }
    });
    connect(stream, &StreamTransport::connectionFailed, this, [this](int kind, const QString& m) {
        m_failed = true;
        m_lastMessage = m;
        note(tr("[Connection failed: %1]").arg(m), 31);
        setStatus(PaneStatus::Failed);
        emit connectionEnded({st::ssh::EndCause::Failure, static_cast<st::ssh::SshErrorKind>(kind)}, m);
    });
    connect(stream, &StreamTransport::ended, this, [this](StreamTransport::EndKind kind) {
        m_ended = true;
        if (m_failed) return;
        // The peer closing right after the user's own input (exit, logout, Ctrl+D) is a normal end; a close at any other
        // moment is unexpected and follows the reconnect policy.
        const st::ssh::EndCause cause = m_shutdownRequested || kind == StreamTransport::EndKind::LocalRequest ? st::ssh::EndCause::LocalRequest
                                        : kind == StreamTransport::EndKind::RemoteClosedAfterInput           ? st::ssh::EndCause::RemoteExit
                                                                                                             : st::ssh::EndCause::UnexpectedEnd;
        note(cause == st::ssh::EndCause::UnexpectedEnd ? tr("[The connection was closed by the remote side]") : tr("[Disconnected]"), 2);
        m_lastMessage = cause == st::ssh::EndCause::UnexpectedEnd ? tr("Closed by the remote side") : tr("Disconnected");
        setStatus(PaneStatus::Disconnected);
        emit connectionEnded({cause, st::ssh::SshErrorKind::None}, cause == st::ssh::EndCause::UnexpectedEnd ? tr("the remote side closed the connection") : QString());
    });
    stream->resize(st::terminal::TerminalSize{static_cast<std::uint16_t>(m_session->terminal().cols()),
                                              static_cast<std::uint16_t>(m_session->terminal().rows())});
    const QString target = stream->displayTarget();
    setSecurity(unencrypted, unencrypted ? tr("Not encrypted: %1 - everything typed, including passwords, crosses the network in clear text").arg(target)
                                         : QString());
    attach(std::move(transport), true, qobject_cast<st::conn::TelnetTransport*>(stream) != nullptr);
    setStatus(PaneStatus::Connecting);
    note(unencrypted ? tr("Connecting to %1 (not encrypted) ...").arg(target) : tr("Opening %1 ...").arg(target), 2);
    QPointer<StreamTransport> guard(stream);
    QTimer::singleShot(30, this, [guard] {  // let the view settle to its real size first
        if (guard) guard->open();
    });
}

void ActiveTerminal::startLoopback() {
    m_autoLogDone = false;
    m_logHost = QStringLiteral("loopback");
    auto transport = std::make_unique<st::terminal::LoopbackTransport>();
    connect(transport.get(), &TerminalTransport::stateChanged, this, [this](TransportState s) {
        setStatus(s == TransportState::Open ? PaneStatus::Running : PaneStatus::Disconnected);
    });
    // The view may already have its final size (a pane added to a laid-out split), so tell the transport.
    transport->resize(st::terminal::TerminalSize{static_cast<std::uint16_t>(m_session->terminal().cols()),
                                                 static_cast<std::uint16_t>(m_session->terminal().rows())});
    transport->open();
    attach(std::move(transport));
    setStatus(PaneStatus::Running);
}

void ActiveTerminal::startLocal(const st::shell::LocalShellConfig& baseConfig) {
    st::shell::LocalShellConfig config = baseConfig;
    m_autoLogDone = false;
    setSecurity(false, {});
    m_logHost = QSysInfo::machineHostName();
    // The profile's terminal type becomes TERM for the shell (programs like MSYS vim or ssh.exe read it), unless the
    // session's own environment settings already decide TERM.
    const bool sessionSetsTerm = std::any_of(config.environment.begin(), config.environment.end(),
                                             [](const st::shell::EnvOverride& e) { return _wcsicmp(e.name.c_str(), L"TERM") == 0; });
    if (!sessionSetsTerm) {
        config.environment.push_back({L"TERM", QString::fromStdString(m_profile.terminalType).toStdWString()});
    }
    config.columns = static_cast<unsigned short>(m_session->terminal().cols());
    config.rows = static_cast<unsigned short>(m_session->terminal().rows());
    auto transport = std::make_unique<st::shell::LocalShellTransport>(config);
    st::shell::LocalShellTransport* local = transport.get();
    m_local = local;

    connect(local, &st::shell::LocalShellTransport::warning, this, [this](const QString& m) { note(m, 33); });
    connect(local, &TerminalTransport::errorOccurred, this, [this](const QString& m) {
        m_lastMessage = m;
        note(m, 31);
    });
    connect(local, &TerminalTransport::stateChanged, this, [this](TransportState s) {
        switch (s) {
            case TransportState::Connecting: setStatus(PaneStatus::Connecting); break;
            case TransportState::Open: setStatus(PaneStatus::Running); break;
            case TransportState::Closing: setStatus(PaneStatus::Disconnecting); break;
            case TransportState::Failed: m_failed = true; setStatus(PaneStatus::Failed); break;
            case TransportState::Closed: setStatus(m_failed ? PaneStatus::Failed : PaneStatus::Disconnected); break;
        }
    });
    connect(local, &st::shell::LocalShellTransport::exited, this, [this](quint32 code) {
        m_ended = true;
        if (code == 0) {
            emit cleanExit();  // like Windows Terminal: a clean exit closes the pane
            return;
        }
        m_lastMessage = tr("Process exited with code %1").arg(code);
        note(tr("[Process exited with code %1 (0x%2)]").arg(code).arg(code, 8, 16, QLatin1Char('0')), 2);
        setStatus(PaneStatus::Disconnected);
    });
    attach(std::move(transport));
    setStatus(PaneStatus::Connecting);

    // Let the view settle to its real size so the shell starts with the right geometry.
    QPointer<st::shell::LocalShellTransport> guard(local);
    QTimer::singleShot(30, this, [guard] {
        if (guard) {
            guard->open();
        }
    });
}

#ifdef ST_HAVE_SSH
void ActiveTerminal::startSsh(const st::ssh::SshSessionConfig& config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                              st::security::SecureString password, st::security::SecureString passphrase, DialogParent dialogParent,
                              std::vector<std::pair<st::security::SecureString, st::security::SecureString>> hopSecrets) {
    using st::ssh::SshState;
    using st::ssh::SshTransport;
    st::ssh::SshSessionConfig cfg = config;
    m_autoLogDone = false;
    m_failed = false;
    m_ended = false;
    m_shutdownRequested = false;
    setSecurity(false, {});
    m_logHost = QString::fromStdString(cfg.host);
    cfg.columns = static_cast<std::uint16_t>(m_session->terminal().cols());
    cfg.rows = static_cast<std::uint16_t>(m_session->terminal().rows());
    auto transport = std::make_unique<SshTransport>(cfg, std::move(hostKeys));
    SshTransport* ssh = transport.get();
    m_ssh = ssh;
    new SshPromptHandler(ssh, std::move(dialogParent), [this] { emit questionHeld(); });  // parented to the transport; modal dialogs
    ssh->setCredentials(std::move(password), std::move(passphrase));
    for (std::size_t i = 0; i < hopSecrets.size(); ++i) {
        ssh->setHopCredentials(i, std::move(hopSecrets[i].first), std::move(hopSecrets[i].second));
    }

    connect(ssh, &SshTransport::notice, this, [this](const QString& m) { note(m, 33); });
    connect(ssh, &SshTransport::agentForwardingChanged, this, [this](bool active, int channels, quint64 requests) {
        m_agentForwarding = active;
        m_agentRequests = requests;
        emit agentForwardingChanged(active, channels, requests);
    });
    connect(ssh, &SshTransport::environmentRefused, this, [this](const QStringList& names) {
        note(tr("[The server did not accept these environment variables: %1 (OpenSSH: AcceptEnv)]").arg(names.join(", ")), 33);
    });
    connect(ssh, &SshTransport::sshStateChanged, this, [this](SshState s) {
        if (s == SshState::Disconnected && m_agentForwarding) {
            m_agentForwarding = false;
            emit agentForwardingChanged(false, 0, m_agentRequests);
        }
    });
    connect(ssh, &SshTransport::sshStateChanged, this, [this](SshState s) {
        switch (s) {
            case SshState::Connecting:
            case SshState::TransportEstablished:
            case SshState::KeyExchange: setStatus(PaneStatus::Connecting); break;
            case SshState::HostKeyVerification: setStatus(PaneStatus::HostKeyVerification); break;
            case SshState::Authenticating: setStatus(PaneStatus::Authenticating); break;
            case SshState::Authenticated:
            case SshState::ChannelOpening: setStatus(PaneStatus::Connected); break;
            case SshState::Running: setStatus(PaneStatus::Running); break;
            case SshState::Closing: setStatus(PaneStatus::Disconnecting); break;
            case SshState::Disconnected: setStatus(m_failed ? PaneStatus::Failed : PaneStatus::Disconnected); break;
        }
    });
    connect(ssh, &SshTransport::connectionFailed, this, [this](int kind, const QString& m) {
        m_failed = true;
        m_lastMessage = m;
        note(tr("[Connection failed: %1]").arg(m), 31);
        setStatus(PaneStatus::Failed);
        emit connectionEnded({st::ssh::EndCause::Failure, static_cast<st::ssh::SshErrorKind>(kind)}, m);
    });
    connect(ssh, &SshTransport::disconnected, this, [this](int exitStatus) {
        m_ended = true;
        if (!m_failed) {
            note(exitStatus >= 0 ? tr("[Session ended, exit status %1]").arg(exitStatus) : tr("[Disconnected]"), 2);
            setStatus(PaneStatus::Disconnected);
            const st::ssh::EndCause cause = m_shutdownRequested ? st::ssh::EndCause::LocalRequest
                                            : exitStatus >= 0   ? st::ssh::EndCause::RemoteExit
                                                                : st::ssh::EndCause::UnexpectedEnd;
            emit connectionEnded({cause, st::ssh::SshErrorKind::None},
                                 cause == st::ssh::EndCause::UnexpectedEnd ? tr("the server closed the session") : QString());
        }
    });
    attach(std::move(transport), true, false);
    setStatus(PaneStatus::Connecting);
    note(tr("Connecting to %1 ...").arg(QString::fromStdString(st::ssh::displayName(cfg))), 2);

    QPointer<SshTransport> guard(ssh);
    QTimer::singleShot(30, this, [guard] {  // let the view settle to its real size first
        if (guard) {
            guard->open();
        }
    });
}
#else
void ActiveTerminal::startSsh(const st::ssh::SshSessionConfig&, std::shared_ptr<st::security::HostKeyStore>,
                              st::security::SecureString, st::security::SecureString, DialogParent,
                              std::vector<std::pair<st::security::SecureString, st::security::SecureString>>) {
    fail(tr("This build does not include SSH support."));
}
#endif

}  // namespace st::ui

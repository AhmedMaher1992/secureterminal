#include "ui/ActiveTerminal.h"

#include <QEvent>
#include <QTimer>

#include "common/Logger.h"
#include "security/HostKeyStore.h"
#include "shell/LocalShellTransport.h"
#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "ui/ShortcutRegistry.h"
#include "ui/terminal/TerminalFont.h"
#include "ui/terminal/TerminalPalette.h"
#include "ui/terminal/TerminalView.h"
#ifdef ST_HAVE_SSH
#include "ssh/SshTransport.h"
#include "ui/SshDialogs.h"
#endif

namespace st::ui {

using st::terminal::TerminalSession;
using st::terminal::TerminalTransport;
using st::terminal::TransportState;
using st::workspace::PaneStatus;

ActiveTerminal::ActiveTerminal(st::workspace::PaneId pane, const st::sessions::TerminalProfile& profile, QObject* parent)
    : QObject(parent), m_pane(pane) {
    st::term::TerminalConfig engine;
    engine.scrollbackLines = static_cast<std::size_t>(profile.scrollbackLines);
    m_session = std::make_unique<TerminalSession>(engine);

    m_view = new TerminalView();
    m_view->setSession(m_session.get());
    TerminalFontConfig font = m_view->fontConfig();
    font.family = QString::fromStdString(profile.fontFamily);
    font.pointSize = profile.fontPointSize;
    m_view->setFontConfig(font);
    m_view->setPalette(profile.colorScheme == st::sessions::ColorScheme::Light ? TerminalPalette::light() : TerminalPalette::dark());
    m_view->setCopyOnSelect(profile.copyOnSelect);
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
    // kills the shell's process tree / joins the SSH worker.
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
        emit statusChanged(status);
    }
}

void ActiveTerminal::note(const QString& text, int sgrColor) {
    m_session->enqueue(QStringLiteral("\r\n\x1b[%1m%2\x1b[0m\r\n").arg(sgrColor).arg(text).toUtf8());
}

void ActiveTerminal::attach(std::unique_ptr<TerminalTransport> transport) {
    m_transport = std::move(transport);
    m_session->attachTransport(m_transport.get());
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

void ActiveTerminal::startLoopback() {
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
                              st::security::SecureString password, st::security::SecureString passphrase, QWidget* dialogParent,
                              std::vector<std::pair<st::security::SecureString, st::security::SecureString>> hopSecrets) {
    using st::ssh::SshState;
    using st::ssh::SshTransport;
    st::ssh::SshSessionConfig cfg = config;
    cfg.columns = static_cast<std::uint16_t>(m_session->terminal().cols());
    cfg.rows = static_cast<std::uint16_t>(m_session->terminal().rows());
    auto transport = std::make_unique<SshTransport>(cfg, std::move(hostKeys));
    SshTransport* ssh = transport.get();
    m_ssh = ssh;
    new SshPromptHandler(ssh, dialogParent);  // parented to the transport; answers prompts with modal dialogs
    ssh->setCredentials(std::move(password), std::move(passphrase));
    for (std::size_t i = 0; i < hopSecrets.size(); ++i) {
        ssh->setHopCredentials(i, std::move(hopSecrets[i].first), std::move(hopSecrets[i].second));
    }

    connect(ssh, &SshTransport::notice, this, [this](const QString& m) { note(m, 33); });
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
    connect(ssh, &SshTransport::connectionFailed, this, [this](int, const QString& m) {
        m_failed = true;
        m_lastMessage = m;
        note(tr("[Connection failed: %1]").arg(m), 31);
        setStatus(PaneStatus::Failed);
    });
    connect(ssh, &SshTransport::disconnected, this, [this](int exitStatus) {
        m_ended = true;
        if (!m_failed) {
            note(exitStatus >= 0 ? tr("[Session ended, exit status %1]").arg(exitStatus) : tr("[Disconnected]"), 2);
            setStatus(PaneStatus::Disconnected);
        }
    });
    attach(std::move(transport));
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
                              st::security::SecureString, st::security::SecureString, QWidget*,
                              std::vector<std::pair<st::security::SecureString, st::security::SecureString>>) {
    fail(tr("This build does not include SSH support."));
}
#endif

}  // namespace st::ui

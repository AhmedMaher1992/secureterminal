#include "ui/WindowManager.h"

#include <QAbstractNativeEventFilter>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QMessageBox>
#include <QScreen>
#include <QStyleHints>
#include <QTimer>
#include <algorithm>
#include <utility>

#include <windows.h>

#include "app/Settings.h"
#include "common/Logger.h"
#include "sessions/SessionManager.h"
#include "ui/ActiveTerminal.h"
#include "ui/CommandHistory.h"
#include "ui/MainWindow.h"
#include "ui/Preferences.h"
#include "ui/TerminalTransfer.h"
#include "ui/TrayController.h"
#include "ui/WorkspaceController.h"
#ifdef ST_HAVE_SSH
#include "sftp/SftpTransferModel.h"
#include "ui/ForwardingController.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"
#endif

namespace st::ui {

using namespace st::workspace;

/// Windows asks every program before it ends the session and tells them when the end was called off (another program, or the
/// user, objected). Qt does not pass that on.
class WindowManager::SessionFilter final : public QAbstractNativeEventFilter {
public:
    explicit SessionFilter(std::function<void()> cancelled) : m_cancelled(std::move(cancelled)) {}
    bool nativeEventFilter(const QByteArray&, void* message, qintptr*) override {
        const auto* m = static_cast<const MSG*>(message);
        if (m != nullptr && m->message == WM_ENDSESSION && m->wParam == FALSE) m_cancelled();
        return false;
    }

private:
    std::function<void()> m_cancelled;
};

WindowManager::WindowManager(app::Settings& settings, MainWindow* first) : m_settings(settings), m_first(first) {
    m_windows.emplace_back(first);
    const auto options = m_settings.uiOptions();
    if (options.theme != QLatin1String("system")) applyTheme(options.theme);

    m_controller = new WorkspaceController(this);
    m_controller->setShells(st::shell::discoverShells(st::shell::systemDiscoveryEnvironment()));
    const auto parentOf = [this](PaneId pane) -> QWidget* {
        MainWindow* w = pane != kNoId ? windowOfPane(pane) : nullptr;
        return w != nullptr ? w : activeWindow();
    };
    m_controller->setDialogParent(parentOf);
    // X/Y/ZMODEM: modal questions over the window that shows the pane.
    m_controller->setTransferDialogsFactory([this](PaneId pane) { return TerminalTransferDialogs::defaults(m_controller->questionPlace(pane)); });
    m_controller->setTransferAutoDetect(options.zmodemAutoDetect);
    m_controller->setIdleMinutes(options.idleMinutes);
    m_controller->setRememberRecent(options.rememberRecent);
    m_history = new CommandHistory(this);
    m_tray = new TrayController(*this);
    m_tray->setParent(this);
    m_tray->configure(options.minimizeToTray, options.closeToTray);
    m_controller->setWindowStateSource([this](WindowId id, WindowSnapshot& state) {
        if (const MainWindow* w = window(id)) {
            state.geometry = w->saveGeometry().toBase64().toStdString();
            state.alwaysOnTop = w->alwaysOnTop();
            state.buttonBars = w->buttonBars();
        }
    });
    connect(m_controller, &WorkspaceController::windowOpened, this, &WindowManager::onWindowOpened);
    connect(m_controller, &WorkspaceController::windowClosed, this, &WindowManager::onWindowClosed);
    connect(m_controller, &WorkspaceController::windowStateRestored, this, [this](WindowId id, const WindowSnapshot& state) {
        MainWindow* w = window(id);
        if (w == nullptr) return;
        // restoreGeometry() itself moves a window whose screen is gone onto one that exists.
        if (!state.geometry.empty()) w->restoreGeometry(QByteArray::fromBase64(QByteArray::fromStdString(state.geometry)));
        w->setAlwaysOnTop(state.alwaysOnTop);
        if (state.buttonBars) w->setButtonBars(*state.buttonBars);
    });
    connect(m_controller, &WorkspaceController::activeWindowChanged, this, [this](WindowId id) {
        // A tab or pane moved there, or a session was opened there: that window comes to the front.
        MainWindow* w = window(id);
        if (w != nullptr && w->isVisible() && !w->isActiveWindow() && QApplication::activeModalWidget() == nullptr &&
            qobject_cast<MainWindow*>(QApplication::activeWindow()) != nullptr) {
            w->raise();
            w->activateWindow();
        }
    });

    Preferences::instance().setConfirmMultilinePaste(options.confirmMultilinePaste);
    Preferences::instance().setDownloadFolder(options.downloadFolder);
    Preferences::instance().setTerminalPadding(options.terminalPadding);
    // "Don't ask again" in a paste confirmation changes the preference: stored here.
    connect(&Preferences::instance(), &Preferences::changed, this,
            [this] { m_settings.setConfirmMultilinePaste(Preferences::instance().confirmMultilinePaste()); });

#ifdef ST_HAVE_SSH
    const DialogParent front = [this]() -> QWidget* { return activeWindow(); };
    m_sftp = new SftpController(this);
    m_sftp->setDialogParent(front);
    m_sftp->setHostKeyProvider([this] { return m_controller->hostKeyStore(); });
    m_forwarding = new ForwardingController(this);
    m_forwarding->setDialogParent(front);
    m_forwarding->setHostKeyProvider([this] { return m_controller->hostKeyStore(); });
    m_transfers = new st::sftp::SftpTransferModel(this);
    connect(m_controller, &WorkspaceController::transferProgress, this, [this](PaneId pane, const st::sftp::TransferProgress& p) {
        const bool fresh = m_transfers->find(p.id) == nullptr;
        m_transferPanes[p.id] = pane;
        m_transfers->update(p);
        if (MainWindow* w = fresh ? windowOfPane(pane) : nullptr) w->showTerminalTransfers();
    });
    // A tab that moves with a transfer under way: its new window shows the list, too.
    connect(m_controller, &WorkspaceController::tabWindowChanged, this, [this](TabId tab, WindowId, WindowId to) {
        for (PaneId pane : m_controller->workspace().paneOrder(tab)) {
            const ActiveTerminal* t = m_controller->terminal(pane);
            if (t == nullptr || !t->transfer()->active()) continue;
            if (MainWindow* w = window(to)) w->showTerminalTransfers();
        }
    });
#endif
    // Windows ends the session (log off, shut down): keep every window for the next start before any of them closes.
    connect(qApp, &QGuiApplication::commitDataRequest, this, [this](QSessionManager&) {
        ST_INFO("app", "the Windows session is ending");
        m_sessionEnding = true;
        m_controller->saveWorkspace();
        // Nothing is asked, and signing out waits no longer than writeScratchpadRecovery() allows.
        const auto unsaved = m_controller->unsavedScratchpads();
        const QString kept = writeScratchpadRecovery(m_controller->dataDirectory(), unsaved);
        if (!unsaved.isEmpty()) ST_INFO("app", "{} unsaved scratchpad(s): {}", unsaved.size(), kept.isEmpty() ? "could not be kept" : "kept for the next start");
        if (!kept.isEmpty()) m_recoveryFiles << kept;
    });
    m_sessionFilter = std::make_unique<SessionFilter>([this] {
        ST_INFO("app", "the end of the Windows session was cancelled");
        m_sessionEnding = false;
        dropRecovery();  // the texts are still open here, and closing them asks again
    });
    qApp->installNativeEventFilter(m_sessionFilter.get());
}

void WindowManager::dropRecovery() {
    removeScratchpadRecovery({{}, std::exchange(m_recoveryFiles, {})});
}

WindowManager::~WindowManager() {
    qApp->removeNativeEventFilter(m_sessionFilter.get());
    // The first window (which owns this object) is being destroyed: the others go with it. The connections' views are
    // released before the controllers, as WorkspaceView expects.
    for (auto* list : {&m_windows, &m_closed}) {
        for (const auto& w : std::vector<QPointer<MainWindow>>(std::move(*list))) {
            if (w && w != m_first) delete w.data();
        }
        list->clear();
    }
}

void WindowManager::setSessionManager(st::sessions::SessionManager* manager) {
    m_manager = manager;
    m_controller->setSessionManager(manager);
#ifdef ST_HAVE_SSH
    m_sftp->setSessionManager(manager);
    m_forwarding->setSessionManager(manager);
#endif
}

#ifdef ST_HAVE_SSH
void WindowManager::cancelTransfer(std::uint64_t id) {
    const auto it = m_transferPanes.find(id);
    if (it == m_transferPanes.end()) return;
    if (m_controller->isLocked(it->second)) return;
    ActiveTerminal* term = m_controller->terminal(it->second);
    if (term != nullptr && term->transfer()->progress().id == id) term->transfer()->cancel();
}
#endif

std::vector<MainWindow*> WindowManager::windows() const {
    std::vector<MainWindow*> out;
    for (const auto& w : m_windows) {
        if (w) out.push_back(w);
    }
    return out;
}

MainWindow* WindowManager::window(WindowId id) const {
    for (const auto& w : m_windows) {
        if (w && w->windowId() == id) return w;
    }
    return nullptr;
}

MainWindow* WindowManager::windowOfPane(PaneId pane) const { return window(m_controller->workspace().windowOfPane(pane)); }

MainWindow* WindowManager::activeWindow() const {
    if (MainWindow* w = window(m_controller->workspace().activeWindowId())) return w;
    return m_windows.empty() ? nullptr : m_windows.front().data();
}

MainWindow* WindowManager::newWindow() {
    const auto id = m_controller->openWindow();
    return id ? window(*id) : nullptr;
}

void WindowManager::onWindowOpened(WindowId id) {
    // The model has made the new window the active one already: the window the user came from is the last one shown.
    MainWindow* from = qobject_cast<MainWindow*>(QApplication::activeWindow());
    if (from == nullptr || std::find(m_windows.begin(), m_windows.end(), from) == m_windows.end()) from = m_windows.empty() ? nullptr : m_windows.back().data();
    const auto position = m_controller->nextWindowPosition();
    auto* w = new MainWindow(*this, id);
    m_windows.emplace_back(w);
    w->setSessionManager(m_manager);
    if (from != nullptr) {
        w->setDiagnosticsVisible(from->diagnosticsVisible());
        const QSize size = from->isMaximized() || from->isFullScreen() ? from->normalGeometry().size() : from->size();
        w->resize(size);
        QPoint at = position ? *position - QPoint(80, 16) : from->normalGeometry().topLeft() + QPoint(40, 40);
        // Where it can be seen and moved: the title bar stays on the screen it appears on.
        const QScreen* screen = QGuiApplication::screenAt(position.value_or(from->geometry().center()));
        if (screen == nullptr) screen = from->screen();
        const QRect area = screen->availableGeometry();
        at.setX(std::clamp(at.x(), area.left(), std::max(area.left(), area.right() - 200)));
        at.setY(std::clamp(at.y(), area.top(), std::max(area.top(), area.bottom() - 120)));
        w->move(at);
        if (from->isVisible()) w->show();
    }
    emit windowsChanged();
}

void WindowManager::onWindowClosed(WindowId id) {
    MainWindow* w = window(id);
    if (w == nullptr) return;
    std::erase_if(m_windows, [w](const QPointer<MainWindow>& p) { return !p || p == w; });
    // SFTP browsers and forwardings belong to no tab: they go on in another window.
    if (MainWindow* heir = activeWindow()) w->handOverDocks(*heir);
    std::erase_if(m_closed, [](const QPointer<MainWindow>& p) { return p.isNull(); });
    m_closed.emplace_back(w);
    w->release();
    emit windowsChanged();
}

void WindowManager::applyCommandHistoryOption() {
    m_history->setStored(m_settings.uiOptions().storeCommandHistory, QDir(m_controller->dataDirectory()).filePath(QStringLiteral("command-history.json")));
}

void WindowManager::clearRecent() {
    m_settings.setRecentClearedAt(QDateTime::currentMSecsSinceEpoch());
    m_settings.sync();
    if (m_manager != nullptr) (void)m_manager->clearRecentTargets();
}

void WindowManager::applyTheme(const QString& theme) {
    QGuiApplication::styleHints()->setColorScheme(theme == QLatin1String("dark")    ? Qt::ColorScheme::Dark
                                                  : theme == QLatin1String("light") ? Qt::ColorScheme::Light
                                                                                    : Qt::ColorScheme::Unknown);
}

void WindowManager::applyOptions(const OptionsDialog::Values& values) {
    // Stored first, then applied to everything running: nothing waits for a restart.
    const QString oldTheme = m_settings.uiOptions().theme;
    m_settings.setUiOptions(values.ui);
    m_settings.sync();
    if (values.ui.theme != oldTheme) applyTheme(values.ui.theme);
    m_controller->setTransferAutoDetect(values.ui.zmodemAutoDetect);
    m_controller->setIdleMinutes(values.ui.idleMinutes);
    m_controller->setRememberRecent(values.ui.rememberRecent);
    if (!values.ui.rememberRecent) clearRecent();  // switched off: what was recorded goes, too
    m_tray->configure(values.ui.minimizeToTray, values.ui.closeToTray);
    applyCommandHistoryOption();
    Preferences::instance().setDownloadFolder(values.ui.downloadFolder);
    Preferences::instance().setConfirmMultilinePaste(values.ui.confirmMultilinePaste);
    Preferences::instance().setTerminalPadding(values.ui.terminalPadding);
#ifdef ST_HAVE_SSH
    for (const auto id : m_sftp->ids()) {
        if (SftpBrowser* b = m_sftp->browser(id)) b->remoteEditor()->setEditorProgram(values.ui.remoteEditor);
    }
#endif
    st::log::logger().setLevel(values.ui.logLevel);
    if (!values.ui.warnBeforeBroadcast) broadcastConfirmed = false;
    for (MainWindow* w : windows()) w->optionsChanged(values);
    emit optionsApplied();
}

bool WindowManager::quit() {
    if (m_quitting) return true;
    // A locked session cannot be ended from here (docs/security/locking.md); signing out of Windows is never held up.
    if (m_controller->hasLocks() && !m_sessionEnding) {
        MainWindow* w = activeWindow();
        if (w != nullptr && !w->isVisible()) m_tray->showWindow(*w);
        auto* box = new QMessageBox(QMessageBox::Information, tr("SecureTerminal is locked"), tr("Unlock the locked sessions and windows first. Until then SecureTerminal cannot be closed."),
                                    QMessageBox::Ok, w);
        box->setObjectName(QStringLiteral("lockedQuit"));
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
        return false;
    }
#ifdef ST_HAVE_SSH
    // Phase 13: edited remote files with changes that were not uploaded are never dropped silently. Ask first (the box
    // is not modal for the application); quit() runs again when the answer allows it.
    if (!m_editsDecided && m_sftp->hasUnsavedEdits()) {
        if (MainWindow* w = activeWindow(); w != nullptr && !w->isVisible()) m_tray->showWindow(*w);  // the question needs its window
        (void)m_sftp->requestCloseAll([guard = QPointer<WindowManager>(this)] {
            if (!guard) return;
            guard->m_editsDecided = true;
            QTimer::singleShot(0, guard, [guard] {
                if (guard) guard->quit();
            });
        });
        return false;
    }
#endif
    // Text in scratchpads that was not saved. When Windows ends the session nothing is held up: a copy was kept above.
    if (!m_sessionEnding && !m_controller->confirmCloseScratchpads()) {
        m_editsDecided = false;
        return false;
    }
    m_quitting = true;
    if (const MainWindow* w = activeWindow()) w->storeLayout();
    // 1. save the layout (every window) and stop accepting launches, 2. ask every terminal to stop (non-blocking),
    // 3. release them.
#ifdef ST_HAVE_SSH
    m_forwarding->shutdown();  // immediate: listeners close, workers are joined without waiting for I/O
    m_sftp->shutdown();        // immediate: cancels transfers and shuts the sockets down
#endif
    m_controller->shutdown();
    m_controller->destroyAllTerminals();
    for (MainWindow* w : windows()) w->close();
    if (m_tray->active()) {
        m_tray->configure(false, false);
        QTimer::singleShot(0, qApp, &QCoreApplication::quit);  // no window may have been visible to end it
    }
    return true;
}

}  // namespace st::ui

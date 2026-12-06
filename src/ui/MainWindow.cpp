#include "ui/MainWindow.h"

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDockWidget>
#include <QDateTime>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QSet>
#include <QStandardPaths>
#include <QSettings>
#include <QTabWidget>
#include <QVBoxLayout>

#include "app/Settings.h"
#include "common/Logger.h"
#include "sessions/SessionLauncher.h"
#include "sessions/SessionManager.h"
#include "terminal/TerminalSession.h"
#include "terminal/core/Harness.h"
#include "ui/ActiveTerminal.h"
#include "ui/ProfilesDialog.h"
#include "ui/SessionBrowser.h"
#include "ui/SessionEditorDialog.h"
#ifdef ST_HAVE_SSH
#include "ui/ForwardingController.h"
#include "ui/ForwardingView.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"
#endif
#include "ui/OpenSshImportDialog.h"
#include "ui/TerminalDemos.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalView.h"
#ifdef ST_HAVE_SSH
#include "ssh/SshTransport.h"
#include "ui/SshDialogs.h"
#endif

namespace st::ui {

using st::terminal::TerminalSession;
using namespace st::workspace;

namespace {
Placement toPlacement(int mode) {
    return mode == 1 ? Placement::CurrentPane : (mode == 2 ? Placement::NewPane : Placement::NewTab);
}
}  // namespace

MainWindow::MainWindow(app::Settings& settings, QWidget* parent) : QMainWindow(parent), m_settings(settings) {
    setWindowTitle(tr("SecureTerminal"));
    resize(1100, 700);

    m_shells = st::shell::discoverShells(st::shell::systemDiscoveryEnvironment());

    m_controller = new WorkspaceController(this);
    m_controller->setShells(m_shells);
    m_controller->setDialogParent(this);
    m_view = new WorkspaceView(*m_controller, this);
    setCentralWidget(m_view);

#ifdef ST_HAVE_SSH
    // SFTP browsers live in a dock of their own (they are not terminal panes) and have their own controller.
    m_sftp = new SftpController(this);
    m_sftp->setDialogParent(this);
    m_sftp->setHostKeyProvider([this] { return m_controller->hostKeyStore(); });
    m_sftpTabs = new QTabWidget(this);
    m_sftpTabs->setTabsClosable(true);
    m_sftpTabs->setDocumentMode(true);
    m_sftpDock = new QDockWidget(tr("SFTP"), this);
    m_sftpDock->setObjectName(QStringLiteral("sftpDock"));
    m_sftpDock->setWidget(m_sftpTabs);
    addDockWidget(Qt::BottomDockWidgetArea, m_sftpDock);
    m_sftpDock->hide();
    connect(m_sftp, &SftpController::opened, this, [this](SftpController::Id id, SftpBrowser* browser, const QString& title) {
        browser->setProperty("sftpId", static_cast<qulonglong>(id));
        const int index = m_sftpTabs->addTab(browser, title);
        m_sftpTabs->setCurrentIndex(index);
        m_sftpDock->show();
        m_sftpDock->raise();
        connect(browser, &SftpBrowser::statusMessage, this, [this](const QString& m) { statusBar()->showMessage(m, 8000); });
    });
    connect(m_sftp, &SftpController::closed, this, [this](SftpController::Id id) {
        for (int i = 0; i < m_sftpTabs->count(); ++i) {
            if (m_sftpTabs->widget(i)->property("sftpId").toULongLong() == id) {
                m_sftpTabs->removeTab(i);
                break;
            }
        }
        if (m_sftpTabs->count() == 0) {
            m_sftpDock->hide();
        }
    });
    connect(m_sftp, &SftpController::errorOccurred, this, [this](const QString& m) { statusBar()->showMessage(m, 12000); });

    // Port forwarding is its own subsystem with its own dock (not a terminal pane, not part of the workspace model).
    m_forwarding = new ForwardingController(this);
    m_forwarding->setDialogParent(this);
    m_forwarding->setHostKeyProvider([this] { return m_controller->hostKeyStore(); });
    m_fwdTabs = new QTabWidget(this);
    m_fwdTabs->setTabsClosable(true);
    m_fwdTabs->setDocumentMode(true);
    m_fwdDock = new QDockWidget(tr("Port Forwarding"), this);
    m_fwdDock->setObjectName(QStringLiteral("forwardingDock"));
    m_fwdDock->setWidget(m_fwdTabs);
    addDockWidget(Qt::BottomDockWidgetArea, m_fwdDock);
    m_fwdDock->hide();
    connect(m_forwarding, &ForwardingController::opened, this, [this](const QString& sessionId, ForwardingView* view, const QString& title) {
        int index = -1;
        for (int i = 0; i < m_fwdTabs->count(); ++i) {
            if (m_fwdTabs->widget(i)->property("sessionId").toString() == sessionId) index = i;
        }
        if (index < 0) {
            view->setProperty("sessionId", sessionId);
            index = m_fwdTabs->addTab(view, title);
        }
        m_fwdTabs->setCurrentIndex(index);
        m_fwdDock->show();
        m_fwdDock->raise();
    });
    connect(m_forwarding, &ForwardingController::closed, this, [this](const QString& sessionId) {
        for (int i = 0; i < m_fwdTabs->count(); ++i) {
            if (m_fwdTabs->widget(i)->property("sessionId").toString() == sessionId) {
                m_fwdTabs->removeTab(i);
                break;
            }
        }
        if (m_fwdTabs->count() == 0) m_fwdDock->hide();
    });
    connect(m_forwarding, &ForwardingController::errorOccurred, this, [this](const QString& m) { statusBar()->showMessage(m, 12000); });
    connect(m_fwdTabs, &QTabWidget::tabCloseRequested, this, [this](int index) {
        m_forwarding->close(m_fwdTabs->widget(index)->property("sessionId").toString());
    });
    connect(m_sftpTabs, &QTabWidget::tabCloseRequested, this, [this](int index) {
        m_sftp->close(m_sftpTabs->widget(index)->property("sftpId").toULongLong());
    });
#endif

    m_status = new QLabel(this);
    statusBar()->addPermanentWidget(m_status);

    connect(&m_statusTimer, &QTimer::timeout, this, &MainWindow::updateStatus);
    m_statusTimer.start(500);
    m_fpsTimer.start();
    m_largeTimer.setInterval(0);
    connect(&m_largeTimer, &QTimer::timeout, this, &MainWindow::produceLargeOutput);
    m_stressTimer.setInterval(0);
    connect(&m_stressTimer, &QTimer::timeout, this, &MainWindow::produceStressFrame);

    buildActions();
    buildMenus();
    connectController();
    updateActions();
    restoreGeometry(m_settings.windowGeometry());
    restoreState(m_settings.windowState());
}

MainWindow::~MainWindow() = default;

int MainWindow::tabCount() const { return static_cast<int>(m_controller->workspace().tabs().size()); }

TerminalView* MainWindow::currentView() const {
    const ActiveTerminal* t = m_controller->activeTerminal();
    return t != nullptr ? t->view() : nullptr;
}

TerminalSession* MainWindow::currentSession() const {
    const ActiveTerminal* t = m_controller->activeTerminal();
    return t != nullptr ? t->session() : nullptr;
}

QAction* MainWindow::action(ActionId id) const {
    const auto it = m_actions.find(static_cast<int>(id));
    return it != m_actions.end() ? it->second : nullptr;
}

// ---------------------------------------------------------------- actions

QAction* MainWindow::addAction(ActionId id, std::function<void()> handler) {
    const ActionDef& def = actionDef(id);
    auto* a = new QAction(tr(def.text), this);
    if (def.installAsShortcut) {
        a->setShortcuts(def.keys);
        a->setShortcutContext(Qt::WindowShortcut);
    } else if (!def.keys.isEmpty()) {
        a->setText(tr(def.text) + QLatin1Char('\t') + def.keys.first().toString(QKeySequence::NativeText));
    }
    if (def.installAsShortcut) {
        QMainWindow::addAction(a);  // active even when the menu is not open
    }
    connect(a, &QAction::triggered, this, [h = std::move(handler)] { h(); });
    m_actions[static_cast<int>(id)] = a;
    return a;
}

void MainWindow::buildActions() {
    WorkspaceController* c = m_controller;
    const auto activeTab = [c] { return c->workspace().activeTabId(); };

    addAction(ActionId::NewTab, [this] { m_controller->openLocal({}); });
    addAction(ActionId::CloseTab, [c, activeTab] { c->closeTab(activeTab()); });
    addAction(ActionId::CloseTabIfEnded, [c, activeTab] {
        // Ctrl+W belongs to the shell while the session lives (readline delete-word, vim window prefix).
        const Pane* p = c->workspace().pane(c->workspace().activePane());
        if (p != nullptr && !isLive(p->status)) {
            c->closeTab(activeTab());
        }
    });
    addAction(ActionId::NextTab, [c] { c->activateNextTab(true); });
    addAction(ActionId::PreviousTab, [c] { c->activateNextTab(false); });
    addAction(ActionId::MoveTabLeft, [c, activeTab] {
        if (const auto i = c->workspace().tabIndex(activeTab()); i && *i > 0) c->moveTab(activeTab(), static_cast<int>(*i) - 1);
    });
    addAction(ActionId::MoveTabRight, [c, activeTab] {
        if (const auto i = c->workspace().tabIndex(activeTab())) c->moveTab(activeTab(), static_cast<int>(*i) + 1);
    });
    addAction(ActionId::ReopenTab, [c] { c->reopenClosedTab(); });
    addAction(ActionId::RenameTab, [this] { promptRename(m_controller->workspace().activeTabId()); });
    for (int i = 0; i < 9; ++i) {
        addAction(static_cast<ActionId>(static_cast<int>(ActionId::SelectTab1) + i), [c, i] { c->activateTabAt(i); });
    }
    addAction(ActionId::SplitHorizontal, [c] { c->splitActivePane(SplitDirection::Horizontal); });
    addAction(ActionId::SplitVertical, [c] { c->splitActivePane(SplitDirection::Vertical); });
    addAction(ActionId::ClosePane, [c] { c->closeActivePane(); });
    addAction(ActionId::FocusNextPane, [c] { c->focusNextPane(true); });
    addAction(ActionId::FocusPreviousPane, [c] { c->focusNextPane(false); });
    addAction(ActionId::QuickConnect, [this] { quickConnect(); });
    addAction(ActionId::Reconnect, [c] { c->reconnect(c->workspace().activePane()); });
#ifdef ST_HAVE_SSH
    addAction(ActionId::OpenSftp, [this] { openSftpForActivePane(); });
#else
    addAction(ActionId::OpenSftp, [] {});
#endif
    addAction(ActionId::Copy, [this] { if (auto* v = currentView()) v->copySelection(); });
    addAction(ActionId::Paste, [this] { if (auto* v = currentView()) v->paste(); });
    addAction(ActionId::SelectAll, [this] { if (auto* v = currentView()) v->selectAll(); });
    addAction(ActionId::Find, [this] { if (auto* v = currentView()) v->openSearch(); });
    addAction(ActionId::CommandPalette, [this] { openCommandPalette(); });
    addAction(ActionId::StartLogging, [this] { startLogging(); });
    addAction(ActionId::PauseLogging, [this] { toggleLoggingPause(); });
    addAction(ActionId::StopLogging, [this] { stopLogging(); });
    addAction(ActionId::ToggleBroadcast, [this] {
        const auto mode = m_controller->broadcastMode();
        setBroadcastModeFromUi(mode == BroadcastMode::Disabled ? BroadcastMode::EntireWorkspace : BroadcastMode::Disabled);
    });
}

void MainWindow::openCommandPalette() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Command Palette"));
    dialog.setModal(true);
    auto* layout = new QVBoxLayout(&dialog);
    auto* query = new QLineEdit(&dialog);
    query->setPlaceholderText(tr("Search commands"));
    auto* list = new QListWidget(&dialog);
    layout->addWidget(query);
    layout->addWidget(list);
    for (const auto& [id, action] : m_actions) {
        if (id == static_cast<int>(ActionId::CommandPalette) || action == nullptr || !action->isEnabled()) continue;
        auto* item = new QListWidgetItem(action->text(), list);
        item->setData(Qt::UserRole, id);
    }
    const auto filter = [query, list] {
        const QString needle = query->text().trimmed();
        int first = -1;
        for (int i = 0; i < list->count(); ++i) {
            auto* item = list->item(i);
            const bool visible = item->text().contains(needle, Qt::CaseInsensitive);
            item->setHidden(!visible);
            if (visible && first < 0) first = i;
        }
        if (first >= 0) list->setCurrentRow(first);
    };
    connect(query, &QLineEdit::textChanged, &dialog, filter);
    const auto invokeCurrent = [this, list, &dialog] {
        auto* item = list->currentItem();
        if (item == nullptr) return;
        const int id = item->data(Qt::UserRole).toInt();
        dialog.accept();
        if (auto* selected = action(static_cast<ActionId>(id)); selected != nullptr && selected->isEnabled()) selected->trigger();
    };
    connect(query, &QLineEdit::returnPressed, &dialog, invokeCurrent);
    connect(list, &QListWidget::itemActivated, &dialog, [invokeCurrent](QListWidgetItem*) { invokeCurrent(); });
    filter();
    dialog.resize(520, 420);
    query->setFocus();
    dialog.exec();
}

void MainWindow::buildMenus() {
    auto* fileMenu = menuBar()->addMenu(tr("&File"));
    fileMenu->addAction(action(ActionId::NewTab));
    m_newShellMenu = fileMenu->addMenu(tr("New &Local Terminal"));
    if (m_shells.empty()) {
        m_newShellMenu->addAction(tr("No shells found"))->setEnabled(false);
    }
    for (const auto& shell : m_shells) {
        const QString name = QString::fromStdWString(shell.displayName);
        const QString path = QString::fromStdWString(shell.executablePath);
        QAction* a = m_newShellMenu->addAction(name, this, [this, path] { m_controller->openLocal(path); });
        a->setToolTip(path);
    }
    fileMenu->addAction(action(ActionId::QuickConnect));
    fileMenu->addAction(tr("New &Demo Terminal (loopback, no shell)"), this, [this] { openLoopbackDemo(); });
    fileMenu->addSeparator();
    fileMenu->addAction(action(ActionId::CloseTab));
    fileMenu->addAction(action(ActionId::ClosePane));
    fileMenu->addSeparator();
    fileMenu->addAction(tr("E&xit"), QKeySequence(Qt::ALT | Qt::Key_F4), qApp, &QApplication::closeAllWindows);

    auto* editMenu = menuBar()->addMenu(tr("&Edit"));
    editMenu->addAction(action(ActionId::Copy));
    editMenu->addAction(action(ActionId::Paste));
    editMenu->addAction(action(ActionId::SelectAll));
    editMenu->addAction(action(ActionId::Find));
    editMenu->addSeparator();
    auto* copyOnSelect = editMenu->addAction(tr("Copy on S&elect"));
    copyOnSelect->setCheckable(true);
    connect(copyOnSelect, &QAction::toggled, this, [this](bool on) {
        for (const auto& tab : m_controller->workspace().tabs()) {
            for (PaneId p : m_controller->workspace().paneOrder(tab->id)) {
                if (const ActiveTerminal* t = m_controller->terminal(p)) {
                    t->view()->setCopyOnSelect(on);
                }
            }
        }
    });

    auto* tabMenu = menuBar()->addMenu(tr("&Tab"));
    tabMenu->addAction(action(ActionId::NextTab));
    tabMenu->addAction(action(ActionId::PreviousTab));
    tabMenu->addAction(action(ActionId::MoveTabLeft));
    tabMenu->addAction(action(ActionId::MoveTabRight));
    tabMenu->addSeparator();
    tabMenu->addAction(action(ActionId::RenameTab));
    tabMenu->addAction(action(ActionId::ReopenTab));
    tabMenu->addAction(action(ActionId::Reconnect));
#ifdef ST_HAVE_SSH
    tabMenu->addAction(action(ActionId::OpenSftp));
#endif

    auto* paneMenu = menuBar()->addMenu(tr("&Pane"));
    paneMenu->addAction(action(ActionId::SplitHorizontal));
    paneMenu->addAction(action(ActionId::SplitVertical));
    paneMenu->addAction(action(ActionId::ClosePane));
    paneMenu->addSeparator();
    paneMenu->addAction(action(ActionId::FocusNextPane));
    paneMenu->addAction(action(ActionId::FocusPreviousPane));

    auto* terminalMenu = menuBar()->addMenu(tr("Te&rminal"));
    terminalMenu->addAction(action(ActionId::StartLogging));
    terminalMenu->addAction(action(ActionId::PauseLogging));
    terminalMenu->addAction(action(ActionId::StopLogging));
    terminalMenu->addSeparator();
    terminalMenu->addAction(tr("&Reset"), this, [this] { runDemo(QStringLiteral("reset")); });
    terminalMenu->addAction(tr("Clear &Scrollback"), this, [this] {
        if (auto* s = currentSession()) {
            s->terminal().clearScrollback();
            s->feedNow({});
        }
    });

    auto* broadcastMenu = menuBar()->addMenu(tr("&Broadcast Input"));
    m_broadcastGroup = new QActionGroup(this);
    m_broadcastGroup->setExclusive(true);
    const std::array<std::pair<BroadcastMode, QString>, 4> modes = {{{BroadcastMode::Disabled, tr("Disabled")},
        {BroadcastMode::ActivePane, tr("Active Pane")}, {BroadcastMode::SelectedPanes, tr("Selected Panes...")},
        {BroadcastMode::EntireWorkspace, tr("Entire Workspace")}}};
    for (std::size_t i = 0; i < modes.size(); ++i) {
        QAction* modeAction = broadcastMenu->addAction(modes[i].second);
        modeAction->setCheckable(true);
        m_broadcastGroup->addAction(modeAction);
        m_broadcastActions[i] = modeAction;
        connect(modeAction, &QAction::triggered, this, [this, mode = modes[i].first] {
            if (mode == BroadcastMode::SelectedPanes) chooseBroadcastPanes();
            else setBroadcastModeFromUi(mode);
        });
    }
    connect(broadcastMenu, &QMenu::aboutToShow, this, [this] {
        m_broadcastActions[static_cast<std::size_t>(m_controller->broadcastMode())]->setChecked(true);
    });

    auto* demoMenu = menuBar()->addMenu(tr("&Demo"));
    demoMenu->addAction(tr("(feeds test data into the current pane)"))->setEnabled(false);
    for (const QString& name : demos::names()) {
        demoMenu->addAction(demos::title(name), this, [this, name] { runDemo(name); });
    }
    demoMenu->addSeparator();
    demoMenu->addAction(tr("Large output: 100,000 lines"), this, [this] { startLargeOutput(100000); });
    demoMenu->addAction(tr("Large output: 1,000,000 lines"), this, [this] { startLargeOutput(1000000); });
    auto* stress = demoMenu->addAction(tr("Full-screen rewrite stress (shows FPS)"));
    stress->setCheckable(true);
    connect(stress, &QAction::toggled, this, &MainWindow::setStressEnabled);
}

void MainWindow::connectController() {
    WorkspaceController* c = m_controller;
    connect(c, &WorkspaceController::message, this, [this](const QString& m) { statusBar()->showMessage(m, 8000); });
    connect(c, &WorkspaceController::errorOccurred, this, [this](const QString& m) { statusBar()->showMessage(m, 12000); });
    const auto refresh = [this] {
        updateActions();
        updateWindowTitle();
    };
    connect(c, &WorkspaceController::activeTabChanged, this, refresh);
    connect(c, &WorkspaceController::activePaneChanged, this, refresh);
    connect(c, &WorkspaceController::tabAppearanceChanged, this, refresh);
    connect(c, &WorkspaceController::tabRemoved, this, refresh);
    connect(c, &WorkspaceController::tabAdded, this, refresh);
    connect(c, &WorkspaceController::tabAdded, this, [this](TabId tab) { connectTerminalLoggingActions(tab); });
    connect(c, &WorkspaceController::layoutChanged, this, [this](TabId tab) { connectTerminalLoggingActions(tab); });
    connect(c, &WorkspaceController::activePaneChanged, this,
            [this](TabId tab, PaneId) { connectTerminalLoggingActions(tab); });
    connect(c, &WorkspaceController::broadcastInputSuppressed, this,
            [this](const QString& message) { statusBar()->showMessage(message, 10000); });
    connect(c, &WorkspaceController::broadcastModeChanged, this, [this](BroadcastMode) { updateStatus(); });
    connect(m_view, &WorkspaceView::tabContextMenuRequested, this, &MainWindow::showTabMenu);
    connect(m_view, &WorkspaceView::tabRenameRequested, this, &MainWindow::promptRename);
}

void MainWindow::updateActions() {
    const Workspace& ws = m_controller->workspace();
    const bool any = !ws.tabs().empty();
    const bool multiTab = ws.tabs().size() > 1;
    const PaneId active = ws.activePane();
    action(ActionId::CloseTab)->setEnabled(any);
    action(ActionId::ClosePane)->setEnabled(any);
    action(ActionId::NextTab)->setEnabled(multiTab);
    action(ActionId::PreviousTab)->setEnabled(multiTab);
    action(ActionId::MoveTabLeft)->setEnabled(multiTab);
    action(ActionId::MoveTabRight)->setEnabled(multiTab);
    action(ActionId::RenameTab)->setEnabled(any);
    action(ActionId::SplitHorizontal)->setEnabled(any);
    action(ActionId::SplitVertical)->setEnabled(any);
    action(ActionId::FocusNextPane)->setEnabled(any && ws.paneOrder(ws.activeTabId()).size() > 1);
    action(ActionId::FocusPreviousPane)->setEnabled(any && ws.paneOrder(ws.activeTabId()).size() > 1);
    action(ActionId::Reconnect)->setEnabled(m_controller->canReconnect(active));
    action(ActionId::OpenSftp)->setEnabled(any);
    action(ActionId::ReopenTab)->setEnabled(m_controller->canReopenClosedTab());
    const auto state = currentSession() != nullptr ? currentSession()->recordingState() : st::terminal::TerminalRecorder::State::Stopped;
    action(ActionId::StartLogging)->setEnabled(any && state != st::terminal::TerminalRecorder::State::Recording &&
                                              state != st::terminal::TerminalRecorder::State::Paused &&
                                              state != st::terminal::TerminalRecorder::State::Starting &&
                                              state != st::terminal::TerminalRecorder::State::Failed);
    action(ActionId::PauseLogging)->setEnabled(state == st::terminal::TerminalRecorder::State::Recording ||
                                               state == st::terminal::TerminalRecorder::State::Paused);
    action(ActionId::StopLogging)->setEnabled(state == st::terminal::TerminalRecorder::State::Recording ||
                                              state == st::terminal::TerminalRecorder::State::Paused ||
                                              state == st::terminal::TerminalRecorder::State::Starting);
}

void MainWindow::startLogging(st::terminal::TerminalSession* requestedSession) {
    auto* session = requestedSession != nullptr ? requestedSession : currentSession();
    if (session == nullptr) return;
    QMessageBox warning(QMessageBox::Warning, tr("Start raw terminal logging"),
                        tr("Raw logging records bytes received from the terminal server. These may include echoed passwords, tokens, API keys, private data, and server-generated secrets. The log is not encrypted.") ,
                        QMessageBox::Ok | QMessageBox::Cancel, this);
    if (warning.exec() != QMessageBox::Ok) return;
    const QString title = m_controller->tabTitle(m_controller->workspace().activeTabId());
    QString safeTitle;
    for (QChar ch : title) safeTitle += (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_')) ? ch : QLatin1Char('_');
    while (safeTitle.contains(QStringLiteral("__"))) safeTitle.replace(QStringLiteral("__"), QStringLiteral("_"));
    if (safeTitle.isEmpty()) safeTitle = QStringLiteral("terminal");
    QSettings settings;
    QString directory = settings.value(QStringLiteral("logging/directory"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SecureTerminalLogs")).toString();
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    const QString suggested = QDir(directory).filePath(safeTitle + QLatin1Char('_') + stamp + QStringLiteral(".raw.log"));
    const QString path = QFileDialog::getSaveFileName(this, tr("Save raw terminal log"), suggested,
                                                       tr("Raw terminal logs (*.raw.log);;All files (*)"));
    if (path.isEmpty()) return;
    if (!session->startRecording(path)) {
        QMessageBox::critical(this, tr("Logging failed"), tr("Could not start terminal logging. Check the destination and available disk space."));
        return;
    }
    settings.setValue(QStringLiteral("logging/directory"), QFileInfo(path).absolutePath());
    updateActions();
}

void MainWindow::toggleLoggingPause(st::terminal::TerminalSession* requestedSession) {
    auto* session = requestedSession != nullptr ? requestedSession : currentSession();
    if (session == nullptr) return;
    if (session->recordingState() == st::terminal::TerminalRecorder::State::Paused) session->resumeRecording();
    else session->pauseRecording();
    updateActions();
}

void MainWindow::stopLogging(st::terminal::TerminalSession* requestedSession) {
    auto* session = requestedSession != nullptr ? requestedSession : currentSession();
    if (session != nullptr) session->stopRecording();
    updateActions();
}

void MainWindow::setBroadcastModeFromUi(BroadcastMode mode) {
    if (mode == BroadcastMode::Disabled) {
        m_controller->setBroadcastMode(mode);
        return;
    }
    QSettings settings;
    if (!m_broadcastConfirmationShown && !settings.value(QStringLiteral("broadcast/dontAskAgain"), false).toBool()) {
        QMessageBox dialog(QMessageBox::Warning, tr("Broadcast keyboard input"),
                           tr("Keyboard input and pasted text will be sent to multiple terminals. A mistaken command can affect every selected server. Password and verification prompts are detected heuristically and suppress broadcast; detection is not guaranteed."),
                           QMessageBox::Ok | QMessageBox::Cancel, this);
        auto* dontAsk = new QCheckBox(tr("Don't ask again"), &dialog);
        dialog.setCheckBox(dontAsk);
        if (dialog.exec() != QMessageBox::Ok) {
            m_broadcastActions[static_cast<std::size_t>(m_controller->broadcastMode())]->setChecked(true);
            return;
        }
        m_broadcastConfirmationShown = true;
        if (dontAsk->isChecked()) settings.setValue(QStringLiteral("broadcast/dontAskAgain"), true);
    }
    m_controller->setBroadcastMode(mode);
    m_broadcastActions[static_cast<std::size_t>(mode)]->setChecked(true);
    statusBar()->showMessage(tr("Broadcast input is active: %1").arg(m_broadcastActions[static_cast<std::size_t>(mode)]->text()), 8000);
}

void MainWindow::chooseBroadcastPanes() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Select broadcast panes"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QListWidget(&dialog);
    const auto selected = m_controller->broadcastPanes();
    QSet<PaneId> selectedSet(selected.begin(), selected.end());
    for (const auto& tab : m_controller->workspace().tabs()) {
        for (PaneId paneId : m_controller->workspace().paneOrder(tab->id)) {
            const Pane* pane = m_controller->workspace().pane(paneId);
            auto* item = new QListWidgetItem(QStringLiteral("%1 — %2").arg(m_controller->tabTitle(tab->id),
                pane != nullptr ? QString::fromStdString(pane->title) : tr("Terminal")), list);
            item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(paneId));
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(selectedSet.contains(paneId) ? Qt::Checked : Qt::Unchecked);
        }
    }
    layout->addWidget(list);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(480, 400);
    if (dialog.exec() != QDialog::Accepted) {
        m_broadcastActions[static_cast<std::size_t>(m_controller->broadcastMode())]->setChecked(true);
        return;
    }
    std::vector<PaneId> panes;
    for (int i = 0; i < list->count(); ++i) {
        const auto* item = list->item(i);
        if (item->checkState() == Qt::Checked) panes.push_back(item->data(Qt::UserRole).toULongLong());
    }
    if (panes.empty()) {
        m_controller->setBroadcastMode(BroadcastMode::Disabled);
        m_broadcastActions[0]->setChecked(true);
        return;
    }
    m_controller->setBroadcastPanes(std::move(panes));
    setBroadcastModeFromUi(BroadcastMode::SelectedPanes);
}

void MainWindow::connectTerminalLoggingActions(TabId tab) {
    for (PaneId pane : m_controller->workspace().paneOrder(tab)) {
        ActiveTerminal* terminal = m_controller->terminal(pane);
        if (terminal == nullptr || terminal->view() == nullptr) continue;
        TerminalView* view = terminal->view();
        if (view->property("loggingActionsConnected").toBool()) continue;
        view->setProperty("loggingActionsConnected", true);
        auto* session = terminal->session();
        connect(view, &TerminalView::startLoggingRequested, this, [this, session] { startLogging(session); });
        connect(view, &TerminalView::toggleLoggingPauseRequested, this, [this, session] { toggleLoggingPause(session); });
        connect(view, &TerminalView::stopLoggingRequested, this, [this, session] { stopLogging(session); });
    }
}

void MainWindow::updateWindowTitle() {
    const TabId tab = m_controller->workspace().activeTabId();
    setWindowTitle(tab == kNoId ? tr("SecureTerminal") : tr("%1 - SecureTerminal").arg(m_controller->tabTitle(tab)));
}

void MainWindow::showTabMenu(TabId tab, const QPoint& globalPos) {
    const Workspace& ws = m_controller->workspace();
    const Tab* t = ws.tab(tab);
    if (t == nullptr) {
        return;
    }
    QMenu menu(this);
    menu.addAction(tr("New Tab"), this, [this] { m_controller->openLocal({}); });
    menu.addAction(tr("Close Tab"), this, [this, tab] { m_controller->closeTab(tab); });
    auto* left = menu.addAction(tr("Close Tabs to Left"), this, [this, tab] { m_controller->closeTabsToLeft(tab); });
    left->setEnabled(ws.tabIndex(tab).value_or(0) > 0);
    auto* others = menu.addAction(tr("Close Other Tabs"), this, [this, tab] { m_controller->closeOtherTabs(tab); });
    others->setEnabled(ws.tabs().size() > 1);
    auto* right = menu.addAction(tr("Close Tabs to Right"), this, [this, tab] { m_controller->closeTabsToRight(tab); });
    right->setEnabled(ws.tabIndex(tab).value_or(0) + 1 < ws.tabs().size());
    auto* all = menu.addAction(tr("Close All Tabs"), this, [this] { m_controller->closeAllTabs(); });
    all->setEnabled(!ws.tabs().empty());
    menu.addSeparator();
    const PaneId pane = t->activePane;
    auto* reconnect = menu.addAction(tr("Reconnect"), this, [this, pane] { m_controller->reconnect(pane); });
    reconnect->setEnabled(m_controller->canReconnect(pane));
#ifdef ST_HAVE_SSH
    menu.addAction(tr("Open SFTP"), this, [this, tab] {
        m_controller->activateTab(tab);
        openSftpForActivePane();
    });
#endif
    menu.addAction(tr("Rename Tab..."), this, [this, tab] { promptRename(tab); });
    menu.exec(globalPos);
}

void MainWindow::promptRename(TabId tab) {
    if (m_controller->workspace().tab(tab) == nullptr) {
        return;
    }
    bool ok = false;
    // Only the tab's runtime title changes; the saved session keeps its name (edit it in the session editor).
    const QString title = QInputDialog::getText(this, tr("Rename Tab"), tr("Tab title (empty restores the automatic title):"),
                                                QLineEdit::Normal, m_controller->tabTitle(tab), &ok);
    if (ok) {
        m_controller->renameTab(tab, title);
    }
}

// --------------------------------------------------------------- launching

bool MainWindow::openLocalShell(const QString& spec, const QString& workingDirectory) {
    return m_controller->openLocal(spec, Placement::NewTab, workingDirectory).has_value();
}

bool MainWindow::openSsh(const st::ssh::SshSessionConfig& config) {
    return m_controller->openSsh(config, Placement::NewTab).has_value();
}

bool MainWindow::openSavedSession(const QString& sessionId, Placement placement) {
    return m_controller->openSaved(sessionId, placement).has_value();
}

#ifdef ST_HAVE_SSH
bool MainWindow::openSftpForActivePane() {
    const Pane* pane = m_controller->workspace().pane(m_controller->workspace().activePane());
    if (pane == nullptr) {
        return false;
    }
    if (pane->kind == PaneKind::Saved) {
        return m_sftp->openForSaved(QString::fromStdString(pane->savedSessionId)).has_value();
    }
    if (const auto config = m_controller->unsavedSshConfig(pane->id)) {
        return m_sftp->openForConfig(*config, QString()).has_value();
    }
    statusBar()->showMessage(tr("SFTP needs an SSH connection; the active pane is not one."), 8000);
    return false;
}
#else
bool MainWindow::openSftpForActivePane() {
    statusBar()->showMessage(tr("This build does not include SSH support."), 8000);
    return false;
}
#endif

void MainWindow::openLoopbackDemo() {
    if (const auto pane = m_controller->openLoopback(Placement::NewTab)) {
        if (ActiveTerminal* t = m_controller->terminal(*pane)) {
            t->session()->enqueue(demos::script(QStringLiteral("hello")));
        }
    }
}

void MainWindow::setDataDirectory(const QString& dir) { m_controller->setDataDirectory(dir); }

#ifdef ST_HAVE_SSH
void MainWindow::quickConnect(const QString& prefill) {
    QuickConnectDialog dialog(this);
    if (!prefill.isEmpty()) {
        QString error;
        if (!dialog.setTarget(prefill, &error)) {
            statusBar()->showMessage(tr("Invalid address: %1").arg(error), 10000);
            return;
        }
    }
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const auto config = dialog.sessionConfig();
    if (!config) {
        return;
    }
    if (dialog.sftpRequested()) {
#ifdef ST_HAVE_SSH
        m_sftp->openForConfig(*config, QString());  // a file browser for this server; no terminal is opened
#endif
        return;
    }
    const Placement placement = toPlacement(dialog.placement());
    if (dialog.saveRequested() && m_manager != nullptr) {
        const auto draft = st::sessions::SessionLauncher::fromSshConfig(*config, st::ssh::displayName(*config));
        SessionEditorDialog editor(*m_manager, draft, true, m_shells, this);
        if (editor.exec() == QDialog::Accepted && !editor.savedId().empty()) {
            m_controller->openSaved(QString::fromStdString(editor.savedId()), placement);
        }
        return;
    }
    m_controller->openSsh(*config, placement);  // unsaved: Quick Connect never touches the database
}
#else
void MainWindow::quickConnect(const QString&) {
    statusBar()->showMessage(tr("This build does not include SSH support."), 10000);
}
#endif

// ------------------------------------------------------------ session dock

void MainWindow::setSessionManager(st::sessions::SessionManager* manager) {
    m_manager = manager;
    m_controller->setSessionManager(manager);
#ifdef ST_HAVE_SSH
    m_sftp->setSessionManager(manager);
    m_forwarding->setSessionManager(manager);
#endif
    if (m_browserDock != nullptr) {
        delete m_browserDock;  // also deletes the browser
        m_browserDock = nullptr;
        m_browser = nullptr;
    }
    if (manager == nullptr) {
        return;
    }
    m_browser = new SessionBrowser(*manager, m_shells, this);
    m_browserDock = new QDockWidget(tr("Sessions"), this);
    m_browserDock->setObjectName(QStringLiteral("sessionsDock"));
    m_browserDock->setWidget(m_browser);
    addDockWidget(Qt::LeftDockWidgetArea, m_browserDock);
    connect(m_browser, &SessionBrowser::connectRequested, this, [this](const QString& id) { openSavedSession(id); });
    connect(m_browser, &SessionBrowser::openRequested, this,
            [this](const QString& id, int mode) { openSavedSession(id, toPlacement(mode)); });
#ifdef ST_HAVE_SSH
    connect(m_browser, &SessionBrowser::sftpRequested, this, [this](const QString& id) { m_sftp->openForSaved(id); });
    connect(m_browser, &SessionBrowser::forwardingRequested, this, [this](const QString& id) { m_forwarding->openForSaved(id); });
#endif
    connect(m_browser, &SessionBrowser::statusMessage, this, [this](const QString& m) { statusBar()->showMessage(m, 8000); });
    m_browser->reload();
    restoreState(m_settings.windowState());

    auto* menu = menuBar()->addMenu(tr("&Sessions"));
    menu->addAction(m_browserDock->toggleViewAction());
    menu->addSeparator();
    menu->addAction(tr("New &SSH Session..."), this, [this] { m_browser->newSession(st::sessions::Protocol::Ssh); });
    menu->addAction(tr("New &Local Session..."), this, [this] { m_browser->newSession(st::sessions::Protocol::LocalShell); });
    menu->addAction(tr("New &Folder..."), this, [this] { m_browser->newFolder(); });
    menu->addSeparator();
#ifdef ST_HAVE_SSH
    menu->addAction(tr("Open S&FTP for Selected Session"), this, [this] { m_browser->openSftpForSelected(); });
    menu->addAction(tr("Port &Forwarding for Selected Session..."), this, [this] { m_browser->openForwardingForSelected(); });
    menu->addSeparator();
#endif
    menu->addAction(tr("&Import OpenSSH Configuration..."), this, [this] {
        OpenSshImportDialog dialog(*m_manager, QString::fromStdString(st::sshimport::defaultConfigPath()), this);
        dialog.exec();
        m_browser->reload();
    });
    menu->addSeparator();
    menu->addAction(tr("Terminal &Profiles..."), this, [this] {
        ProfilesDialog dialog(*m_manager, this);
        dialog.exec();
    });
    menu->addAction(tr("&Refresh"), QKeySequence(Qt::Key_F5), this, [this] { m_browser->reload(); });
    menu->addSeparator();

    // Startup behaviour: the settings live in SessionManager (application_settings); this is only a view of them.
    auto* startup = menu->addMenu(tr("S&tartup"));
    auto* group = new QActionGroup(startup);
    struct Mode {
        const char* text;
        bool local;
        bool restore;
    };
    const auto current = manager->applicationSettings();
    for (const Mode& m : {Mode{"Open a local terminal", true, false}, Mode{"Empty workspace", false, false},
                          Mode{"Restore previous workspace", true, true}}) {
        QAction* a = startup->addAction(tr(m.text));
        a->setCheckable(true);
        group->addAction(a);
        a->setChecked(current.ok() && current.value().openLocalShellAtStartup == m.local &&
                      current.value().restoreWorkspaceAtStartup == m.restore);
        connect(a, &QAction::triggered, this, [this, m] {
            auto s = m_manager->applicationSettings();
            if (!s.ok()) return;
            auto settings = s.value();
            settings.openLocalShellAtStartup = m.local;
            settings.restoreWorkspaceAtStartup = m.restore;
            if (auto st = m_manager->updateApplicationSettings(settings); !st.ok()) {
                statusBar()->showMessage(QString::fromStdString(st.error().message), 8000);
            }
        });
    }
}

RestoreReport MainWindow::restoreWorkspace() {
    const auto handler = [this](const MissingSession& missing) {
        MissingDecision decision;
        QMessageBox box(QMessageBox::Warning, tr("Restore workspace"),
                        tr("The saved session \"%1\" no longer exists. What should happen to its pane?").arg(missing.title), {}, this);
        auto* remove = box.addButton(tr("Remove"), QMessageBox::DestructiveRole);
        auto* edit = box.addButton(tr("Open editor"), QMessageBox::ActionRole);
        box.addButton(tr("Cancel (keep an empty pane)"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() == remove) {
            decision.action = MissingAction::Remove;
        } else if (box.clickedButton() == edit && m_manager != nullptr) {
            st::sessions::SavedSession draft;
            draft.name = missing.title.toStdString();
            draft.protocol = st::sessions::Protocol::Ssh;
            SessionEditorDialog editor(*m_manager, draft, true, m_shells, this);
            if (editor.exec() == QDialog::Accepted && !editor.savedId().empty()) {
                decision.action = MissingAction::Rebind;
                decision.newSessionId = QString::fromStdString(editor.savedId());
            }
        }
        return decision;
    };
    return m_controller->restoreWorkspace(handler);
}

// ------------------------------------------------------------------- demos

void MainWindow::runDemo(const QString& name) {
    if (auto* s = currentSession()) {
        const QByteArray bytes = demos::script(name);
        if (!bytes.isEmpty()) {
            s->enqueue(bytes);
        }
    }
}

void MainWindow::sendText(const QString& script) {
    if (auto* s = currentSession()) {
        const std::string bytes = st::term::TerminalHarness::decodeScript(script.toStdString());
        s->sendBytes(QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size())));
    }
}

void MainWindow::startLargeOutput(int lines) {
    m_largeTarget = currentSession();
    m_largeTotal = lines;
    m_largeDone = 0;
    m_largeTimer.start();
    ST_INFO("demo", "large output started: {} lines", lines);
}

void MainWindow::produceLargeOutput() {
    if (m_largeTarget.isNull()) {
        m_largeTimer.stop();
        return;
    }
    constexpr qint64 kMaxPending = 1 << 20;
    constexpr int kChunkLines = 2000;
    if (m_largeDone < m_largeTotal && m_largeTarget->pendingBytes() < kMaxPending) {
        const int n = std::min(kChunkLines, m_largeTotal - m_largeDone);
        m_largeTarget->enqueue(demos::numberedLines(m_largeDone, n));
        m_largeDone += n;
    }
    if (m_largeDone >= m_largeTotal) {
        m_largeTimer.stop();
        ST_INFO("demo", "large output finished");
    }
}

void MainWindow::setStressEnabled(bool enabled) {
    if (enabled) {
        m_stressFrame = 0;
        if (auto* v = currentView()) {
            m_lastPainted = v->paintedFrames();
        }
        m_fpsTimer.restart();
        m_stressTimer.start();
    } else {
        m_stressTimer.stop();
    }
}

void MainWindow::produceStressFrame() {
    auto* s = currentSession();
    if (s == nullptr || s->pendingBytes() > 256 * 1024) {
        return;
    }
    const auto& term = s->terminal();
    s->enqueue(demos::fullScreenFrame(term.cols(), term.rows(), m_stressFrame++));
}

// ------------------------------------------------------------------ status

void MainWindow::updateStatus() {
    updateActions();
    const ActiveTerminal* active = m_controller->activeTerminal();
    if (active == nullptr) {
        m_status->setText(tr("No terminals open (Ctrl+Shift+T)"));
        return;
    }
    auto* view = active->view();
    auto* session = active->session();
    const auto& term = session->terminal();
    const double seconds = std::max(0.001, m_fpsTimer.restart() / 1000.0);
    const qint64 painted = view->paintedFrames();
    m_fps = static_cast<double>(painted - m_lastPainted) / seconds;
    m_lastPainted = painted;

    QString text = QString::fromLatin1(toString(active->status())) + QStringLiteral("   ");
    if (m_controller->queuedLaunches() > 0) {
        text += tr("%1 waiting to connect   ").arg(m_controller->queuedLaunches());
    }
    text += tr("%1x%2   history %3 lines").arg(term.cols()).arg(term.rows()).arg(term.scrollbackSize());
    if (term.alternateScreenActive()) {
        text += tr("   [alternate screen]");
    }
    if (session->pendingBytes() > 0) {
        text += tr("   parsing: %1 KB queued").arg(session->pendingBytes() / 1024);
    }
    if (m_stressTimer.isActive()) {
        text += tr("   %1 paints/s").arg(m_fps, 0, 'f', 0);
    }
    if (m_largeTimer.isActive()) {
        text += tr("   generating %1/%2").arg(m_largeDone).arg(m_largeTotal);
    }
    const auto recording = session->recordingState();
    if (recording == st::terminal::TerminalRecorder::State::Recording) text += tr("   ● RAW LOGGING");
    else if (recording == st::terminal::TerminalRecorder::State::Paused) text += tr("   ‖ LOGGING PAUSED");
    else if (recording == st::terminal::TerminalRecorder::State::Failed)
        text += tr("   LOGGING FAILED: %1").arg(session->recorder()->errorString());
    const auto broadcast = m_controller->broadcastMode();
    if (broadcast != BroadcastMode::Disabled) {
        const QString label = m_broadcastActions[static_cast<std::size_t>(broadcast)]->text();
        text = tr("⚠ BROADCAST INPUT ACTIVE — %1   |   ").arg(label) + text;
        m_status->setStyleSheet(QStringLiteral("QLabel { background-color: #b3261e; color: white; font-weight: bold; padding: 2px 5px; }"));
    } else {
        m_status->setStyleSheet({});
    }
    m_status->setText(text);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    m_largeTimer.stop();
    m_stressTimer.stop();
    m_settings.setWindowGeometry(saveGeometry());
    m_settings.setWindowState(saveState());
    m_settings.sync();
    // 1. save the layout and stop accepting launches, 2. ask every terminal to stop (non-blocking), 3. release them.
#ifdef ST_HAVE_SSH
    m_forwarding->shutdown();  // immediate: listeners close, workers are joined without waiting for I/O
    m_sftp->shutdown();  // immediate: cancels transfers and shuts the sockets down; workers are joined without waiting for I/O
#endif
    m_controller->shutdown();
    m_controller->destroyAllTerminals();
    event->accept();
}

}  // namespace st::ui

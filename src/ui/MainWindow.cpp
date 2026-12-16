#include "ui/MainWindow.h"
#include "ui/TextFileDialogs.h"

#include <QActionGroup>
#include <algorithm>
#include <set>
#include <thread>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDockWidget>
#include <QDateTime>
#include <QDir>
#include <QDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFile>
#include <QEventLoop>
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
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPushButton>
#include <QStatusBar>
#include <QToolBar>
#include <QSet>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>
#include <QHeaderView>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>

#include "app/Settings.h"
#include "common/Logger.h"
#include "sessions/SessionLauncher.h"
#include "sessions/SessionManager.h"
#include "terminal/LogFileName.h"
#include "terminal/TerminalSession.h"
#include "terminal/core/Harness.h"
#include "ui/ActiveTerminal.h"
#include "conn/SerialTransport.h"
#include "ui/AppStyle.h"
#include "ui/ButtonBar.h"
#include "ui/CommandHistory.h"
#include "ui/CommandPanel.h"
#include "ui/CommandWindow.h"
#include "ui/ActiveSessionsPanel.h"
#include "ui/AutoStartDialog.h"
#include "ui/CredentialSetsDialog.h"
#include "ui/DelimitedImportDialog.h"
#include "ui/LockWidgets.h"
#include "ui/Question.h"
#include "ui/Scratchpad.h"
#include "platform/windows/PuttyRegistry.h"
#include "security/SecureString.h"
#include "sessions/OtherImports.h"
#include "sessions/SecureCrtImport.h"
#include "ui/CommandPalette.h"
#include "ui/ConnectBar.h"
#include "ui/SnapshotDialogs.h"
#include "ui/TrayController.h"
#include "ssh/SshUri.h"
#include "workspace/WorkspaceState.h"
#include "ui/DialogRules.h"
#include "ui/MacroDialogs.h"
#include "ui/MacroRunner.h"
#include "ui/ProfilesDialog.h"
#include "ui/SessionBrowser.h"
#include "ui/SessionEditorDialog.h"
#include "ui/ShortcutEditorDialog.h"
#include "ui/TerminalTransfer.h"
#include "ui/TransferProgressDelegate.h"
#ifdef ST_HAVE_SSH
#include "ui/ForwardingController.h"
#include "ui/ForwardingView.h"
#include "ui/KeyGenDialog.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"
#endif
#include "ui/OpenSshImportDialog.h"
#include "ui/SessionImportDialog.h"
#include "sessions/Portability.h"
#include "ui/TerminalDemos.h"
#include "ui/AboutDialog.h"
#include "ui/Preferences.h"
#include "app/Version.h"
#include "ui/WindowManager.h"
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
    installAppStyle();
    {
        // Customised shortcuts (settings.ini [shortcuts]). Invalid, reserved or conflicting entries fall back to defaults.
        QStringList rejected;
        setActiveShortcuts(ShortcutMap::fromOverrides(m_settings.shortcutOverrides(), &rejected));
        for (const QString& r : rejected) ST_WARN("ui", "ignored shortcut setting: {}", r.toStdString());
    }
    installDialogKeyboardRules();  // Tab leaves text fields and tables in every dialog (Phase 12)
    m_owned = std::make_unique<WindowManager>(settings, this);
    m_app = m_owned.get();
    m_window = m_app->controller().workspace().activeWindowId();
    build();
    restoreGeometry(m_settings.windowGeometry());
    restoreState(m_settings.windowState());
}

MainWindow::MainWindow(WindowManager& app, WindowId window) : m_settings(app.settings()), m_app(&app), m_window(window) {
    build();
    restoreState(m_settings.windowState());  // the arrangement of docks and bars, not the position
}

void MainWindow::build() {
    setWindowTitle(tr("SecureTerminal"));
    resize(1100, 700);

    m_controller = &m_app->controller();
    m_shells = m_controller->shells();
    m_view = new WorkspaceView(*m_controller, this, m_window);
    setCentralWidget(m_view);

#ifdef ST_HAVE_SSH
    // SFTP browsers live in a dock of their own (they are not terminal panes) and have their own controller.
    m_sftp = &m_app->sftp();
    m_sftpTabs = new QTabWidget(this);
    m_sftpTabs->setTabsClosable(true);
    m_sftpTabs->setDocumentMode(true);
    m_sftpDock = new QDockWidget(tr("SFTP"), this);
    m_sftpDock->setObjectName(QStringLiteral("sftpDock"));
    m_sftpDock->setWidget(m_sftpTabs);
    addDockWidget(Qt::BottomDockWidgetArea, m_sftpDock);
    m_sftpDock->hide();
    connect(m_sftp, &SftpController::opened, this, [this](SftpController::Id id, SftpBrowser* browser, const QString& title) {
        if (m_app->activeWindow() != this) return;  // it opens in the window it was asked for in
        browser->setProperty("sftpId", static_cast<qulonglong>(id));
        browser->remoteEditor()->setEditorProgram(m_settings.uiOptions().remoteEditor);
        addSftpTab(browser, title);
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
    connect(m_sftp, &SftpController::errorOccurred, this, [this](const QString& m) {
        if (m_app->activeWindow() == this) statusBar()->showMessage(m, 12000);
    });

    // Port forwarding is its own subsystem with its own dock (not a terminal pane, not part of the workspace model).
    m_forwarding = &m_app->forwarding();
    m_fwdTabs = new QTabWidget(this);
    m_fwdTabs->setTabsClosable(true);
    m_fwdTabs->setDocumentMode(true);
    m_fwdDock = new QDockWidget(tr("Port Forwarding"), this);
    m_fwdDock->setObjectName(QStringLiteral("forwardingDock"));
    m_fwdDock->setWidget(m_fwdTabs);
    addDockWidget(Qt::BottomDockWidgetArea, m_fwdDock);
    m_fwdDock->hide();
    connect(m_forwarding, &ForwardingController::opened, this, [this](const QString& sessionId, ForwardingView* view, const QString& title) {
        // One view per session: asked for again, it comes to the window that asks.
        if (m_app->activeWindow() != this) {
            const int elsewhere = m_fwdTabs->indexOf(view);
            if (elsewhere >= 0) m_fwdTabs->removeTab(elsewhere);
            if (m_fwdTabs->count() == 0) m_fwdDock->hide();
            return;
        }
        view->setProperty("sessionId", sessionId);
        addForwardingTab(view, title);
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
    connect(m_forwarding, &ForwardingController::errorOccurred, this, [this](const QString& m) {
        if (m_app->activeWindow() == this) statusBar()->showMessage(m, 12000);
    });
    connect(m_fwdTabs, &QTabWidget::tabCloseRequested, this, [this](int index) {
        m_forwarding->close(m_fwdTabs->widget(index)->property("sessionId").toString());
    });
    connect(m_sftpTabs, &QTabWidget::tabCloseRequested, this, [this](int index) {
        claim();
        m_sftp->requestClose(m_sftpTabs->widget(index)->property("sftpId").toULongLong());  // asks about unsaved edits (Phase 13)
    });
    buildTransfersDock();
#endif
    buildActiveSessionsDock();
    buildCommandDocks();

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
    buildToolBar();
    buildHelpMenu();
    connectController();
    updateActions();
}

MainWindow::~MainWindow() { m_owned.reset(); }

PaneId MainWindow::activePane() const { return m_controller->workspace().activePane(m_window); }
TabId MainWindow::activeTab() const { return m_controller->workspace().activeTabId(m_window); }
// None while it is locked: logging, transfers and serial commands of this window find nothing to act on then.
ActiveTerminal* MainWindow::currentTerminal() const { return m_controller->isLocked(activePane()) ? nullptr : m_controller->terminal(activePane()); }

void MainWindow::claim() {
    if (!m_released) m_controller->setActiveWindow(m_window);
}

int MainWindow::tabCount() const { return static_cast<int>(m_controller->workspace().windowTabs(m_window).size()); }

TerminalView* MainWindow::currentView() const {
    const ActiveTerminal* t = currentTerminal();
    return t != nullptr ? t->view() : nullptr;
}

TerminalTransfer* MainWindow::currentTransfer() const {
    const ActiveTerminal* t = currentTerminal();
    return t != nullptr ? t->transfer() : nullptr;
}

void MainWindow::buildActiveSessionsDock() {
    m_activePanel = new ActiveSessionsPanel(
        *m_controller,
        [this](const std::string& sessionId) {
#ifdef ST_HAVE_SSH
            return m_sftp->unsavedEditsOf(sessionId);
#else
            (void)sessionId;
            return 0;
#endif
        },
        this);
    m_activeDock = new QDockWidget(tr("Active Sessions"), this);
    m_activeDock->setObjectName(QStringLiteral("activeSessionsDock"));
    m_activeDock->setWidget(m_activePanel);
    addDockWidget(Qt::BottomDockWidgetArea, m_activeDock);
#ifdef ST_HAVE_SSH
    tabifyDockWidget(m_sftpDock, m_activeDock);  // as the other docks at the bottom
#endif
    m_activeDock->hide();
    connect(m_activePanel, &ActiveSessionsPanel::showPane, this, &MainWindow::showPaneAnywhere);
    connect(m_activePanel, &ActiveSessionsPanel::lockRequested, this, [this](const std::vector<PaneId>& panes) { openLockDialog(LockScope::Pane, panes); });
}

// --------------------------------------------------- commands (docs/productivity/commands.md)

void MainWindow::buildCommandDocks() {
    m_commandDock = new QDockWidget(tr("Command Manager"), this);
    m_commandDock->setObjectName(QStringLiteral("commandManagerDock"));
    addDockWidget(Qt::RightDockWidgetArea, m_commandDock);
    m_commandDock->hide();
    m_commandWindow = new CommandWindow(*m_controller, m_app->commandHistory(), m_window, this);
    m_commandWindow->selectedPanes = [this] { return m_activePanel->selected(); };
    m_commandWindow->confirmSeveral = [this](int) { return confirmBroadcast(); };
    m_commandWindowDock = new QDockWidget(tr("Command Window"), this);
    m_commandWindowDock->setObjectName(QStringLiteral("commandWindowDock"));
    m_commandWindowDock->setWidget(m_commandWindow);
    m_commandWindow->setFocusProxy(m_commandWindow->editor());
    addDockWidget(Qt::BottomDockWidgetArea, m_commandWindowDock);
    tabifyDockWidget(m_activeDock, m_commandWindowDock);
    m_commandWindowDock->hide();
    connect(m_commandWindow, &CommandWindow::message, this, [this](const QString& m) { statusBar()->showMessage(m, 10000); });
    connect(m_commandWindow, &CommandWindow::storeHistoryRequested, this, [this](bool on) {
        m_settings.setStoreCommandHistory(on);
        m_settings.sync();
        m_app->applyCommandHistoryOption();
    });
    connect(m_activePanel->view()->selectionModel(), &QItemSelectionModel::selectionChanged, m_commandWindow, &CommandWindow::refresh);
}

ButtonBar* MainWindow::makeButtonBar(const std::string& folder) {
    auto* bar = new ButtonBar(m_manager, *m_controller, this);
    if (!folder.empty()) bar->setObjectName(QStringLiteral("buttonBar-") + QString::fromStdString(folder));
    bar->setWindow(m_window);
    bar->setFolder(folder);
    connect(bar, &ButtonBar::message, this, [this](const QString& m) { statusBar()->showMessage(m, 10000); });
    connect(bar, &ButtonBar::editRequested, this, [this](const st::sessions::MacroButton& b) { editButton(b); });
    connect(bar, &ButtonBar::manageRequested, this, &MainWindow::openMacroManager);
    connect(bar, &ButtonBar::folderGone, this, [this] { setButtonBars(buttonBars()); });
    return bar;
}

std::vector<std::string> MainWindow::buttonBars() const {
    std::vector<std::string> out;
    if (m_buttonBar != nullptr && !m_buttonBar->folder().empty()) out.push_back(m_buttonBar->folder());
    for (const ButtonBar* bar : m_moreBars) {
        if (!bar->folder().empty()) out.push_back(bar->folder());
    }
    return out;
}

void MainWindow::setButtonBars(const std::vector<std::string>& folders) {
    if (m_buttonBar == nullptr) return;
    const bool visible = !m_buttonBar->isHidden() || std::any_of(m_moreBars.begin(), m_moreBars.end(), [](const ButtonBar* b) { return !b->isHidden(); });
    for (ButtonBar* bar : std::exchange(m_moreBars, {})) {
        removeToolBar(bar);
        bar->deleteLater();
    }
    m_buttonBar->setFolder(folders.empty() ? std::string() : folders.front());
    for (std::size_t i = 1; i < folders.size(); ++i) {
        ButtonBar* bar = makeButtonBar(folders[i]);
        connect(bar, &ButtonBar::newButtonRequested, this, [this, bar] {
            st::sessions::MacroButton b;
            b.folderId = bar->folder();
            editButton(b);
        });
        addToolBar(Qt::TopToolBarArea, bar);
        m_moreBars.push_back(bar);
    }
    showButtonBars(visible);
}

void MainWindow::showButtonBars(bool visible) {
    if (m_buttonBar == nullptr) return;
    m_buttonBar->setVisible(visible && !m_buttonBar->folder().empty());
    for (ButtonBar* bar : m_moreBars) bar->setVisible(visible && !bar->folder().empty());
}

void MainWindow::chooseButtonBar(const std::string& folder, bool show) {
    auto bars = buttonBars();
    const auto at = std::find(bars.begin(), bars.end(), folder);
    if (show == (at != bars.end())) return;
    if (show) bars.push_back(folder);
    else bars.erase(at);
    setButtonBars(bars);
    if (show) {
        showButtonBars(true);
        m_settings.setButtonBarVisible(true);
    }
    QStringList remembered;
    for (const auto& id : bars) remembered << QString::fromStdString(id);
    m_settings.setButtonBars(remembered);
    m_controller->saveWorkspace();
    updateActions();
}

// ---------------------------------------------------------------- locks

void MainWindow::openLockDialog(LockScope scope, std::vector<PaneId> panes) {
    claim();
    if (scope == LockScope::Pane && panes.empty()) panes.push_back(activePane());
    std::erase_if(panes, [this](PaneId p) { return m_controller->workspace().pane(p) == nullptr || m_controller->isLocked(p); });
    if (scope == LockScope::Pane ? panes.empty() : m_controller->windowLockScope(m_window) != LockScope::None) return;
    LockDialog dialog(*m_controller, scope, std::move(panes), m_window, this);
    dialog.exec();
}

// The menu, the tool bars and the docks are disabled. With the output hidden the panel covers the window, and what the docks
// and the tabs contain (an SFTP listing, the session list, the terminals) is hidden as well: covered widgets still answer UI
// Automation. The docks and the centre themselves stay, so nothing in the window changes its size.
void MainWindow::coverForLock() {
    const auto disable = [this](QWidget* w) {
        if (!w->isEnabled()) return;
        w->setEnabled(false);
        m_lock.disabled << w;
    };
    const auto hide = [this](QWidget* w) {
        if (w == nullptr || w->isHidden()) return;
        w->hide();
        m_lock.covered << w;
    };
    disable(menuBar());
    for (auto* bar : findChildren<QToolBar*>(Qt::FindDirectChildrenOnly)) {
        if (bar != m_lockBar) disable(bar);
    }
    for (auto* dock : findChildren<QDockWidget*>(Qt::FindDirectChildrenOnly)) {
        disable(dock);
        if (m_lock.hidden) hide(dock->isFloating() ? static_cast<QWidget*>(dock) : dock->widget());
    }
    if (m_lock.hidden) hide(m_view->tabWidget());
}

void MainWindow::updateWindowLock() {
    if (m_released) return;
    const LockScope scope = m_controller->windowLockScope(m_window);
    const bool hidden = scope != LockScope::None && m_controller->isWindowOutputHidden(m_window);
    if (scope == m_lock.scope && hidden == m_lock.hidden) return;
    setUpdatesEnabled(false);
    if (m_lock.scope != LockScope::None) {
        const WindowLock before = std::exchange(m_lock, {});
        if (m_lockPanel != nullptr) m_lockPanel->hide();
        if (m_lockBar != nullptr) {
            removeToolBar(m_lockBar);
            m_lockBar->deleteLater();  // with the panel in it
            m_lockBar = nullptr;
        } else if (m_lockPanel != nullptr) {
            m_lockPanel->deleteLater();
        }
        m_lockPanel = nullptr;
        for (const auto& w : before.disabled) {
            if (w) w->setEnabled(true);
        }
        for (const auto& w : before.covered) {
            if (w) w->show();
        }
        for (QAction* a : before.actions) a->setEnabled(true);  // updateActions() below sets the ones that depend on something
    }
    if (scope != LockScope::None) {
        m_lock.state = saveState();
        m_lock.scope = scope;
        m_lock.hidden = hidden;
        m_lockPanel = new LockPanel(*m_controller, scope, m_window, !hidden, this);
        m_lockPanel->setText(scope == LockScope::All ? (hidden ? tr("SecureTerminal is locked.\nLocking does not end connections.") : tr("All windows are locked"))
                                                     : (hidden ? tr("This window is locked.\nLocking does not end connections.") : tr("This window is locked")));
        coverForLock();
        if (hidden) {
            m_lockPanel->setGeometry(rect());
            m_lockPanel->show();
            m_lockPanel->raise();
        } else {
            m_lockBar = new QToolBar(tr("Locked"), this);
            m_lockBar->setObjectName(QStringLiteral("lockBar"));
            m_lockBar->setMovable(false);
            m_lockBar->toggleViewAction()->setEnabled(false);
            m_lockBar->addWidget(m_lockPanel);
            addToolBar(Qt::TopToolBarArea, m_lockBar);
        }
        m_lockPanel->setFocus();
    } else if (auto* v = currentView()) {
        v->setFocus();
    }
    setUpdatesEnabled(true);
    updateActions();
    updateWindowTitle();
    LockWatch::instance().setWindowLocked(this, scope != LockScope::None);  // dialogs that are still open over it are cancelled
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    if (m_lockPanel != nullptr && m_lockBar == nullptr) m_lockPanel->setGeometry(rect());
}

void MainWindow::showPaneAnywhere(PaneId pane) {
    MainWindow* w = m_app->windowOfPane(pane);
    if (w == nullptr) return;
    m_controller->setActiveWindow(w->windowId());
    m_controller->focusPane(pane);
    if (w->isVisible()) {
        if (w->isMinimized()) w->setWindowState(w->windowState() & ~Qt::WindowMinimized);
        w->raise();
        w->activateWindow();
    } else {
        m_app->tray().showWindow(*w);
    }
    if (TerminalView* view = w->currentView()) view->setFocus();
}

#ifdef ST_HAVE_SSH
void MainWindow::buildTransfersDock() {
    // Terminal file transfers of all panes in one table (the SFTP browsers keep their own).
    auto* panel = new QWidget(this);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(2, 2, 2, 2);
    m_xferView = new QTableView(panel);
    m_xferView->setObjectName(QStringLiteral("terminalTransferView"));
    m_xferView->setModel(terminalTransferModel());
    m_xferView->setItemDelegate(new TransferProgressDelegate(m_xferView));
    m_xferView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_xferView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_xferView->verticalHeader()->hide();
    m_xferView->horizontalHeader()->setStretchLastSection(true);
    m_xferView->setColumnWidth(st::sftp::SftpTransferModel::Name, 220);
    m_xferView->setColumnWidth(st::sftp::SftpTransferModel::Progress, 150);
    m_xferView->setColumnWidth(st::sftp::SftpTransferModel::Size, 160);
    auto* buttons = new QHBoxLayout;
    auto* cancel = new QPushButton(tr("Cancel"), panel);
    cancel->setObjectName(QStringLiteral("cancelTerminalTransfer"));
    auto* clear = new QPushButton(tr("Clear Finished"), panel);
    buttons->addWidget(cancel);
    buttons->addWidget(clear);
    buttons->addStretch(1);
    layout->addLayout(buttons);
    layout->addWidget(m_xferView);
    connect(cancel, &QPushButton::clicked, this, &MainWindow::cancelSelectedTerminalTransfers);
    connect(clear, &QPushButton::clicked, this, [this] { terminalTransferModel()->clearFinished(); });
    m_xferDock = new QDockWidget(tr("Terminal Transfers"), this);
    m_xferDock->setObjectName(QStringLiteral("terminalTransfersDock"));
    m_xferDock->setWidget(panel);
    addDockWidget(Qt::BottomDockWidgetArea, m_xferDock);
    // The bottom docks share the full width as tabs (Phase 12 gallery: side by side, the Port Forwarding dock cut off
    // its status and columns). Each is raised when it is used; a layout the user arranged is restored over this.
    tabifyDockWidget(m_sftpDock, m_fwdDock);
    tabifyDockWidget(m_sftpDock, m_xferDock);
    m_xferDock->hide();
}

st::sftp::SftpTransferModel* MainWindow::terminalTransferModel() const noexcept { return m_app->transferModel(); }

void MainWindow::showTerminalTransfers() {
    if (m_lock.scope != LockScope::None) return;
    m_xferDock->show();
    m_xferDock->raise();
}

void MainWindow::cancelSelectedTerminalTransfers() {
    const st::sftp::SftpTransferModel* model = terminalTransferModel();
    QList<QModelIndex> rows = m_xferView->selectionModel() != nullptr ? m_xferView->selectionModel()->selectedRows() : QList<QModelIndex>{};
    if (rows.isEmpty() && model->rowCount() == 1) rows.push_back(model->index(0, 0));
    for (const QModelIndex& index : rows) m_app->cancelTransfer(model->idAt(index.row()));
}

void MainWindow::addSftpTab(QWidget* browser, const QString& title) {
    m_sftpTabs->setCurrentIndex(m_sftpTabs->addTab(browser, title));
    m_sftpDock->show();
    m_sftpDock->raise();
    if (m_lock.scope != LockScope::None) coverForLock();  // it came from another window that closed
    connect(static_cast<SftpBrowser*>(browser), &SftpBrowser::statusMessage, this, [this](const QString& m) { statusBar()->showMessage(m, 8000); });
}

void MainWindow::addForwardingTab(QWidget* view, const QString& title) {
    int index = m_fwdTabs->indexOf(view);
    if (index < 0) index = m_fwdTabs->addTab(view, title);
    m_fwdTabs->setCurrentIndex(index);
    m_fwdDock->show();
    m_fwdDock->raise();
    if (m_lock.scope != LockScope::None) coverForLock();
}
#endif

st::conn::SerialTransport* MainWindow::currentSerial() const {
    const ActiveTerminal* t = currentTerminal();
    return t != nullptr ? qobject_cast<st::conn::SerialTransport*>(t->streamTransport()) : nullptr;
}

TerminalSession* MainWindow::currentSession() const {
    const ActiveTerminal* t = currentTerminal();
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
    a->setShortcutContext(Qt::WindowShortcut);
    if (def.installAsShortcut) {
        QMainWindow::addAction(a);  // active even when the menu is not open
    }
    connect(a, &QAction::triggered, this, [this, h = std::move(handler)] {
        claim();
        h();
    });
    m_actions[static_cast<int>(id)] = a;
    applyShortcut(id);
    return a;
}

void MainWindow::applyShortcut(ActionId id) {
    QAction* a = action(id);
    if (a == nullptr) return;
    const ActionDef& def = actionDef(id);
    const QList<QKeySequence> keys = activeShortcuts().keys(id);
    if (def.installAsShortcut) {
        a->setShortcuts(keys);
    } else {
        // Terminal-category chords are handled by the focused terminal view; the menu only shows them.
        a->setText(keys.isEmpty() ? tr(def.text) : tr(def.text) + QLatin1Char('\t') + keys.first().toString(QKeySequence::NativeText));
    }
}

void MainWindow::openShortcutEditor() {
    ShortcutEditorDialog dialog(activeShortcuts(), this);
    if (dialog.exec() != QDialog::Accepted) return;
    setActiveShortcuts(dialog.result());
    m_settings.setShortcutOverrides(dialog.result().overrides());
    m_settings.sync();
    for (MainWindow* w : m_app->windows()) {
        for (const ActionDef& d : actionDefs()) w->applyShortcut(d.id);
    }
    statusBar()->showMessage(tr("Keyboard shortcuts updated"), 5000);
}

void MainWindow::buildActions() {
    WorkspaceController* c = m_controller;
    const auto activeTab = [this] { return this->activeTab(); };

    addAction(ActionId::NewTab, [this] { m_controller->openLocal({}); });
    addAction(ActionId::CloseTab, [c, activeTab] { c->closeTab(activeTab()); });
    addAction(ActionId::CloseTabIfEnded, [this, c, activeTab] {
        // Ctrl+W belongs to the shell while the session lives (readline delete-word, vim window prefix).
        const Pane* p = c->workspace().pane(activePane());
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
    addAction(ActionId::RenameTab, [this] { promptRename(this->activeTab()); });
    for (int i = 0; i < 9; ++i) {
        addAction(static_cast<ActionId>(static_cast<int>(ActionId::SelectTab1) + i), [c, i] { c->activateTabAt(i); });
    }
    addAction(ActionId::SplitHorizontal, [c] { c->splitActivePane(SplitDirection::Horizontal); });
    addAction(ActionId::SplitVertical, [c] { c->splitActivePane(SplitDirection::Vertical); });
    addAction(ActionId::ClosePane, [this, c] { c->closePane(activePane()); });
    // Windows, moving and cloning (Phase 15).
    using CloneTo = WorkspaceController::CloneTo;
    addAction(ActionId::NewWindow, [this] { m_app->newWindow(); });
    addAction(ActionId::CloseWindow, [this] { close(); });
    addAction(ActionId::MoveTabToNewWindow, [c, activeTab] { c->moveTabToNewWindow(activeTab()); });
    addAction(ActionId::MovePaneToNewTab, [this, c] { c->movePaneToNewTab(activePane()); });
    addAction(ActionId::MovePaneToNewWindow, [this, c] { c->movePaneToNewWindow(activePane()); });
    addAction(ActionId::CloneTab, [this, c] { c->clone(activePane(), CloneTo::NewTab); });
    addAction(ActionId::CloneSplit, [this, c] { c->clone(activePane(), CloneTo::Split); });
    addAction(ActionId::CloneWindow, [this, c] { c->clone(activePane(), CloneTo::NewWindow); });
    addAction(ActionId::FullScreen, [this] { setFullScreen(!isFullScreen()); });
    addAction(ActionId::AlwaysOnTop, [this] { setAlwaysOnTop(!m_alwaysOnTop); });
    addAction(ActionId::FocusConnectBar, [this] { if (m_connectBar != nullptr) m_connectBar->focusField(); });
    addAction(ActionId::ToggleConnectBar, [this] {
        if (m_connectBar == nullptr) return;
        m_connectBar->setVisible(!m_connectBar->isVisible());
        m_settings.setConnectBarVisible(m_connectBar->isVisible());
        updateActions();
    });
    addAction(ActionId::SaveSnapshot, [this] { saveSnapshot(); });
    addAction(ActionId::ManageSnapshots, [this] { manageSnapshots(); });
    addAction(ActionId::NewScratchpad, [this] {
        claim();
        if (const auto pane = m_controller->openScratchpad()) m_controller->scratchpad(*pane)->setFocus();
    });
    addAction(ActionId::OpenScratchpad, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Open Text File"), QString(), tr("Text files (*.txt *.md *.log *.csv *.cfg *.conf *.ini);;All files (*)"));
        if (path.isEmpty()) return;
        claim();
        if (const auto pane = m_controller->openScratchpad(path)) m_controller->scratchpad(*pane)->setFocus();
    });
    addAction(ActionId::SaveScratchpadAs, [this] {
        if (Scratchpad* pad = m_controller->scratchpad(activePane())) pad->saveAs();
    });
    addAction(ActionId::LockSession, [this] { openLockDialog(LockScope::Pane); });
    addAction(ActionId::LockWindow, [this] { openLockDialog(LockScope::Window); });
    addAction(ActionId::LockAll, [this] { openLockDialog(LockScope::All); });
    addAction(ActionId::ToggleActiveSessions, [this] {
        m_activeDock->setVisible(m_activeDock->isHidden());
        if (!m_activeDock->isHidden()) m_activeDock->raise();
    });
    {
        // The action is the receiver: docks still change their visibility while the window is being taken apart.
        QAction* toggle = action(ActionId::ToggleActiveSessions);
        toggle->setCheckable(true);
        connect(m_activeDock, &QDockWidget::visibilityChanged, toggle, [toggle, dock = m_activeDock] { toggle->setChecked(!dock->isHidden()); });
    }
    const auto toggles = [this](ActionId id, QDockWidget* dock) {
        addAction(id, [dock] {
            dock->setVisible(dock->isHidden());
            if (!dock->isHidden()) {
                dock->raise();
                if (dock->widget() != nullptr) dock->widget()->setFocus();
            }
        });
        QAction* toggle = action(id);
        toggle->setCheckable(true);
        connect(dock, &QDockWidget::visibilityChanged, toggle, [toggle, dock] { toggle->setChecked(!dock->isHidden()); });
    };
    toggles(ActionId::ToggleCommandManager, m_commandDock);
    toggles(ActionId::ToggleCommandWindow, m_commandWindowDock);
    action(ActionId::ToggleConnectBar)->setCheckable(true);
    action(ActionId::FullScreen)->setCheckable(true);
    action(ActionId::AlwaysOnTop)->setCheckable(true);
    addAction(ActionId::FocusNextPane, [c] { c->focusNextPane(true); });
    addAction(ActionId::FocusPreviousPane, [c] { c->focusNextPane(false); });
    addAction(ActionId::QuickConnect, [this] { quickConnect(); });
    addAction(ActionId::Reconnect, [this, c] { c->reconnect(activePane()); });
#ifdef ST_HAVE_SSH
    addAction(ActionId::OpenSftp, [this] { openSftpForActivePane(); });
#else
    addAction(ActionId::OpenSftp, [] {});
#endif
    addAction(ActionId::Copy, [this] { if (auto* v = currentView()) v->copySelection(); });
    addAction(ActionId::Paste, [this] { if (auto* v = currentView()) v->paste(); });
    addAction(ActionId::SelectAll, [this] { if (auto* v = currentView()) v->selectAll(); });
    addAction(ActionId::Find, [this] {
        if (Scratchpad* pad = m_controller->scratchpad(activePane())) pad->openFind();
        else if (auto* v = currentView()) v->openSearch();
    });
    addAction(ActionId::CommandPalette, [this] { openCommandPalette(); });
    addAction(ActionId::StartLogging, [this] { startLogging(); });
    addAction(ActionId::PauseLogging, [this] { toggleLoggingPause(); });
    addAction(ActionId::StopLogging, [this] { stopLogging(); });
    addAction(ActionId::SerialToggleDtr, [this] {
        if (auto* s = currentSerial()) s->setDtr(!s->dtr());
        updateActions();
    });
    addAction(ActionId::SerialToggleRts, [this] {
        if (auto* s = currentSerial()) s->setRts(!s->rts());
        updateActions();
    });
    addAction(ActionId::SerialSendBreak, [this] {
        if (auto* s = currentSerial()) s->sendBreak();
    });
    using st::xfer::Kind;
    addAction(ActionId::TransferReceiveZmodem, [this] { if (auto* t = currentTransfer()) t->receive(Kind::Zmodem); });
    addAction(ActionId::TransferSendZmodem, [this] { if (auto* t = currentTransfer()) t->send(Kind::Zmodem); });
    addAction(ActionId::TransferReceiveYmodem, [this] { if (auto* t = currentTransfer()) t->receive(Kind::Ymodem); });
    addAction(ActionId::TransferSendYmodem, [this] { if (auto* t = currentTransfer()) t->send(Kind::Ymodem); });
    addAction(ActionId::TransferReceiveXmodem, [this] { if (auto* t = currentTransfer()) t->receive(Kind::Xmodem); });
    addAction(ActionId::TransferSendXmodem, [this] { if (auto* t = currentTransfer()) t->send(Kind::Xmodem); });
    addAction(ActionId::TransferCancel, [this] { if (auto* t = currentTransfer()) t->cancel(); });
    addAction(ActionId::SendTextFile, [this] { sendFile(false); });
    addAction(ActionId::SendBinaryFile, [this] { sendFile(true); });
    addAction(ActionId::ReceiveIntoFile, [this] { receiveIntoFile(); });
    addAction(ActionId::StopReceivingIntoFile, [this] { m_controller->stopCapture(activePane()); });
    addAction(ActionId::MacroRecord, [this] { startMacroRecording(); });
    addAction(ActionId::MacroStopRecording, [this] { stopMacroRecording(); });
    addAction(ActionId::MacroCancel, [this] { m_controller->cancelMacro(activePane()); });
    addAction(ActionId::MacroManage, [this] { openMacroManager(); });
    addAction(ActionId::ToggleButtonBar, [this] {
        if (m_buttonBar == nullptr) return;
        const bool show = m_buttonBar->isHidden();
        if (show && buttonBars().empty()) chooseButtonBar(st::sessions::kButtonBarFolderId, true);
        showButtonBars(show);
        m_settings.setButtonBarVisible(show);
        updateActions();
    });
    m_xferAutoDetect = new QAction(tr("Offer ZMODEM Transfers Automatically"), this);
    m_xferAutoDetect->setCheckable(true);
    m_xferAutoDetect->setChecked(m_controller->transferAutoDetect());
    connect(m_xferAutoDetect, &QAction::toggled, this, [this](bool on) {
        m_controller->setTransferAutoDetect(on);
        m_settings.setZmodemAutoDetect(on);
    });
    addAction(ActionId::ToggleBroadcast, [this] {
        const auto mode = m_controller->broadcastMode();
        setBroadcastModeFromUi(mode == BroadcastMode::Disabled ? BroadcastMode::EntireWorkspace : BroadcastMode::Disabled);
    });
}

QList<QAction*> MainWindow::paletteActions() const {
    QList<QAction*> out;
    for (const auto& [id, a] : m_actions) {
        if (id != static_cast<int>(ActionId::CommandPalette) && a != nullptr) out.push_back(a);
    }
    // Buttons and macros: the palette triggers the same actions as the bar (active pane, or an explicit choice).
    if (m_buttonBar != nullptr) out.append(m_buttonBar->paletteActions());
    for (const ButtonBar* bar : m_moreBars) out.append(bar->paletteActions(false));
    return out;
}

std::optional<std::pair<std::string, QString>> MainWindow::activeSavedSession() const {
    const Pane* p = m_controller->workspace().pane(activePane());
    if (p == nullptr || p->kind != st::workspace::PaneKind::Saved || m_manager == nullptr) return std::nullopt;
    auto s = m_manager->getSession(p->savedSessionId);
    if (!s.ok()) return std::nullopt;
    return std::make_pair(p->savedSessionId, QString::fromStdString(s.value().name));
}

void MainWindow::startMacroRecording() {
    if (!m_controller->startRecording(activePane())) {
        statusBar()->showMessage(tr("Recording needs a connected pane (and only one recording runs at a time)."), 8000);
    } else {
        statusBar()->showMessage(tr("Recording what you type in this pane. Answers to password prompts are never recorded."), 8000);
    }
    updateActions();
}

void MainWindow::stopMacroRecording() {
    const auto recorded = m_controller->stopRecording();
    updateActions();
    if (recorded) reviewRecording(*recorded);
}

QMessageBox* MainWindow::offerScratchpadRecovery() {
    auto found = readScratchpadRecovery(m_controller->dataDirectory());
    if (found.texts.isEmpty()) return nullptr;
    QStringList names;
    for (const auto& t : found.texts) {
        const QString first = t.text.text.trimmed().section(QLatin1Char('\n'), 0, 0).left(40);
        names << (t.path.isEmpty() ? tr("never saved: \"%1\"").arg(first) : QDir::toNativeSeparators(t.path));
    }
    auto* box = new QMessageBox(QMessageBox::Information, tr("Unsaved Scratchpads"),
                                tr("When Windows ended the last session, these scratchpads had text that was not saved:\n\n%1\n\n"
                                   "Open them again, or discard the text for good? The copy SecureTerminal kept is deleted either way.")
                                    .arg(names.mid(0, 10).join(QLatin1Char('\n')) + (names.size() > 10 ? QStringLiteral("\n...") : QString())),
                                QMessageBox::NoButton, this);
    box->setTextFormat(Qt::PlainText);
    box->setObjectName(QStringLiteral("scratchpadRecovery"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    auto* open = box->addButton(tr("&Open"), QMessageBox::AcceptRole);
    auto* discard = box->addButton(tr("&Discard"), QMessageBox::DestructiveRole);
    auto* later = box->addButton(tr("Decide &Later"), QMessageBox::RejectRole);
    box->setDefaultButton(open);
    box->setEscapeButton(later);
    connect(box, &QMessageBox::finished, this, [this, box, open, discard, found] {
        if (box->clickedButton() == open) {
            claim();
            for (const auto& t : found.texts) {
                // Opened without its file: the text is the newer one, and what is on the disk stays as it is until it is saved.
                const auto pane = m_controller->openScratchpad();
                Scratchpad* pad = pane ? m_controller->scratchpad(*pane) : nullptr;
                if (pad == nullptr) return;  // not shown (the window is locked): nothing is deleted
                pad->restore(t.path, t.text);
            }
        } else if (box->clickedButton() != discard) {
            return;  // offered again at the next start
        }
        removeScratchpadRecovery(found);
    });
    box->open();
    return box;
}

void MainWindow::reviewRecording(const RecordedMacro& recorded) {
    if (recorded.steps.empty()) {
        statusBar()->showMessage(tr("Nothing was recorded."), 8000);
        return;
    }
    if (m_manager == nullptr) return;
    st::sessions::Macro draft;
    std::set<std::string> taken;
    if (auto macros = m_manager->listMacros(); macros.ok()) {
        for (const auto& m : macros.value()) taken.insert(QString::fromStdString(m.name).toLower().toStdString());
    }
    for (int n = 1; n < 10000; ++n) {
        draft.name = tr("Recorded macro %1").arg(n).toStdString();
        if (!taken.count(QString::fromStdString(draft.name).toLower().toStdString())) break;
    }
    draft.steps = recorded.steps;
    QString note = tr("Review what was recorded: every step is shown below. Nothing is saved until you choose Save.");
    if (recorded.endedByLock) note = tr("The recording ended when the session was locked.") + QLatin1Char(' ') + note;
    if (recorded.skippedSecretInputs > 0) {
        note += QLatin1Char(' ') + tr("%n answer(s) typed at a password or verification-code prompt were not recorded; add a "
                                      "\"Wait for\" step for the prompt and a \"Send saved password\" step right after it where the "
                                      "macro needs one.",
                                      nullptr, recorded.skippedSecretInputs);
    }
    if (recorded.unknownKeys > 0) {
        note += QLatin1Char(' ') + tr("%n key(s) without a name (for example with Alt or Ctrl held) were left out.", nullptr, recorded.unknownKeys);
    }
    if (recorded.full) note += QLatin1Char(' ') + tr("The recording stopped at 256 steps.");
    MacroEditorDialog dialog(*m_manager, draft, note, this);
    dialog.setWindowTitle(tr("Review Recorded Macro"));
    emit macroReviewShown(&dialog);
    if (dialog.exec() == QDialog::Accepted) {
        statusBar()->showMessage(tr("Saved macro \"%1\".").arg(QString::fromStdString(dialog.macro().name)), 8000);
    }
}

void MainWindow::openMacroManager() {
    if (m_manager == nullptr) return;
    MacroManagerDialog dialog(*m_manager, activeSavedSession(), this);
    bool record = false;
    connect(&dialog, &MacroManagerDialog::recordRequested, this, [&record] { record = true; });
    dialog.exec();
    if (record) startMacroRecording();
}

void MainWindow::editButton(const st::sessions::MacroButton& button) {
    if (m_manager == nullptr) return;
    ButtonEditorDialog dialog(*m_manager, button, activeSavedSession(), this);
    dialog.exec();
}

void MainWindow::openCommandPalette() {
    updateActions();  // enabled states must be current: the palette lists enabled actions only
    CommandPalette palette(paletteActions(), this);
    palette.exec();
}

void MainWindow::buildToolBar() {
    // Phase 12: rc1 started with a tool bar that held only the button bar's "+". The main tool bar offers the commands
    // a first start needs, with short labels; each button triggers the menu action (same shortcut, same enabled state).
    m_mainToolBar = new QToolBar(tr("Main Toolbar"), this);
    m_mainToolBar->setObjectName(QStringLiteral("mainToolBar"));
    m_mainToolBar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_mainToolBar->setMovable(true);
    const auto add = [this](ActionId id, const QString& text) {
        QAction* target = action(id);
        auto* proxy = new QAction(text, m_mainToolBar);
        proxy->setObjectName(QStringLiteral("toolbar.") + QString::fromLatin1(actionDef(id).key));
        const auto sync = [proxy, target] {
            proxy->setEnabled(target->isEnabled());
            const QString keys = target->shortcut().toString(QKeySequence::NativeText);
            proxy->setToolTip(keys.isEmpty() ? target->text().remove(QLatin1Char('&')) : QStringLiteral("%1 (%2)").arg(target->text().remove(QLatin1Char('&')), keys));
        };
        connect(target, &QAction::changed, proxy, sync);
        connect(proxy, &QAction::triggered, target, &QAction::trigger);
        sync();
        m_mainToolBar->addAction(proxy);
    };
    add(ActionId::NewTab, tr("New Tab"));
    add(ActionId::QuickConnect, tr("Quick Connect"));
    add(ActionId::OpenSftp, tr("SFTP"));
    m_mainToolBar->addSeparator();
    add(ActionId::SplitVertical, tr("Split Right"));
    add(ActionId::SplitHorizontal, tr("Split Down"));
    add(ActionId::Find, tr("Find"));
    addToolBar(Qt::TopToolBarArea, m_mainToolBar);
}

void MainWindow::buildMenus() {
    auto* fileMenu = menuBar()->addMenu(tr("&File"));
    fileMenu->addAction(action(ActionId::NewTab));
    fileMenu->addAction(action(ActionId::NewWindow));
    m_newShellMenu = fileMenu->addMenu(tr("New &Local Terminal"));
    if (m_shells.empty()) {
        m_newShellMenu->addAction(tr("No shells found"))->setEnabled(false);
    }
    for (const auto& shell : m_shells) {
        const QString name = QString::fromStdWString(shell.displayName);
        const QString path = QString::fromStdWString(shell.executablePath);
        QAction* a = m_newShellMenu->addAction(name, this, [this, path] {
            claim();
            m_controller->openLocal(path);
        });
        a->setToolTip(path);
    }
    fileMenu->addAction(action(ActionId::QuickConnect));
    fileMenu->addAction(action(ActionId::FocusConnectBar));
    m_recentMenu = fileMenu->addMenu(tr("&Recent Connections"));
    connect(m_recentMenu, &QMenu::aboutToShow, this, &MainWindow::fillRecentMenu);
    m_demoTerminalAction = fileMenu->addAction(tr("New &Demo Terminal (loopback, no shell)"), this, [this] { openLoopbackDemo(); });
    m_demoTerminalAction->setVisible(false);  // diagnostics only (--diagnostics)
    fileMenu->addSeparator();
    fileMenu->addAction(action(ActionId::SaveSnapshot));
    m_snapshotMenu = fileMenu->addMenu(tr("&Open Snapshot"));
    connect(m_snapshotMenu, &QMenu::aboutToShow, this, &MainWindow::fillSnapshotMenu);
    fileMenu->addAction(action(ActionId::ManageSnapshots));
    fileMenu->addSeparator();
    for (const ActionId id : {ActionId::NewScratchpad, ActionId::OpenScratchpad, ActionId::SaveScratchpadAs}) fileMenu->addAction(action(id));
    fileMenu->addSeparator();
    for (const ActionId id : {ActionId::LockSession, ActionId::LockWindow, ActionId::LockAll}) fileMenu->addAction(action(id));
    fileMenu->addSeparator();
    fileMenu->addAction(action(ActionId::CloseTab));
    fileMenu->addAction(action(ActionId::ClosePane));
    fileMenu->addAction(action(ActionId::CloseWindow));
    fileMenu->addSeparator();
    fileMenu->addAction(tr("E&xit"), this, [this] {
        claim();
        m_app->quit();
    });

    auto* editMenu = menuBar()->addMenu(tr("&Edit"));
    editMenu->addAction(action(ActionId::Copy));
    editMenu->addAction(action(ActionId::Paste));
    editMenu->addAction(action(ActionId::SelectAll));
    editMenu->addAction(action(ActionId::Find));
    editMenu->addSeparator();
    editMenu->addAction(tr("&Keyboard Shortcuts..."), this, [this] { openShortcutEditor(); });
    editMenu->addSeparator();
    auto* copyOnSelect = editMenu->addAction(tr("Copy on S&elect"));
    copyOnSelect->setCheckable(true);
    connect(copyOnSelect, &QAction::toggled, this, [this](bool on) {
        for (TabId tab : m_controller->workspace().windowTabs(m_window)) {
            for (PaneId p : m_controller->workspace().paneOrder(tab)) {
                if (const ActiveTerminal* t = m_controller->terminal(p)) {
                    t->view()->setCopyOnSelect(on);
                }
            }
        }
    });

    auto* viewMenu = menuBar()->addMenu(tr("&View"));
    viewMenu->addAction(action(ActionId::FullScreen));
    viewMenu->addAction(action(ActionId::AlwaysOnTop));
    viewMenu->addSeparator();
    viewMenu->addAction(action(ActionId::ToggleConnectBar));
    viewMenu->addAction(action(ActionId::ToggleActiveSessions));
    viewMenu->addAction(action(ActionId::ToggleCommandManager));
    viewMenu->addAction(action(ActionId::ToggleCommandWindow));
    auto* bars = viewMenu->addMenu(tr("&Button Bars"));
    connect(bars, &QMenu::aboutToShow, this, [this, bars] {
        bars->clear();
        if (m_manager == nullptr) return;
        const auto folders = m_manager->listCommandFolders();
        if (!folders.ok()) return;
        const auto shown = buttonBars();
        for (const auto& f : folders.value()) {
            QAction* a = bars->addAction(QString::fromStdString(f.name).replace(QLatin1Char('&'), QStringLiteral("&&")), this, [this, id = f.id](bool on) { chooseButtonBar(id, on); });
            a->setCheckable(true);
            a->setChecked(std::find(shown.begin(), shown.end(), f.id) != shown.end());
        }
    });

    auto* tabMenu = menuBar()->addMenu(tr("&Tab"));
    tabMenu->addAction(action(ActionId::NextTab));
    tabMenu->addAction(action(ActionId::PreviousTab));
    tabMenu->addAction(action(ActionId::MoveTabLeft));
    tabMenu->addAction(action(ActionId::MoveTabRight));
    tabMenu->addAction(action(ActionId::MoveTabToNewWindow));
    auto* tabToWindow = tabMenu->addMenu(tr("Move Tab to &Window"));
    connect(tabToWindow, &QMenu::aboutToShow, this, [this, tabToWindow] { fillMoveTabMenu(tabToWindow, activeTab()); });
    fillMoveTabMenu(tabToWindow, kNoId);
    tabMenu->addSeparator();
    tabMenu->addAction(action(ActionId::CloneTab));
    tabMenu->addAction(action(ActionId::CloneWindow));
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
    paneMenu->addAction(action(ActionId::CloneSplit));
    paneMenu->addAction(action(ActionId::ClosePane));
    paneMenu->addSeparator();
    paneMenu->addAction(action(ActionId::MovePaneToNewTab));
    paneMenu->addAction(action(ActionId::MovePaneToNewWindow));
    auto* paneToTab = paneMenu->addMenu(tr("Move Pane to &Tab"));
    connect(paneToTab, &QMenu::aboutToShow, this, [this, paneToTab] { fillMovePaneMenu(paneToTab, activePane()); });
    fillMovePaneMenu(paneToTab, kNoId);
    paneMenu->addSeparator();
    paneMenu->addAction(action(ActionId::FocusNextPane));
    paneMenu->addAction(action(ActionId::FocusPreviousPane));

    auto* terminalMenu = menuBar()->addMenu(tr("Te&rminal"));
    terminalMenu->addAction(action(ActionId::StartLogging));
    terminalMenu->addAction(action(ActionId::PauseLogging));
    terminalMenu->addAction(action(ActionId::StopLogging));
    terminalMenu->addSeparator();
    auto* serialMenu = terminalMenu->addMenu(tr("&Serial Line"));
    serialMenu->addAction(action(ActionId::SerialToggleDtr));
    serialMenu->addAction(action(ActionId::SerialToggleRts));
    serialMenu->addAction(action(ActionId::SerialSendBreak));
    auto* transferMenu = terminalMenu->addMenu(tr("File &Transfer"));
    transferMenu->addAction(action(ActionId::TransferReceiveZmodem));
    transferMenu->addAction(action(ActionId::TransferSendZmodem));
    transferMenu->addSeparator();
    transferMenu->addAction(action(ActionId::TransferReceiveYmodem));
    transferMenu->addAction(action(ActionId::TransferSendYmodem));
    transferMenu->addAction(action(ActionId::TransferReceiveXmodem));
    transferMenu->addAction(action(ActionId::TransferSendXmodem));
    transferMenu->addSeparator();
    transferMenu->addAction(action(ActionId::SendTextFile));
    transferMenu->addAction(action(ActionId::SendBinaryFile));
    transferMenu->addAction(action(ActionId::ReceiveIntoFile));
    transferMenu->addAction(action(ActionId::StopReceivingIntoFile));
    transferMenu->addSeparator();
    transferMenu->addAction(action(ActionId::TransferCancel));
    transferMenu->addAction(m_xferAutoDetect);
#ifdef ST_HAVE_SSH
    transferMenu->addAction(m_xferDock->toggleViewAction());
#endif
    auto* macroMenu = terminalMenu->addMenu(tr("&Macros"));
    macroMenu->addAction(action(ActionId::MacroRecord));
    macroMenu->addAction(action(ActionId::MacroStopRecording));
    macroMenu->addAction(action(ActionId::MacroCancel));
    macroMenu->addSeparator();
    macroMenu->addAction(action(ActionId::MacroManage));
    macroMenu->addAction(action(ActionId::ToggleButtonBar));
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
    const std::array<std::pair<BroadcastMode, QString>, 5> modes = {{{BroadcastMode::Disabled, tr("Disabled")},
        {BroadcastMode::ActivePane, tr("Active Pane")}, {BroadcastMode::SelectedPanes, tr("Selected Panes...")},
        {BroadcastMode::EntireWorkspace, tr("This Window")}, {BroadcastMode::AllWindows, tr("All Windows")}}};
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

    // Diagnostics (feeding test data into a pane): only with --diagnostics, see setDiagnosticsVisible().
    auto* demoMenu = menuBar()->addMenu(tr("&Demo"));
    m_demoMenu = demoMenu;
    demoMenu->menuAction()->setVisible(false);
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

void MainWindow::setDiagnosticsVisible(bool visible) {
    if (m_demoMenu != nullptr) m_demoMenu->menuAction()->setVisible(visible);
    if (m_demoTerminalAction != nullptr) m_demoTerminalAction->setVisible(visible);
}

bool MainWindow::diagnosticsVisible() const noexcept { return m_demoMenu != nullptr && m_demoMenu->menuAction()->isVisible(); }

void MainWindow::buildHelpMenu() {
    // Last in the menu bar (added after the Sessions menu).
    m_toolsMenu = menuBar()->addMenu(tr("T&ools"));
    m_optionsAction = m_toolsMenu->addAction(tr("&Options..."), this, &MainWindow::openOptions);
    m_optionsAction->setMenuRole(QAction::PreferencesRole);
#ifdef ST_HAVE_SSH
    m_toolsMenu->addAction(tr("Generate SSH &Key..."), this, &MainWindow::openKeyGenerator);
#endif
    m_helpMenu = menuBar()->addMenu(tr("&Help"));
    m_helpMenu->addAction(tr("&Keyboard Shortcuts..."), this, [this] { openShortcutEditor(); });
    m_helpMenu->addSeparator();
    m_helpMenu->addAction(tr("&About SecureTerminal"), this, &MainWindow::showAbout);
    m_helpMenu->addAction(tr("About &Qt"), qApp, &QApplication::aboutQt);
}

void MainWindow::showAbout() {
    AboutDialog about(this);
    about.exec();
}

#ifdef ST_HAVE_SSH
void MainWindow::openKeyGenerator() {
    std::vector<std::pair<QString, QString>> sessions;
    if (m_manager != nullptr) {
        if (auto list = m_manager->listSessions(); list.ok()) {
            for (const auto& s : list.value()) {
                if (s.protocol == st::sessions::Protocol::Ssh) sessions.emplace_back(QString::fromStdString(s.id), QString::fromStdString(s.name));
            }
        }
    }
    KeyGenDialog dialog(std::move(sessions), this);
    connect(&dialog, &KeyGenDialog::installRequested, this, &MainWindow::installKeyOnSession);
    dialog.exec();
}

void MainWindow::installKeyOnSession(const QString& sessionId, const QString& publicKeyLine, const QString& privateKeyPath) {
    const auto id = m_sftp->openForSaved(sessionId);
    if (!id) return;  // the controller already said why
    SftpBrowser* browser = m_sftp->browser(*id);
    st::sftp::SftpConnection* connection = m_sftp->connection(*id);
    if (browser == nullptr || connection == nullptr) return;
    QPointer<SftpBrowser> guard(browser);
    const auto tell = [this, sessionId, privateKeyPath](const st::sftp::SftpOperationResult& result) {
        const QString text = SftpBrowser::describeKeyInstall(result);
        if (result.error) {
            QMessageBox::warning(this, tr("Install Public Key"), text);
            return;
        }
        if (m_manager == nullptr) return;
        auto session = m_manager->getSession(sessionId.toStdString());
        if (!session.ok()) return;
        auto s = session.value();
        const std::string path = QDir::toNativeSeparators(privateKeyPath).toStdString();
        if (s.ssh.auth == st::sessions::SshAuthMethod::PublicKey && s.ssh.privateKeyPath == path) {
            QMessageBox::information(this, tr("Install Public Key"), text);
            return;
        }
        const auto answer = QMessageBox::question(
            this, tr("Install Public Key"),
            tr("%1\n\nUse the new key for the saved session \"%2\" from now on? (Authentication: public key; key file: %3)")
                .arg(text, QString::fromStdString(s.name), QString::fromStdString(path)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (answer != QMessageBox::Yes) return;
        // A passphrase saved for the previous key belongs to that key: it is removed, never reused for the new one.
        if (const QString error = useKeyForSession(*m_manager, sessionId, privateKeyPath); !error.isEmpty()) {
            QMessageBox::warning(this, tr("Install Public Key"), tr("The session could not be updated: %1").arg(error));
            return;
        }
        statusBar()->showMessage(tr("The session \"%1\" now uses %2.").arg(QString::fromStdString(s.name), QString::fromStdString(path)), 10000);
        if (m_browser != nullptr) m_browser->reload();
    };
    // The server's answer may come after the window was locked.
    const auto done = [this, tell](const st::sftp::SftpOperationResult& result) { whenUnlocked(this, windowOf(this), [tell, result] { tell(result); }); };
    if (browser->isReady()) {
        browser->installPublicKey(publicKeyLine, done);
        return;
    }
    auto link = std::make_shared<QMetaObject::Connection>();
    *link = connect(connection, &st::sftp::SftpConnection::stateChanged, this, [guard, link, publicKeyLine, done](st::sftp::SftpState state) {
        if (state == st::sftp::SftpState::Ready) {
            QObject::disconnect(*link);
            if (guard) guard->installPublicKey(publicKeyLine, done);
        } else if (state == st::sftp::SftpState::Failed || state == st::sftp::SftpState::Closed) {
            QObject::disconnect(*link);  // the browser shows why the connection failed
        }
    });
}
#endif

void MainWindow::openOptions() {
    OptionsDialog dialog(m_settings.uiOptions(), m_manager, this);
    connect(&dialog, &OptionsDialog::applied, this, &MainWindow::applyOptions);
    dialog.exec();
}

void MainWindow::applyOptions(const OptionsDialog::Values& values) {
    m_app->applyOptions(values);
    statusBar()->showMessage(tr("Options saved."), 5000);
}

void MainWindow::optionsChanged(const OptionsDialog::Values& values) {
    if (m_xferAutoDetect != nullptr) {
        const QSignalBlocker block(m_xferAutoDetect);
        m_xferAutoDetect->setChecked(values.ui.zmodemAutoDetect);
    }
    if (m_buttonBar != nullptr && !m_beforeFullScreen) showButtonBars(values.ui.buttonBarVisible);
    if (m_beforeFullScreen) m_beforeFullScreen->buttonBar = values.ui.buttonBarVisible;
    if (m_connectBar != nullptr) {
        m_connectBar->setRecentAllowed(values.ui.rememberRecent);
        if (m_beforeFullScreen) m_beforeFullScreen->connectBar = values.ui.connectBarVisible;
        else m_connectBar->setVisible(values.ui.connectBarVisible);
    }
    if (m_lock.scope != LockScope::None) coverForLock();
    if (values.app && m_startupActions[0] != nullptr) {
        // Startup behaviour and the default shell apply to the next start and the next new terminal; the default
        // profile to the next new terminal (open ones keep theirs). The Sessions > Startup menu shows the same value.
        const int mode = values.app->restoreWorkspaceAtStartup ? 2 : values.app->openLocalShellAtStartup ? 0 : 1;
        m_startupActions[static_cast<std::size_t>(mode)]->setChecked(true);
    }
    updateActions();
}

void MainWindow::connectController() {
    WorkspaceController* c = m_controller;
    connect(c, &WorkspaceController::locksChanged, this, [this] {
        updateWindowLock();
        updateActions();
        updateWindowTitle();
    });
    // Messages appear in the window the user works in.
    connect(c, &WorkspaceController::message, this, [this](const QString& m) {
        if (m_app->activeWindow() == this) statusBar()->showMessage(m, 8000);
    });
    connect(c, &WorkspaceController::errorOccurred, this, [this](const QString& m) {
        if (m_app->activeWindow() == this) statusBar()->showMessage(m, 12000);
    });
    connect(c, &WorkspaceController::loggingRequested, this, [this, c](PaneId pane, WorkspaceController::LogCommand command) {
        const ActiveTerminal* t = c->terminal(pane);
        if (t == nullptr || c->workspace().windowOfPane(pane) != m_window) return;
        switch (command) {
            case WorkspaceController::LogCommand::Start: startLogging(t->session()); break;
            case WorkspaceController::LogCommand::TogglePause: toggleLoggingPause(t->session()); break;
            case WorkspaceController::LogCommand::Stop: stopLogging(t->session()); break;
        }
    });
    connect(c, &WorkspaceController::paneMenuRequested, this, [this, c](PaneId pane, QMenu* menu) {
        if (c->workspace().windowOfPane(pane) == m_window) addPaneCommands(menu, pane, false);
    });
    const auto refresh = [this] {
        updateActions();
        updateWindowTitle();
    };
    connect(c, &WorkspaceController::activeTabChanged, this, refresh);
    connect(c, &WorkspaceController::activePaneChanged, this, refresh);
    connect(c, &WorkspaceController::tabAppearanceChanged, this, refresh);
    connect(c, &WorkspaceController::tabRemoved, this, refresh);
    connect(c, &WorkspaceController::tabAdded, this, refresh);
    connect(c, &WorkspaceController::tabWindowChanged, this, refresh);
    connect(c, &WorkspaceController::activeWindowChanged, this, refresh);
    connect(c, &WorkspaceController::broadcastInputSuppressed, this,
            [this](const QString& message) { statusBar()->showMessage(message, 10000); });
    connect(c, &WorkspaceController::broadcastModeChanged, this, [this](BroadcastMode) { updateStatus(); });
    connect(c, &WorkspaceController::transferActiveChanged, this, [this](PaneId, bool) { updateActions(); });
    connect(c, &WorkspaceController::recordingChanged, this, [this](bool, PaneId) { updateActions(); });
    connect(c, &WorkspaceController::recordingEndedByLock, this, [this](PaneId pane) {
        MainWindow* shows = m_app->windowOfPane(pane);  // its pane can be gone: then the window in front offers it
        if ((shows != nullptr ? shows : m_app->activeWindow()) != this) return;
        if (const auto recorded = m_controller->takeLockedRecording()) reviewRecording(*recorded);
    });
    connect(c, &WorkspaceController::macroStateChanged, this, [this](PaneId) { updateActions(); });
    connect(m_view, &WorkspaceView::stopRecordingRequested, this, &MainWindow::stopMacroRecording);
    connect(c, &WorkspaceController::paneStatusChanged, this, [this](PaneId, PaneStatus) { updateActions(); });
    connect(m_view, &WorkspaceView::tabContextMenuRequested, this, &MainWindow::showTabMenu);
    connect(m_view, &WorkspaceView::tabRenameRequested, this, &MainWindow::promptRename);
    connect(m_view, &WorkspaceView::paneContextMenuRequested, this, &MainWindow::showPaneMenu);
}

void MainWindow::updateActions() {
    const Workspace& ws = m_controller->workspace();
    const std::size_t tabs = ws.windowTabs(m_window).size();
    const bool any = tabs > 0;
    const bool multiTab = tabs > 1;
    const PaneId active = activePane();
    const bool multiPane = any && ws.paneOrder(activeTab()).size() > 1;
    action(ActionId::MoveTabToNewWindow)->setEnabled(multiTab);
    action(ActionId::MovePaneToNewTab)->setEnabled(multiPane);
    action(ActionId::MovePaneToNewWindow)->setEnabled(multiPane || multiTab);
    for (ActionId id : {ActionId::CloneTab, ActionId::CloneSplit, ActionId::CloneWindow}) action(id)->setEnabled(m_controller->canClone(active));
    action(ActionId::FullScreen)->setChecked(isFullScreen());
    action(ActionId::ToggleConnectBar)->setChecked(m_connectBar != nullptr && m_connectBar->isVisible());
    for (ActionId id : {ActionId::FocusConnectBar, ActionId::ToggleConnectBar, ActionId::ManageSnapshots}) action(id)->setEnabled(m_manager != nullptr);
    action(ActionId::SaveSnapshot)->setEnabled(m_manager != nullptr && !ws.tabs().empty());
    action(ActionId::AlwaysOnTop)->setChecked(m_alwaysOnTop);
    action(ActionId::CloseTab)->setEnabled(any);
    action(ActionId::ClosePane)->setEnabled(any);
    action(ActionId::NextTab)->setEnabled(multiTab);
    action(ActionId::PreviousTab)->setEnabled(multiTab);
    action(ActionId::MoveTabLeft)->setEnabled(multiTab);
    action(ActionId::MoveTabRight)->setEnabled(multiTab);
    action(ActionId::RenameTab)->setEnabled(any);
    action(ActionId::SplitHorizontal)->setEnabled(any);
    action(ActionId::SplitVertical)->setEnabled(any);
    action(ActionId::FocusNextPane)->setEnabled(multiPane);
    action(ActionId::FocusPreviousPane)->setEnabled(multiPane);
    action(ActionId::Reconnect)->setEnabled(m_controller->canReconnect(active));
    action(ActionId::OpenSftp)->setEnabled(any);
    action(ActionId::ReopenTab)->setEnabled(m_controller->canReopenClosedTab());
    const auto state = currentSession() != nullptr ? currentSession()->recordingState() : st::terminal::TerminalRecorder::State::Stopped;
    action(ActionId::StartLogging)->setEnabled(any && state != st::terminal::TerminalRecorder::State::Recording &&
                                              state != st::terminal::TerminalRecorder::State::Paused &&
                                              state != st::terminal::TerminalRecorder::State::Starting);  // a failed log can be restarted
    action(ActionId::PauseLogging)->setEnabled(state == st::terminal::TerminalRecorder::State::Recording ||
                                               state == st::terminal::TerminalRecorder::State::Paused);
    {
        // Serial line control: only for a connected serial pane; the check marks show the line state.
        st::conn::SerialTransport* serial = currentSerial();
        const bool open = serial != nullptr && serial->state() == st::terminal::TransportState::Open;
        for (ActionId id : {ActionId::SerialToggleDtr, ActionId::SerialToggleRts, ActionId::SerialSendBreak}) action(id)->setEnabled(open);
        action(ActionId::SerialToggleDtr)->setCheckable(true);
        action(ActionId::SerialToggleRts)->setCheckable(true);
        action(ActionId::SerialToggleDtr)->setChecked(open && serial->dtr());
        action(ActionId::SerialToggleRts)->setChecked(open && serial->rts());
        action(ActionId::SerialToggleRts)->setEnabled(open && serial->config().flowControl != st::conn::FlowControl::RtsCts);
    }
    {
        // File transfers: over an open connection that can carry them (not a local shell), one at a time per pane.
        const TerminalTransfer* t = currentTransfer();
        const bool canStart = t != nullptr && t->available();
        for (ActionId id : {ActionId::TransferReceiveZmodem, ActionId::TransferSendZmodem, ActionId::TransferReceiveYmodem,
                            ActionId::TransferSendYmodem, ActionId::TransferReceiveXmodem, ActionId::TransferSendXmodem}) {
            action(id)->setEnabled(canStart);
        }
        action(ActionId::TransferCancel)->setEnabled(t != nullptr && t->active());
        const bool takes = m_controller->canSendTo(active);
        const ActiveTerminal* here = currentTerminal();
        action(ActionId::SendTextFile)->setEnabled(takes);
        action(ActionId::SendBinaryFile)->setEnabled(takes);
        action(ActionId::ReceiveIntoFile)->setEnabled(takes && !here->capturing());
        action(ActionId::StopReceivingIntoFile)->setEnabled(here != nullptr && here->capturing());
    }
    {
        // Macros: recording needs a connected pane; one recording at a time; Cancel needs a running macro here.
        const Pane* pane = ws.pane(active);
        const bool live = pane != nullptr && m_controller->terminal(active) != nullptr && st::workspace::isLive(pane->status);
        action(ActionId::MacroRecord)->setEnabled(live && !m_controller->isRecording());
        action(ActionId::MacroStopRecording)->setEnabled(m_controller->isRecording());
        const MacroRunner* runner = m_controller->macroRunner(active);
        action(ActionId::MacroCancel)->setEnabled(runner != nullptr && runner->running());
        action(ActionId::MacroManage)->setEnabled(m_manager != nullptr);
        action(ActionId::ToggleButtonBar)->setCheckable(true);
        action(ActionId::ToggleButtonBar)->setEnabled(m_buttonBar != nullptr);
        action(ActionId::ToggleButtonBar)->setChecked(m_buttonBar != nullptr && m_buttonBar->isVisible());
    }
    action(ActionId::StopLogging)->setEnabled(state == st::terminal::TerminalRecorder::State::Recording ||
                                              state == st::terminal::TerminalRecorder::State::Paused ||
                                              state == st::terminal::TerminalRecorder::State::Starting);
    action(ActionId::LockSession)->setEnabled(any && !m_controller->isLocked(active));
    const Scratchpad* pad = m_controller->scratchpad(active);
    action(ActionId::SaveScratchpadAs)->setEnabled(pad != nullptr && !m_controller->isLocked(active));
    if (pad != nullptr) action(ActionId::Find)->setEnabled(true);
    if (m_lock.scope != LockScope::None) {
        // The password is the only way on. (Which of these were enabled is remembered: not all of them are set above.)
        for (const auto& [id, a] : m_actions) {
            if (a->isEnabled() && !m_lock.actions.contains(a)) m_lock.actions << a;
            a->setEnabled(false);
        }
    }
}

void MainWindow::sendFile(bool binary) {
    const PaneId pane = activePane();
    if (!m_controller->canSendTo(pane)) return;
    const QString path = QFileDialog::getOpenFileName(this, binary ? tr("Send Binary File") : tr("Send Text File"), QString(),
                                                      binary ? tr("All files (*)") : tr("Text files (*.txt *.cfg *.conf *.cmd *.sh *.sql *.log);;All files (*)"));
    if (path.isEmpty()) return;
    FileSendOptions start;
    start.binary = binary;
    start.pacing = m_controller->sendPacing(pane);
    SendFileDialog dialog(path, m_controller->paneName(pane), start, this);
    if (dialog.exec() == QDialog::Accepted) m_controller->sendFile(pane, path, dialog.options());
}

void MainWindow::receiveIntoFile() {
    const PaneId pane = activePane();
    if (!m_controller->canSendTo(pane)) return;
    const QString name = st::terminal::expandLogFileName(QStringLiteral("%S-%Y%M%D-%h%m%s.txt"), QString(), m_controller->paneName(pane), QDateTime::currentDateTime());
    ReceiveFileDialog dialog(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QLatin1Char('/') + name, m_controller->paneName(pane), this);
    if (dialog.exec() == QDialog::Accepted && m_controller->startCapture(pane, dialog.path(), dialog.plainText())) updateActions();
}

void MainWindow::startLogging(st::terminal::TerminalSession* requestedSession) {
    auto* session = requestedSession != nullptr ? requestedSession : currentSession();
    if (session == nullptr) return;
    // Defaults come from the pane's profile; the warning is always shown before a manual start.
    const ActiveTerminal* owner = nullptr;
    for (const auto& tab : m_controller->workspace().tabs()) {
        for (PaneId p : m_controller->workspace().paneOrder(tab->id)) {
            if (const ActiveTerminal* t = m_controller->terminal(p); t != nullptr && t->session() == session) owner = t;
        }
    }
    const st::sessions::TerminalProfile profile = owner != nullptr ? owner->profile() : st::sessions::TerminalProfile{};

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Start terminal logging"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* warning = new QLabel(tr("<b>Logs can contain secrets.</b> Terminal logging records what the server sends: echoed passwords, "
                                  "tokens, API keys, private data and server-generated secrets can end up in the file. The log is "
                                  "not encrypted."),
                               &dialog);
    warning->setWordWrap(true);
    layout->addWidget(warning);
    auto* form = new QFormLayout();
    auto* format = new QComboBox(&dialog);
    format->addItem(tr("Plain-text transcript (rendered lines, no escape sequences)"), 1);
    format->addItem(tr("Raw output (every byte, escape sequences included)"), 0);
    format->setCurrentIndex(profile.logFormat == st::sessions::LogFormat::PlainText ? 0 : 1);
    auto* timestamps = new QCheckBox(tr("Prefix each line with the local time"), &dialog);
    timestamps->setChecked(profile.logTimestamps);
    auto* pathEdit = new QLineEdit(&dialog);
    auto* browse = new QPushButton(tr("Browse..."), &dialog);
    auto* pathRow = new QHBoxLayout();
    pathRow->addWidget(pathEdit, 1);
    pathRow->addWidget(browse);
    form->addRow(tr("Format"), format);
    form->addRow(QString(), timestamps);
    form->addRow(tr("File"), pathRow);
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Start Logging"));
    layout->addWidget(buttons);

    const QString configured = m_settings.uiOptions().terminalLogFolder;
    const QString directory = !profile.logDirectory.empty() ? QString::fromStdString(profile.logDirectory)
                              : !configured.isEmpty()       ? configured
                                                            : st::app::defaultTerminalLogFolder();
    const QString name = st::terminal::expandLogFileName(QString::fromStdString(profile.logFileTemplate),
                                                         owner != nullptr ? owner->logHost() : QString(),
                                                         m_controller->tabTitle(activeTab()),
                                                         QDateTime::currentDateTime());
    pathEdit->setText(st::terminal::uniqueLogPath(directory, name));
    const auto syncFormat = [format, timestamps] { timestamps->setEnabled(format->currentData().toInt() == 1); };
    connect(format, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, syncFormat);
    syncFormat();
    connect(browse, &QPushButton::clicked, &dialog, [this, pathEdit] {
        const QString chosen = QFileDialog::getSaveFileName(this, tr("Save terminal log"), pathEdit->text(),
                                                            tr("Logs (*.log);;All files (*)"));
        if (!chosen.isEmpty()) pathEdit->setText(chosen);
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    const QString path = pathEdit->text().trimmed();
    if (path.isEmpty()) return;
    QDir().mkpath(QFileInfo(path).absolutePath());
    st::terminal::TerminalSession::RecordingOptions options;
    options.format = format->currentData().toInt() == 1 ? st::terminal::TerminalSession::RecordingOptions::Format::PlainText
                                                        : st::terminal::TerminalSession::RecordingOptions::Format::Raw;
    options.timestamps = timestamps->isChecked();
    if (!session->startRecording(path, options)) {
        QMessageBox::critical(this, tr("Logging failed"), tr("Could not start terminal logging. Check the destination and available disk space."));
        return;
    }
    m_settings.setTerminalLogFolder(QFileInfo(path).absolutePath());  // the next log starts in the same folder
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

bool MainWindow::confirmBroadcast() {
    if (m_app->broadcastConfirmed || !m_settings.uiOptions().warnBeforeBroadcast) return true;
    QMessageBox dialog(QMessageBox::Warning, tr("Broadcast keyboard input"),
                       tr("Keyboard input and pasted text will be sent to multiple terminals. A mistaken command can affect every selected server. Password and verification prompts are detected heuristically and suppress broadcast; detection is not guaranteed."),
                       QMessageBox::Ok | QMessageBox::Cancel, this);
    auto* dontAsk = new QCheckBox(tr("Don't ask again"), &dialog);
    dialog.setCheckBox(dontAsk);
    if (dialog.exec() != QMessageBox::Ok) return false;
    m_app->broadcastConfirmed = true;
    if (dontAsk->isChecked()) m_settings.setWarnBeforeBroadcast(false);
    return true;
}

void MainWindow::setBroadcastModeFromUi(BroadcastMode mode) {
    if (mode == BroadcastMode::Disabled) {
        m_controller->setBroadcastMode(mode);
        return;
    }
    if (!confirmBroadcast()) {
        m_broadcastActions[static_cast<std::size_t>(m_controller->broadcastMode())]->setChecked(true);
        return;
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
    list->setAccessibleName(tr("Panes"));
    const auto selected = m_controller->broadcastPanes();
    QSet<PaneId> selectedSet(selected.begin(), selected.end());
    for (const auto& tab : m_controller->workspace().tabs()) {
        for (PaneId paneId : m_controller->workspace().paneOrder(tab->id)) {
            const Pane* pane = m_controller->workspace().pane(paneId);
            QString text = QStringLiteral("%1 — %2").arg(m_controller->tabTitle(tab->id), pane != nullptr ? QString::fromStdString(pane->title) : tr("Terminal"));
            if (m_controller->workspace().windows().size() > 1) text += tr(" (window %1)").arg(m_controller->windowNumber(tab->window));
            auto* item = new QListWidgetItem(text, list);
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

void MainWindow::updateWindowTitle() {
    const TabId tab = activeTab();
    setWindowTitle(tab == kNoId ? tr("SecureTerminal") : tr("%1 - SecureTerminal").arg(m_controller->tabTitle(tab)));
}

void MainWindow::showTabMenu(TabId tab, const QPoint& globalPos) {
    const Workspace& ws = m_controller->workspace();
    const Tab* t = ws.tab(tab);
    if (t == nullptr) {
        return;
    }
    QMenu menu(this);
    menu.addAction(tr("New Tab"), this, [this] {
        claim();
        m_controller->openLocal({});
    });
    menu.addAction(tr("Close Tab"), this, [this, tab] { m_controller->closeTab(tab); });
    auto* left = menu.addAction(tr("Close Tabs to Left"), this, [this, tab] { m_controller->closeTabsToLeft(tab); });
    left->setEnabled(ws.tabIndex(tab).value_or(0) > 0);
    auto* others = menu.addAction(tr("Close Other Tabs"), this, [this, tab] { m_controller->closeOtherTabs(tab); });
    const std::size_t count = ws.windowTabs(m_window).size();
    others->setEnabled(count > 1);
    auto* right = menu.addAction(tr("Close Tabs to Right"), this, [this, tab] { m_controller->closeTabsToRight(tab); });
    right->setEnabled(ws.tabIndex(tab).value_or(0) + 1 < count);
    auto* all = menu.addAction(tr("Close All Tabs"), this, [this] { m_controller->closeAllTabs(m_window); });
    all->setEnabled(count > 0);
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
    addPaneCommands(&menu, pane, true);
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
    claim();
    return m_controller->openLocal(spec, Placement::NewTab, workingDirectory).has_value();
}

void MainWindow::openFirstLocalShell(const QString& spec, const QString& workingDirectory) {
    claim();
    (void)m_controller->openLocal(spec, Placement::NewTab, workingDirectory, true);
}

bool MainWindow::openSsh(const st::ssh::SshSessionConfig& config) {
    claim();
    return m_controller->openSsh(config, Placement::NewTab).has_value();
}

bool MainWindow::openSavedSession(const QString& sessionId, Placement placement) {
    claim();
    return m_controller->openSaved(sessionId, placement).has_value();
}

#ifdef ST_HAVE_SSH
bool MainWindow::openSftpForActivePane() {
    claim();
    const Pane* pane = m_controller->workspace().pane(activePane());
    if (pane == nullptr || m_controller->isLocked(pane->id)) {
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
    claim();
    if (const auto pane = m_controller->openLoopback(Placement::NewTab)) {
        if (ActiveTerminal* t = m_controller->terminal(*pane)) {
            t->session()->enqueue(demos::script(QStringLiteral("hello")));
        }
    }
}

void MainWindow::setDataDirectory(const QString& dir) {
    m_controller->setDataDirectory(dir);
    m_app->applyCommandHistoryOption();
}

#ifdef ST_HAVE_SSH
void MainWindow::quickConnect(const QString& prefill) {
    claim();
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
    if (dialog.kind() != QuickConnectDialog::Kind::Ssh) {
        quickConnectOther(dialog);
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
// Telnet, raw TCP and serial from Quick Connect (Phase 10). Unsaved like SSH; "Save As..." opens the editor pre-filled.
void MainWindow::quickConnectOther(const QuickConnectDialog& dialog) {
    const Placement placement = toPlacement(dialog.placement());
    std::optional<st::sessions::SavedSession> draft;
    switch (dialog.kind()) {
        case QuickConnectDialog::Kind::Telnet:
            if (const auto c = dialog.telnetConfig()) {
                if (!dialog.saveRequested()) {
                    m_controller->openTelnet(*c, placement);
                    return;
                }
                draft = st::sessions::SessionLauncher::fromTelnetConfig(*c, "telnet " + st::conn::displayEndpoint(c->endpoint));
            }
            break;
        case QuickConnectDialog::Kind::RawTcp:
            if (const auto c = dialog.rawConfig()) {
                if (!dialog.saveRequested()) {
                    m_controller->openRawTcp(*c, placement);
                    return;
                }
                draft = st::sessions::SessionLauncher::fromRawConfig(*c, "raw " + st::conn::displayEndpoint(c->endpoint));
            }
            break;
        case QuickConnectDialog::Kind::Serial:
            if (const auto c = dialog.serialConfig()) {
                if (!dialog.saveRequested()) {
                    m_controller->openSerial(*c, placement);
                    return;
                }
                draft = st::sessions::SessionLauncher::fromSerialConfig(*c, st::conn::displaySerial(*c));
            }
            break;
        case QuickConnectDialog::Kind::Ssh: break;
    }
    if (draft && m_manager != nullptr) {
        SessionEditorDialog editor(*m_manager, *draft, true, m_shells, this);
        if (editor.exec() == QDialog::Accepted && !editor.savedId().empty()) {
            m_controller->openSaved(QString::fromStdString(editor.savedId()), placement);
        }
    }
}
#else
void MainWindow::quickConnect(const QString&) {
    statusBar()->showMessage(tr("This build does not include SSH support."), 10000);
}
#endif

// ------------------------------------------------------------ session dock

void MainWindow::setSessionManager(st::sessions::SessionManager* manager) {
    m_manager = manager;
    if (m_owned) m_app->setSessionManager(manager);
    if (m_browserDock != nullptr) {
        delete m_browserDock;  // also deletes the browser
        m_browserDock = nullptr;
        m_browser = nullptr;
    }
    delete std::exchange(m_commandPanel, nullptr);  // these observe the previous manager
    for (ButtonBar* bar : std::exchange(m_moreBars, {})) delete bar;
    delete m_buttonBar;
    m_buttonBar = nullptr;
    delete m_connectBar;
    m_connectBar = nullptr;
    delete m_sessionsMenu;
    m_sessionsMenu = nullptr;
    m_startupActions = {};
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
    connect(m_browser, &SessionBrowser::sftpRequested, this, [this](const QString& id) {
        claim();
        m_sftp->openForSaved(id);
    });
    connect(m_browser, &SessionBrowser::forwardingRequested, this, [this](const QString& id) {
        claim();
        m_forwarding->openForSaved(id);
    });
#endif
    connect(m_browser, &SessionBrowser::statusMessage, this, [this](const QString& m) { statusBar()->showMessage(m, 8000); });
    m_browser->reload();
    m_connectBar = new ConnectBar(manager, this);
    m_connectBar->setRecentAllowed(m_settings.uiOptions().rememberRecent);
    addToolBar(Qt::TopToolBarArea, m_connectBar);
    m_connectBar->setVisible(m_settings.uiOptions().connectBarVisible);
    connect(m_connectBar, &ConnectBar::openSession, this, [this](const QString& id) { openSavedSession(id); });
    connect(m_connectBar, &ConnectBar::openTarget, this, [this](const st::ssh::SshUri& target) {
        st::sessions::RecentTarget t;
        t.host = target.host;
        t.port = target.port;
        t.username = target.username.value_or(std::string());
        openRecent(t);
    });
    connect(m_connectBar, &ConnectBar::refused, this, [this](const QString& why) { statusBar()->showMessage(why, 10000); });
    connect(m_connectBar, &ConnectBar::left, this, [this] {
        if (auto* v = currentView()) v->setFocus();
    });
    m_buttonBar = makeButtonBar({});
    addToolBar(Qt::TopToolBarArea, m_buttonBar);
    connect(m_buttonBar, &ButtonBar::newButtonRequested, this, [this] { editButton(st::sessions::MacroButton{}); });
    {
        const auto chosen = m_settings.buttonBars();
        std::vector<std::string> bars;
        if (chosen) {
            for (const QString& id : *chosen) bars.push_back(id.toStdString());
        } else {
            bars.emplace_back(st::sessions::kButtonBarFolderId);
        }
        setButtonBars(bars);
    }
    showButtonBars(m_settings.uiOptions().buttonBarVisible);
    m_commandPanel = new CommandPanel(manager, *m_controller, *m_buttonBar, m_commandDock);
    m_commandPanel->isBar = [this](const st::sessions::Id& folder) {
        const auto shown = buttonBars();
        return std::find(shown.begin(), shown.end(), folder) != shown.end();
    };
    m_commandDock->setWidget(m_commandPanel);
    connect(m_commandPanel, &CommandPanel::message, this, [this](const QString& m) { statusBar()->showMessage(m, 10000); });
    connect(m_commandPanel, &CommandPanel::editCommandRequested, this, [this](const st::sessions::MacroButton& b) { editButton(b); });
    connect(m_commandPanel, &CommandPanel::barToggled, this, [this](const st::sessions::Id& folder, bool show) { chooseButtonBar(folder, show); });
    connect(m_commandPanel, &CommandPanel::editMacroRequested, this, [this](const st::sessions::Id& id, bool create) {
        st::sessions::Macro m;
        if (create) {
            m.steps.push_back(st::sessions::MacroStep{});
        } else {
            auto loaded = m_manager->getMacro(id);
            if (!loaded.ok()) return;
            m = loaded.value();
        }
        MacroEditorDialog dialog(*m_manager, m, QString(), this);
        dialog.exec();
    });
    restoreState(m_settings.windowState());

    auto* menu = new QMenu(tr("&Sessions"), this);
    m_sessionsMenu = menu;
    menuBar()->insertMenu(m_toolsMenu->menuAction(), menu);  // before Tools and Help
    menu->addAction(m_browserDock->toggleViewAction());
    menu->addSeparator();
    menu->addAction(tr("New &SSH Session..."), this, [this] { m_browser->newSession(st::sessions::Protocol::Ssh); });
    menu->addAction(tr("New &Local Session..."), this, [this] { m_browser->newSession(st::sessions::Protocol::LocalShell); });
    menu->addAction(tr("New &Telnet Session..."), this, [this] { m_browser->newSession(st::sessions::Protocol::Telnet); });
    menu->addAction(tr("New Se&rial Session..."), this, [this] { m_browser->newSession(st::sessions::Protocol::Serial); });
    menu->addAction(tr("New &Raw TCP Session..."), this, [this] { m_browser->newSession(st::sessions::Protocol::RawTcp); });
    menu->addAction(tr("New &Folder..."), this, [this] { m_browser->newFolder(); });
    menu->addSeparator();
#ifdef ST_HAVE_SSH
    menu->addAction(tr("Open S&FTP for Selected Session"), this, [this] { m_browser->openSftpForSelected(); });
    menu->addAction(tr("Port &Forwarding for Selected Session..."), this, [this] { m_browser->openForwardingForSelected(); });
    menu->addSeparator();
#endif
    menu->addAction(tr("&Default Session..."), this, [this] { m_browser->editDefaultSession(); });
    auto* several = menu->addAction(tr("&Edit Several Sessions..."), this, [this] { m_browser->editSeveralSelected(); });
    auto* undo = menu->addAction(tr("&Undo Change to Several Sessions"), this, [this] { m_browser->undoEditSeveral(); });
    undo->setEnabled(false);
    connect(menu, &QMenu::aboutToShow, this, [this, several, undo] {
        several->setEnabled(!m_browser->selectedSessions().empty());
        undo->setEnabled(m_manager != nullptr && m_manager->undoableSessions() > 0);
    });
    menu->addAction(tr("&Credential Sets..."), this, &MainWindow::openCredentialSets);
    menu->addSeparator();
    auto* importMenu = menu->addMenu(tr("I&mport from"));
    importMenu->addAction(tr("&Delimited Text (CSV)..."), this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import delimited text"), QString(), tr("Delimited text (*.csv *.tsv *.txt);;All files (*)"));
        if (!path.isEmpty()) importDelimitedText(path);
    });
    importMenu->addAction(tr("&PuTTY Sessions..."), this, &MainWindow::importPuttySessions);
    importMenu->addAction(tr("&SecureCRT Settings Export (XML)..."), this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import SecureCRT sessions"), QString(), tr("SecureCRT settings export (*.xml)"));
        if (!path.isEmpty()) importSecureCrt(path);
    });
    menu->addAction(tr("&Import OpenSSH Configuration..."), this, [this] {
        OpenSshImportDialog dialog(*m_manager, QString::fromStdString(st::sshimport::defaultConfigPath()), this);
        dialog.exec();
        m_browser->reload();
    });
    menu->addAction(tr("&Export Sessions..."), this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Export sessions"), QStringLiteral("securet-sessions.json"),
                                                          tr("Session export (*.json)"));
        if (path.isEmpty()) return;
        QFile f(path);
        const QByteArray json = st::sessions::exportSessions(*m_manager);
        if (json.isEmpty() || !f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(json) != json.size()) {
            QMessageBox::warning(this, tr("Export sessions"), tr("The export could not be written to %1.").arg(path));
            return;
        }
        statusBar()->showMessage(tr("Sessions exported to %1 (no passwords or credential references).").arg(path), 8000);
    });
    menu->addAction(tr("Import &Sessions..."), this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import sessions"), QString(), tr("Session export (*.json)"));
        if (path.isEmpty()) return;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly) || f.size() > static_cast<qint64>(st::sessions::kMaxImportBytes)) {
            QMessageBox::warning(this, tr("Import sessions"), tr("The file cannot be read or is too large."));
            return;
        }
        const auto parsed = st::sessions::parseExport(f.readAll());
        if (!parsed.bundle) {
            QMessageBox::warning(this, tr("Import sessions"), tr("The file cannot be imported: %1").arg(QString::fromStdString(parsed.error)));
            return;
        }
        importBundle(*parsed.bundle);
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
    std::size_t index = 0;
    for (const Mode& m : {Mode{"Open a local terminal", true, false}, Mode{"Empty workspace", false, false},
                          Mode{"Restore previous workspace", true, true}}) {
        QAction* a = startup->addAction(tr(m.text));
        m_startupActions[index++] = a;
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
    startup->addSeparator();
    startup->addAction(tr("&Auto Sessions..."), this, &MainWindow::openAutoStartDialog);
}

bool MainWindow::importBundle(st::sessions::ImportBundle bundle) {
    if (m_manager == nullptr) return false;
    SessionImportDialog dialog(*m_manager, std::move(bundle), this);
    if (dialog.exec() != QDialog::Accepted) return false;
    const auto& r = dialog.report();
    statusBar()->showMessage(tr("Imported %1 session(s), %2 folder(s), %3 profile(s), %4 macro(s), %5 button(s); %6 skipped%7.")
                                 .arg(r.sessions).arg(r.folders).arg(r.profiles).arg(r.macros).arg(r.buttons).arg(r.skipped)
                                 .arg(r.errors.empty() ? QString() : tr(", %1 error(s)").arg(r.errors.size())), 10000);
    if (!r.notes.empty()) {
        QStringList lines;
        for (const auto& n : r.notes) lines << QString::fromStdString(n);
        if (lines.size() > 15) lines = lines.mid(0, 15) << tr("and %1 more").arg(r.notes.size() - 15);
        QMessageBox::information(this, tr("Import sessions"), lines.join(QLatin1Char('\n')));
    }
    m_browser->reload();
    return true;
}

void MainWindow::openCredentialSets() {
    if (m_manager == nullptr) return;
    CredentialSetsDialog dialog(*m_manager, this);
    dialog.exec();
}

void MainWindow::importDelimitedText(const QString& path) {
    if (m_manager == nullptr) return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > static_cast<qint64>(st::sessions::kMaxImportBytes)) {
        QMessageBox::warning(this, tr("Import delimited text"), tr("The file cannot be read or is too large."));
        return;
    }
    auto defaults = m_manager->defaultSession();
    DelimitedImportDialog dialog(QFileInfo(path).fileName(), f.readAll(), defaults.ok() ? std::move(defaults.value()) : st::sessions::SavedSession{}, this);
    if (dialog.exec() == QDialog::Accepted) importBundle(dialog.bundle());
}

void MainWindow::importPuttySessions() {
    if (m_manager == nullptr) return;
    std::vector<st::sessions::PuttySession> found;
    for (auto& s : st::platform::win::readRegistrySessions(nullptr, st::platform::win::kPuttySessionsKey, st::sessions::puttyValueNames())) {
        // The escapes stand for bytes in the Windows code page.
        found.push_back({textFileToUtf8(QByteArray::fromStdString(st::sessions::unescapePuttyName(s.key))), std::move(s.values)});
    }
    if (found.empty()) {
        QMessageBox::information(this, tr("Import PuTTY sessions"), tr("No PuTTY sessions were found for your Windows account."));
        return;
    }
    st::sessions::ImportDefaults defaults;
    if (auto d = m_manager->defaultSession(); d.ok()) defaults.base = std::move(d.value());
    defaults.username = defaults.base.ssh.username;
    auto bundle = st::sessions::bundleFromPutty(found, defaults);
    if (askForMissingUsers(bundle, tr("Import PuTTY sessions"))) importBundle(std::move(bundle));
}

bool MainWindow::askForMissingUsers(st::sessions::ImportBundle& bundle, const QString& title) {
    const auto missing = [](const st::sessions::ImportBundle::SessionEntry& e) {
        return e.session.protocol == st::sessions::Protocol::Ssh && e.session.ssh.username.empty() && !e.session.credentialSetId;
    };
    const auto n = std::ranges::count_if(bundle.sessions, missing);
    if (n == 0) return true;
    bool ok = false;
    const QString user = QInputDialog::getText(this, title, tr("%n SSH session(s) have no user name. User name for them:", nullptr, static_cast<int>(n)),
                                               QLineEdit::Normal, QString(), &ok);
    if (!ok) return false;
    for (auto& e : bundle.sessions) {
        if (missing(e)) e.session.ssh.username = user.trimmed().toStdString();
    }
    return true;
}

void MainWindow::importSecureCrt(const QString& path) {
    if (m_manager == nullptr) return;
    const QString title = tr("Import SecureCRT sessions");
    st::sessions::ImportDefaults defaults;
    if (auto d = m_manager->defaultSession(); d.ok()) defaults.base = std::move(d.value());
    defaults.username = defaults.base.ssh.username;
    // An export of many sessions is large (about 17 KB each): it is read and parsed on another thread.
    st::sessions::ParseResult parsed;
    QProgressDialog busy(tr("Reading %1...").arg(QFileInfo(path).fileName()), QString(), 0, 0, this);
    busy.setWindowTitle(title);
    busy.setWindowModality(Qt::WindowModal);
    busy.setMinimumDuration(400);
    QEventLoop loop;
    std::thread worker([&] {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly) || f.size() > st::sessions::kMaxSecureCrtBytes) {
            parsed.error = "the file cannot be read or is larger than 64 MB";
        } else {
            QByteArray bytes = f.readAll();
            parsed = st::sessions::bundleFromSecureCrt(bytes, defaults);
            st::security::secureZero(bytes.data(), static_cast<std::size_t>(bytes.size()));  // it can hold passwords
        }
        QMetaObject::invokeMethod(&loop, &QEventLoop::quit, Qt::QueuedConnection);
    });
    loop.exec();
    worker.join();
    busy.reset();
    if (!parsed.bundle) {
        QMessageBox::warning(this, title, tr("The file cannot be imported: %1").arg(QString::fromStdString(parsed.error)));
        return;
    }
    if (askForMissingUsers(*parsed.bundle, title)) importBundle(std::move(*parsed.bundle));
}

WorkspaceController::MissingHandler MainWindow::missingSessionHandler() {
    return [this](const MissingSession& missing) {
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
}

RestoreReport MainWindow::restoreWorkspace() {
    claim();
    return m_controller->restoreWorkspace(missingSessionHandler());
}

// -------------------------------------------- snapshots, auto sessions, recent

AutoStartReport MainWindow::openAutoSessions() {
    claim();
    const AutoStartReport report = m_controller->openAutoSessions(missingSessionHandler());
    if (report.sessions > 0) statusBar()->showMessage(tr("%n auto session(s) opened.", nullptr, report.sessions), 8000);
    return report;
}

SnapshotContent MainWindow::snapshotContent(bool thisWindowOnly) const {
    WorkspaceSnapshot all = m_controller->snapshotWorkspace();
    SnapshotContent out;
    const Workspace& ws = m_controller->workspace();
    for (const auto& tab : ws.tabs()) {
        if (thisWindowOnly && tab->window != m_window) continue;
        for (PaneId p : ws.paneOrder(tab->id)) {
            const Pane* pane = ws.pane(p);
            if (pane != nullptr && (pane->kind == PaneKind::Unsaved || (pane->kind == PaneKind::Scratchpad && pane->localSpec.empty()))) ++out.leftOut;
            else ++out.panes;
        }
    }
    if (thisWindowOnly) {
        // snapshotWorkspace() leaves out windows without a tab that can be kept: find ours among the rest.
        std::size_t index = 0;
        bool found = false;
        for (const Window& w : ws.windows()) {
            bool kept = false;
            for (TabId t : ws.windowTabs(w.id)) kept = kept || ws.snapshotTab(t, true).has_value();
            if (w.id == m_window) {
                found = kept;
                break;
            }
            if (kept) ++index;
        }
        WorkspaceSnapshot one;
        if (found) one.windows.push_back(std::move(all.windows[index]));
        all = std::move(one);
    }
    out.windows = static_cast<int>(all.windows.size());
    out.tabs = all.tabCount();
    out.json = st::workspace::toJson(all);
    return out;
}

void MainWindow::saveSnapshot() {
    if (m_manager == nullptr) return;
    SaveSnapshotDialog dialog(*m_manager, [this](bool one) { return snapshotContent(one); }, m_app->windows().size() > 1, this);
    if (dialog.exec() == QDialog::Accepted) {
        statusBar()->showMessage(tr("Saved snapshot \"%1\".").arg(QString::fromStdString(dialog.saved().name)), 8000);
    }
}

void MainWindow::manageSnapshots() {
    if (m_manager == nullptr) return;
    SnapshotManagerDialog dialog(*m_manager, [this](bool one) { return snapshotContent(one); }, this);
    if (dialog.exec() == QDialog::Accepted && !dialog.chosen().isEmpty()) openSnapshot(dialog.chosen());
}

RestoreReport MainWindow::openSnapshot(const QString& snapshotId) {
    RestoreReport report;
    if (m_manager == nullptr) return report;
    claim();
    const auto stored = m_manager->getSnapshot(snapshotId.toStdString());
    std::string why;
    auto snapshot = stored.ok() ? st::workspace::workspaceFromJson(stored.value().json, &why) : std::nullopt;
    if (!snapshot) {
        report.skipped = true;
        report.reason = QString::fromStdString(stored.ok() ? why : stored.error().message);
        statusBar()->showMessage(tr("The snapshot cannot be opened: %1").arg(report.reason), 12000);
        return report;
    }
    report = m_controller->openSnapshot(std::move(*snapshot), missingSessionHandler());
    const QString name = QString::fromStdString(stored.value().name);
    if (report.skipped) statusBar()->showMessage(tr("The snapshot \"%1\" cannot be opened: %2").arg(name, report.reason), 12000);
    else statusBar()->showMessage(tr("Opened snapshot \"%1\".").arg(name), 8000);
    return report;
}

void MainWindow::fillSnapshotMenu() {
    m_snapshotMenu->clear();
    if (m_manager != nullptr) {
        if (const auto all = m_manager->listSnapshots(); all.ok()) {
            for (const auto& s : all.value()) {
                m_snapshotMenu->addAction(QString::fromStdString(s.name).replace(QLatin1Char('&'), QStringLiteral("&&")), this,
                                          [this, id = QString::fromStdString(s.id)] { openSnapshot(id); });
            }
        }
    }
    if (m_snapshotMenu->isEmpty()) m_snapshotMenu->addAction(tr("(no snapshots)"))->setEnabled(false);
}

void MainWindow::openAutoStartDialog() {
    if (m_manager == nullptr) return;
    AutoStartDialog dialog(*m_manager, this);
    if (dialog.exec() == QDialog::Accepted) statusBar()->showMessage(tr("Auto sessions saved. They open at the next start."), 8000);
}

void MainWindow::openRecent(const st::sessions::RecentTarget& target) {
    claim();
    using st::sessions::Protocol;
    if (target.protocol == Protocol::Telnet) {
        st::conn::TelnetConfig config;
        config.endpoint.host = target.host;
        config.endpoint.port = static_cast<std::uint16_t>(target.port);
        m_controller->openTelnet(config);
    } else if (target.protocol == Protocol::RawTcp) {
        st::conn::RawTcpConfig config;
        config.endpoint.host = target.host;
        config.endpoint.port = static_cast<std::uint16_t>(target.port);
        m_controller->openRawTcp(config);
    } else if (target.username.empty()) {
        const bool v6 = target.host.find(':') != std::string::npos;
        quickConnect(QStringLiteral("ssh://%1:%2").arg(QString::fromStdString(v6 ? "[" + target.host + "]" : target.host)).arg(target.port));
    } else {
        st::ssh::SshSessionConfig config;
        config.host = target.host;
        config.port = static_cast<std::uint16_t>(target.port);
        config.username = target.username;
        m_controller->openSsh(config);
    }
}

void MainWindow::fillRecentMenu() {
    constexpr std::size_t kShown = 10;
    m_recentMenu->clear();
    const bool on = m_settings.uiOptions().rememberRecent;
    struct Entry {
        qint64 when;
        QString text;
        std::function<void()> open;
    };
    std::vector<Entry> entries;
    if (on && m_manager != nullptr) {
        const qint64 cleared = m_settings.recentClearedAt();
        if (const auto sessions = m_manager->listSessions(); sessions.ok()) {
            for (const auto& s : sessions.value()) {
                if (!s.enabled || s.lastUsedAt.value_or(0) <= cleared) continue;
                entries.push_back({*s.lastUsedAt, QString::fromStdString(s.name), [this, id = QString::fromStdString(s.id)] { openSavedSession(id); }});
            }
        }
        if (const auto targets = m_manager->recentTargets(); targets.ok()) {
            for (const auto& t : targets.value()) {
                const QString host = QString::fromStdString(t.host);
                const QString where = t.protocol == st::sessions::Protocol::Ssh ? QStringLiteral("%1@%2").arg(QString::fromStdString(t.username), host)
                                                                                : QString::fromLatin1(st::sessions::displayName(t.protocol)) + QLatin1Char(' ') + host;
                const bool usual = (t.protocol == st::sessions::Protocol::Ssh && t.port == 22) || (t.protocol == st::sessions::Protocol::Telnet && t.port == 23);
                entries.push_back({t.lastUsedAt, usual ? where : QStringLiteral("%1:%2").arg(where).arg(t.port), [this, t] { openRecent(t); }});
            }
        }
        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.when > b.when; });
        if (entries.size() > kShown) entries.resize(kShown);
    }
    int n = 0;
    for (auto& e : entries) {
        ++n;
        m_recentMenu->addAction(QStringLiteral("%1%2  %3").arg(n < 10 ? QStringLiteral("&") : QString()).arg(n).arg(e.text.replace(QLatin1Char('&'), QStringLiteral("&&"))),
                                this, [open = std::move(e.open)] { open(); });
    }
    if (entries.empty()) m_recentMenu->addAction(on ? tr("(none yet)") : tr("(switched off in Tools > Options)"))->setEnabled(false);
    m_recentMenu->addSeparator();
    m_recentMenu->addAction(tr("&Clear Recent List"), this, [this] {
        m_app->clearRecent();
        statusBar()->showMessage(tr("The list of recent connections is empty."), 5000);
    })->setEnabled(!entries.empty());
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
    const ActiveTerminal* active = currentTerminal();
    if (active == nullptr) {
        if (m_controller->isLocked(activePane())) m_status->setText(tr("Locked"));
        else if (const Scratchpad* pad = m_controller->scratchpad(activePane())) m_status->setText(pad->path().isEmpty() ? tr("Scratchpad, not saved") : QDir::toNativeSeparators(pad->path()));
        else m_status->setText(tr("No terminals open (Ctrl+Shift+T)"));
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

// ------------------------------------------------------------------ windows

void MainWindow::fillMoveTabMenu(QMenu* menu, TabId tab) {
    menu->clear();
    const Tab* t = m_controller->workspace().tab(tab);
    for (MainWindow* w : m_app->windows()) {
        if (w == this || t == nullptr) continue;
        const WindowId target = w->windowId();
        const QString title = tr("Window %1: %2").arg(m_controller->windowNumber(target)).arg(w->windowTitle().replace(QLatin1Char('&'), QStringLiteral("&&")));
        menu->addAction(title, this, [this, tab, target] { m_controller->moveTabToWindow(tab, target); });
    }
    if (menu->isEmpty()) menu->addAction(tr("(no other window)"))->setEnabled(false);
}

void MainWindow::fillMovePaneMenu(QMenu* menu, PaneId pane) {
    menu->clear();
    const Workspace& ws = m_controller->workspace();
    if (const Pane* p = ws.pane(pane)) {
        for (const auto& tab : ws.tabs()) {
            if (tab->id == p->tab) continue;
            QString title = m_controller->tabTitle(tab->id).replace(QLatin1Char('&'), QStringLiteral("&&"));
            if (ws.windows().size() > 1) title = tr("Window %1: %2").arg(m_controller->windowNumber(tab->window)).arg(title);
            const PaneId target = tab->activePane;
            menu->addAction(title, this, [this, pane, target] { m_controller->movePaneNextTo(pane, target, SplitDirection::Vertical); });
        }
    }
    if (menu->isEmpty()) menu->addAction(tr("(no other tab)"))->setEnabled(false);
}

void MainWindow::addPaneCommands(QMenu* menu, PaneId pane, bool tabLevel) {
    const Workspace& ws = m_controller->workspace();
    const Pane* p = ws.pane(pane);
    if (p == nullptr) return;
    using CloneTo = WorkspaceController::CloneTo;
    menu->addSeparator();
    if (m_controller->isLocked(pane)) {
        menu->addAction(tr("(locked)"))->setEnabled(false);
        return;
    }
    menu->addAction(tr("&Lock Session..."), this, [this, pane] { openLockDialog(LockScope::Pane, {pane}); });
    auto* clone = menu->addMenu(tr("C&lone"));
    clone->setEnabled(m_controller->canClone(pane));
    clone->addAction(tr("To New &Tab"), this, [this, pane] { m_controller->clone(pane, CloneTo::NewTab); });
    clone->addAction(tr("To &Split"), this, [this, pane] { m_controller->clone(pane, CloneTo::Split); });
    clone->addAction(tr("To New &Window"), this, [this, pane] { m_controller->clone(pane, CloneTo::NewWindow); });
    const bool alone = ws.windowTabs(m_window).size() < 2;
    const bool single = ws.paneOrder(p->tab).size() < 2;
    if (tabLevel) {
        const TabId tab = p->tab;
        menu->addAction(tr("Move Tab to New &Window"), this, [this, tab] { m_controller->moveTabToNewWindow(tab); })->setEnabled(!alone);
        fillMoveTabMenu(menu->addMenu(tr("Move Tab to W&indow")), tab);
    } else {
        auto* move = menu->addMenu(tr("&Move Pane"));
        move->addAction(tr("To New &Tab"), this, [this, pane] { m_controller->movePaneToNewTab(pane); })->setEnabled(!single);
        move->addAction(tr("To New &Window"), this, [this, pane] { m_controller->movePaneToNewWindow(pane); })->setEnabled(!single || !alone);
        fillMovePaneMenu(move->addMenu(tr("To &Other Tab")), pane);
    }
    if (isFullScreen()) {
        menu->addSeparator();
        menu->addAction(tr("Leave &Full Screen"), this, [this] { setFullScreen(false); });
    }
}

void MainWindow::showPaneMenu(PaneId pane, const QPoint& globalPos) {
    if (m_controller->workspace().pane(pane) == nullptr) return;
    QMenu menu(this);
    auto* reconnect = menu.addAction(tr("&Reconnect"), this, [this, pane] { m_controller->reconnect(pane); });
    reconnect->setEnabled(m_controller->canReconnect(pane));
    menu.addAction(tr("&Close Pane"), this, [this, pane] { m_controller->closePane(pane); });
    addPaneCommands(&menu, pane, false);
    menu.exec(globalPos);
}

void MainWindow::setAlwaysOnTop(bool on) {
    if (m_alwaysOnTop == on) return;
    m_alwaysOnTop = on;
    if (windowHandle() != nullptr) {
        // QWidget::setWindowFlag() would hide the window and create a new native one; the native flag can be changed as it is.
        windowHandle()->setFlag(Qt::WindowStaysOnTopHint, on);
        overrideWindowFlags(on ? windowFlags() | Qt::WindowStaysOnTopHint : windowFlags() & ~Qt::WindowFlags(Qt::WindowStaysOnTopHint));
    } else {
        setWindowFlag(Qt::WindowStaysOnTopHint, on);  // not shown yet
    }
    updateActions();
}

void MainWindow::setFullScreen(bool on) {
    if (on == isFullScreen()) return;
    if (on) {
        m_beforeFullScreen = BeforeFullScreen{isMaximized(), m_mainToolBar->isVisible(), m_buttonBar != nullptr && m_buttonBar->isVisible(),
                                              m_connectBar != nullptr && m_connectBar->isVisible()};
        menuBar()->hide();
        m_mainToolBar->hide();
        if (m_buttonBar != nullptr) showButtonBars(false);
        if (m_connectBar != nullptr) m_connectBar->hide();
        showFullScreen();
        const QString key = action(ActionId::FullScreen)->shortcut().toString(QKeySequence::NativeText);
        statusBar()->showMessage(key.isEmpty() ? tr("Full screen. The context menu of a tab or terminal leaves it.")
                                               : tr("Full screen. %1 or the context menu of a tab or terminal leaves it.").arg(key),
                                 8000);
    } else {
        const BeforeFullScreen before = m_beforeFullScreen.value_or(BeforeFullScreen{});
        m_beforeFullScreen.reset();
        if (before.maximized) showMaximized();
        else showNormal();
        menuBar()->show();
        m_mainToolBar->setVisible(before.mainToolBar);
        if (m_buttonBar != nullptr) showButtonBars(before.buttonBar);
        if (m_connectBar != nullptr) m_connectBar->setVisible(before.connectBar);
    }
    updateActions();
}

void MainWindow::reportVisibility() {
    if (!m_released) m_controller->setWindowVisible(m_window, isVisible() && !isMinimized());
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    reportVisibility();
}

void MainWindow::hideEvent(QHideEvent* event) {
    QMainWindow::hideEvent(event);
    reportVisibility();
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (m_controller == nullptr) return;
    if (event->type() == QEvent::WindowStateChange) {
        reportVisibility();
        if (isMinimized() && !m_released && m_app->tray().takesMinimized()) {
            QTimer::singleShot(0, this, [this] {
                if (isMinimized()) m_app->tray().hideWindow(*this);
            });
        }
        // Windows itself can end full screen (Win+Down): the bars come back then, too.
        if (!isFullScreen() && m_beforeFullScreen && !isMinimized()) {
            menuBar()->show();
            m_mainToolBar->setVisible(m_beforeFullScreen->mainToolBar);
            if (m_buttonBar != nullptr) showButtonBars(m_beforeFullScreen->buttonBar);
            if (m_connectBar != nullptr) m_connectBar->setVisible(m_beforeFullScreen->connectBar);
            m_beforeFullScreen.reset();
        }
    } else if (event->type() == QEvent::ActivationChange && isActiveWindow()) {
        claim();
    }
}

void MainWindow::handOverDocks(MainWindow& heir) {
#ifdef ST_HAVE_SSH
    while (m_sftpTabs->count() > 0) {
        QWidget* browser = m_sftpTabs->widget(0);
        const QString title = m_sftpTabs->tabText(0);
        browser->disconnect(this);
        m_sftpTabs->removeTab(0);
        heir.addSftpTab(browser, title);
        heir.statusBar()->showMessage(tr("The SFTP browser \"%1\" moved here from the window that was closed.").arg(title), 10000);
    }
    while (m_fwdTabs->count() > 0) {
        QWidget* view = m_fwdTabs->widget(0);
        const QString title = m_fwdTabs->tabText(0);
        m_fwdTabs->removeTab(0);
        heir.addForwardingTab(view, title);
        heir.statusBar()->showMessage(tr("The port forwarding of \"%1\" moved here from the window that was closed.").arg(title), 10000);
    }
#else
    (void)heir;
#endif
}

void MainWindow::release() {
    if (m_released) return;
    m_released = true;
    m_statusTimer.stop();
    m_largeTimer.stop();
    m_stressTimer.stop();
    close();
    // The first window owns what all windows share: it stays, hidden, until the application ends.
    if (!m_owned) deleteLater();
}

void MainWindow::storeLayout() const {
    if (!isFullScreen()) {  // the next start is not full screen, and has its bars
        m_settings.setWindowGeometry(saveGeometry());
        m_settings.setWindowState(m_lock.hidden ? m_lock.state : saveState());  // a lock hides docks and bars only for now
    }
    m_settings.sync();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (m_released || m_app->quitting()) {
        event->accept();
        return;
    }
    if (m_app->windows().size() > 1 && !m_app->sessionEnding()) {
        // One of several: its tabs are closed, the application goes on.
        m_controller->closeWindow(m_window);
        event->setAccepted(m_released);
        return;
    }
    claim();
    if (m_app->tray().takesClosed() && !m_app->sessionEnding()) {
        event->ignore();  // the last window hides in the notification area; Exit ends the application
        m_app->tray().hideWindow(*this);
        return;
    }
    event->setAccepted(m_app->quit());
}

}  // namespace st::ui

#include "ui/MainWindow.h"

#include <QActionGroup>
#include <set>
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
#include <QToolBar>
#include <QSet>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>
#include <QHeaderView>
#include <QToolButton>
#include <QVBoxLayout>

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
#include "ui/CommandPalette.h"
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
        browser->remoteEditor()->setEditorProgram(m_settings.uiOptions().remoteEditor);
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
        m_sftp->requestClose(m_sftpTabs->widget(index)->property("sftpId").toULongLong());  // asks about unsaved edits (Phase 13)
    });
    buildTransfersDock();
#endif
    // X/Y/ZMODEM: modal questions for every terminal; ZMODEM auto-detection (offers only) is a remembered choice.
    m_controller->setTransferDialogs(TerminalTransferDialogs::defaults(this));
    // Preferences from settings.ini (Phase 11: these were in the Windows registry before; they are not carried over).
    {
        const auto options = m_settings.uiOptions();
        m_controller->setTransferAutoDetect(options.zmodemAutoDetect);
        Preferences::instance().setConfirmMultilinePaste(options.confirmMultilinePaste);
        Preferences::instance().setDownloadFolder(options.downloadFolder);
        Preferences::instance().setTerminalPadding(options.terminalPadding);
        // "Don't ask again" in a paste confirmation changes the preference: stored here.
        connect(&Preferences::instance(), &Preferences::changed, this, [this] {
            m_settings.setConfirmMultilinePaste(Preferences::instance().confirmMultilinePaste());
        });
    }

    m_status = new QLabel(this);
    statusBar()->addPermanentWidget(m_status);

    connect(&m_statusTimer, &QTimer::timeout, this, &MainWindow::updateStatus);
    m_statusTimer.start(500);
    m_fpsTimer.start();
    m_largeTimer.setInterval(0);
    connect(&m_largeTimer, &QTimer::timeout, this, &MainWindow::produceLargeOutput);
    m_stressTimer.setInterval(0);
    connect(&m_stressTimer, &QTimer::timeout, this, &MainWindow::produceStressFrame);

    {
        // Customised shortcuts (settings.ini [shortcuts]). Invalid, reserved or conflicting entries fall back to defaults.
        QStringList rejected;
        setActiveShortcuts(ShortcutMap::fromOverrides(m_settings.shortcutOverrides(), &rejected));
        for (const QString& r : rejected) ST_WARN("ui", "ignored shortcut setting: {}", r.toStdString());
    }
    installDialogKeyboardRules();  // Tab leaves text fields and tables in every dialog (Phase 12)
    buildActions();
    buildMenus();
    buildToolBar();
    buildHelpMenu();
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

TerminalTransfer* MainWindow::currentTransfer() const {
    const ActiveTerminal* t = m_controller->activeTerminal();
    return t != nullptr ? t->transfer() : nullptr;
}

#ifdef ST_HAVE_SSH
void MainWindow::buildTransfersDock() {
    // Terminal file transfers of all panes in one table (the SFTP browsers keep their own).
    auto* panel = new QWidget(this);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(2, 2, 2, 2);
    m_xferModel = new st::sftp::SftpTransferModel(panel);
    m_xferView = new QTableView(panel);
    m_xferView->setObjectName(QStringLiteral("terminalTransferView"));
    m_xferView->setModel(m_xferModel);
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
    connect(clear, &QPushButton::clicked, this, [this] { m_xferModel->clearFinished(); });
    m_xferDock = new QDockWidget(tr("Terminal Transfers"), this);
    m_xferDock->setObjectName(QStringLiteral("terminalTransfersDock"));
    m_xferDock->setWidget(panel);
    addDockWidget(Qt::BottomDockWidgetArea, m_xferDock);
    // The bottom docks share the full width as tabs (Phase 12 gallery: side by side, the Port Forwarding dock cut off
    // its status and columns). Each is raised when it is used; a layout the user arranged is restored over this.
    tabifyDockWidget(m_sftpDock, m_fwdDock);
    tabifyDockWidget(m_sftpDock, m_xferDock);
    m_xferDock->hide();
    connect(m_controller, &WorkspaceController::transferProgress, this, [this](PaneId pane, const st::sftp::TransferProgress& p) {
        const bool fresh = m_xferModel->find(p.id) == nullptr;
        m_xferPanes[p.id] = pane;
        m_xferModel->update(p);
        if (fresh) {
            m_xferDock->show();
            m_xferDock->raise();
        }
    });
}

void MainWindow::cancelSelectedTerminalTransfers() {
    QList<QModelIndex> rows = m_xferView->selectionModel() != nullptr ? m_xferView->selectionModel()->selectedRows() : QList<QModelIndex>{};
    if (rows.isEmpty() && m_xferModel->rowCount() == 1) rows.push_back(m_xferModel->index(0, 0));
    for (const QModelIndex& index : rows) {
        const auto id = m_xferModel->idAt(index.row());
        const auto it = m_xferPanes.find(id);
        if (it == m_xferPanes.end()) continue;
        ActiveTerminal* term = m_controller->terminal(it->second);
        if (term != nullptr && term->transfer()->progress().id == id) term->transfer()->cancel();
    }
}
#endif

st::conn::SerialTransport* MainWindow::currentSerial() const {
    const ActiveTerminal* t = m_controller->activeTerminal();
    return t != nullptr ? qobject_cast<st::conn::SerialTransport*>(t->streamTransport()) : nullptr;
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
    a->setShortcutContext(Qt::WindowShortcut);
    if (def.installAsShortcut) {
        QMainWindow::addAction(a);  // active even when the menu is not open
    }
    connect(a, &QAction::triggered, this, [h = std::move(handler)] { h(); });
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
    for (const ActionDef& d : actionDefs()) applyShortcut(d.id);
    statusBar()->showMessage(tr("Keyboard shortcuts updated"), 5000);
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
    addAction(ActionId::MacroRecord, [this] { startMacroRecording(); });
    addAction(ActionId::MacroStopRecording, [this] { stopMacroRecording(); });
    addAction(ActionId::MacroCancel, [this] { m_controller->cancelMacro(m_controller->workspace().activePane()); });
    addAction(ActionId::MacroManage, [this] { openMacroManager(); });
    addAction(ActionId::ToggleButtonBar, [this] {
        if (m_buttonBar == nullptr) return;
        m_buttonBar->setVisible(!m_buttonBar->isVisible());
        m_settings.setButtonBarVisible(m_buttonBar->isVisible());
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
    return out;
}

std::optional<std::pair<std::string, QString>> MainWindow::activeSavedSession() const {
    const Pane* p = m_controller->workspace().pane(m_controller->workspace().activePane());
    if (p == nullptr || p->kind != st::workspace::PaneKind::Saved || m_manager == nullptr) return std::nullopt;
    auto s = m_manager->getSession(p->savedSessionId);
    if (!s.ok()) return std::nullopt;
    return std::make_pair(p->savedSessionId, QString::fromStdString(s.value().name));
}

void MainWindow::startMacroRecording() {
    if (!m_controller->startRecording(m_controller->workspace().activePane())) {
        statusBar()->showMessage(tr("Recording needs a connected pane (and only one recording runs at a time)."), 8000);
    } else {
        statusBar()->showMessage(tr("Recording what you type in this pane. Answers to password prompts are never recorded."), 8000);
    }
    updateActions();
}

void MainWindow::stopMacroRecording() {
    auto recorded = m_controller->stopRecording();
    updateActions();
    if (!recorded) return;
    if (recorded->steps.empty()) {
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
    draft.steps = recorded->steps;
    QString note = tr("Review what was recorded: every step is shown below. Nothing is saved until you choose Save.");
    if (recorded->skippedSecretInputs > 0) {
        note += QLatin1Char(' ') + tr("%n answer(s) typed at a password or verification-code prompt were not recorded; add a "
                                      "\"Wait for\" step for the prompt and a \"Send saved password\" step right after it where the "
                                      "macro needs one.",
                                      nullptr, recorded->skippedSecretInputs);
    }
    if (recorded->unknownKeys > 0) {
        note += QLatin1Char(' ') + tr("%n key(s) without a name (for example with Alt or Ctrl held) were left out.", nullptr, recorded->unknownKeys);
    }
    if (recorded->full) note += QLatin1Char(' ') + tr("The recording stopped at 256 steps.");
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
    m_demoTerminalAction = fileMenu->addAction(tr("New &Demo Terminal (loopback, no shell)"), this, [this] { openLoopbackDemo(); });
    m_demoTerminalAction->setVisible(false);  // diagnostics only (--diagnostics)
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
    editMenu->addAction(tr("&Keyboard Shortcuts..."), this, [this] { openShortcutEditor(); });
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
    auto done = [this, sessionId, privateKeyPath](const st::sftp::SftpOperationResult& result) {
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
    // Stored first, then applied to everything running: nothing waits for a restart.
    m_settings.setUiOptions(values.ui);
    m_settings.sync();
    m_controller->setTransferAutoDetect(values.ui.zmodemAutoDetect);
    if (m_xferAutoDetect != nullptr) {
        const QSignalBlocker block(m_xferAutoDetect);
        m_xferAutoDetect->setChecked(values.ui.zmodemAutoDetect);
    }
    Preferences::instance().setDownloadFolder(values.ui.downloadFolder);
    Preferences::instance().setConfirmMultilinePaste(values.ui.confirmMultilinePaste);
    Preferences::instance().setTerminalPadding(values.ui.terminalPadding);
    if (m_buttonBar != nullptr) m_buttonBar->setVisible(values.ui.buttonBarVisible);
#ifdef ST_HAVE_SSH
    for (const auto id : m_sftp->ids()) {
        if (SftpBrowser* b = m_sftp->browser(id)) b->remoteEditor()->setEditorProgram(values.ui.remoteEditor);
    }
#endif
    st::log::logger().setLevel(values.ui.logLevel);
    if (!values.ui.warnBeforeBroadcast) m_broadcastConfirmationShown = false;
    if (values.app) {
        // Startup behaviour and the default shell apply to the next start and the next new terminal; the default
        // profile to the next new terminal (open ones keep theirs). The Sessions > Startup menu shows the same value.
        if (m_startupActions[0] != nullptr) {
            const int mode = values.app->restoreWorkspaceAtStartup ? 2 : values.app->openLocalShellAtStartup ? 0 : 1;
            m_startupActions[static_cast<std::size_t>(mode)]->setChecked(true);
        }
    }
    updateActions();
    statusBar()->showMessage(tr("Options saved."), 5000);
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
    connect(c, &WorkspaceController::transferActiveChanged, this, [this](PaneId, bool) { updateActions(); });
    connect(c, &WorkspaceController::recordingChanged, this, [this](bool, PaneId) { updateActions(); });
    connect(c, &WorkspaceController::macroStateChanged, this, [this](PaneId) { updateActions(); });
    connect(m_view, &WorkspaceView::stopRecordingRequested, this, &MainWindow::stopMacroRecording);
    connect(c, &WorkspaceController::paneStatusChanged, this, [this](PaneId, PaneStatus) { updateActions(); });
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
                                                         m_controller->tabTitle(m_controller->workspace().activeTabId()),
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

void MainWindow::setBroadcastModeFromUi(BroadcastMode mode) {
    if (mode == BroadcastMode::Disabled) {
        m_controller->setBroadcastMode(mode);
        return;
    }
    if (!m_broadcastConfirmationShown && m_settings.uiOptions().warnBeforeBroadcast) {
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
        if (dontAsk->isChecked()) m_settings.setWarnBeforeBroadcast(false);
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

void MainWindow::openFirstLocalShell(const QString& spec, const QString& workingDirectory) {
    (void)m_controller->openLocal(spec, Placement::NewTab, workingDirectory, true);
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
    delete m_buttonBar;  // it observes the previous manager
    m_buttonBar = nullptr;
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
    m_buttonBar = new ButtonBar(manager, *m_controller, this);
    addToolBar(Qt::TopToolBarArea, m_buttonBar);
    m_buttonBar->setVisible(m_settings.uiOptions().buttonBarVisible);
    connect(m_buttonBar, &ButtonBar::message, this, [this](const QString& m) { statusBar()->showMessage(m, 10000); });
    connect(m_buttonBar, &ButtonBar::editRequested, this, [this](const st::sessions::MacroButton& b) { editButton(b); });
    connect(m_buttonBar, &ButtonBar::newButtonRequested, this, [this] { editButton(st::sessions::MacroButton{}); });
    connect(m_buttonBar, &ButtonBar::manageRequested, this, &MainWindow::openMacroManager);
    restoreState(m_settings.windowState());

    auto* menu = new QMenu(tr("&Sessions"), this);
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
        SessionImportDialog dialog(*m_manager, *parsed.bundle, this);
        if (dialog.exec() == QDialog::Accepted) {
            const auto& r = dialog.report();
            statusBar()->showMessage(tr("Imported %1 session(s), %2 folder(s), %3 profile(s), %4 macro(s), %5 button(s); %6 skipped%7.")
                                         .arg(r.sessions).arg(r.folders).arg(r.profiles).arg(r.macros).arg(r.buttons).arg(r.skipped)
                                         .arg(r.errors.empty() ? QString() : tr(", %1 error(s)").arg(r.errors.size())), 10000);
            m_browser->reload();
        }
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
#ifdef ST_HAVE_SSH
    // Phase 13: edited remote files with changes that were not uploaded are never dropped silently. Ask first (the box
    // is not modal for the application); the window closes when the answer allows it.
    if (!m_closeApproved && m_sftp->hasUnsavedEdits()) {
        event->ignore();
        QPointer<MainWindow> self(this);
        (void)m_sftp->requestCloseAll([self] {
            if (!self) return;
            self->m_closeApproved = true;
            QTimer::singleShot(0, self, [self] {
                if (self) self->close();
            });
        });
        return;
    }
#endif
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

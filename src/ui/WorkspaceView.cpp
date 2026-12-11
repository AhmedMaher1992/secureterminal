#include "ui/WorkspaceView.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QEvent>
#include <QIcon>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <unordered_set>

#include "ui/ActiveTerminal.h"
#include "ui/LogonRunner.h"
#include "ui/MacroRunner.h"
#include "ui/ReconnectScheduler.h"
#include "ui/TabTitle.h"
#include "ui/WorkspaceController.h"
#include "ui/terminal/TerminalView.h"

namespace st::ui {

using namespace st::workspace;

// ---------------------------------------------------------------- PaneFrame

PaneFrame::PaneFrame(PaneId pane, TabId tab, QWidget* parent) : QFrame(parent), m_pane(pane), m_tab(tab) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setSpacing(0);
    m_reconnectBar = new ReconnectBar(this);  // hidden until a reconnect needs attention
    layout->addWidget(m_reconnectBar);
    m_cleartextIndicator = new QLabel(this);
    m_cleartextIndicator->setObjectName(QStringLiteral("cleartextIndicator"));
    m_cleartextIndicator->setContentsMargins(6, 2, 6, 2);
    m_cleartextIndicator->setAutoFillBackground(true);
    m_cleartextIndicator->setWordWrap(true);
    {
        QPalette warn = m_cleartextIndicator->palette();
        warn.setColor(QPalette::Window, QColor(0xFF, 0xF4, 0xCE));
        warn.setColor(QPalette::WindowText, QColor(0x5C, 0x2B, 0x00));
        m_cleartextIndicator->setPalette(warn);
    }
    m_cleartextIndicator->hide();
    layout->addWidget(m_cleartextIndicator);
    m_agentIndicator = new QLabel(this);
    m_agentIndicator->setObjectName(QStringLiteral("agentIndicator"));
    m_agentIndicator->setContentsMargins(6, 2, 6, 2);
    m_agentIndicator->setAutoFillBackground(true);
    QPalette p = m_agentIndicator->palette();
    p.setColor(QPalette::Window, QColor(0xFD, 0xE2, 0xE1));
    p.setColor(QPalette::WindowText, QColor(0x7A, 0x12, 0x0B));
    m_agentIndicator->setPalette(p);
    m_agentIndicator->hide();
    layout->addWidget(m_agentIndicator);
    m_logonBar = new QWidget(this);
    m_logonBar->setObjectName(QStringLiteral("logonBar"));
    auto* logonLayout = new QHBoxLayout(m_logonBar);
    logonLayout->setContentsMargins(6, 2, 6, 2);
    m_logonText = new QLabel(m_logonBar);
    m_logonCancel = new QPushButton(tr("Cancel"), m_logonBar);
    logonLayout->addWidget(m_logonText, 1);
    logonLayout->addWidget(m_logonCancel);
    connect(m_logonCancel, &QPushButton::clicked, this, [this] {
        if (m_logonRunner) m_logonRunner->cancel();
    });
    m_logonBar->hide();
    layout->addWidget(m_logonBar);
    m_macroBar = new QWidget(this);
    m_macroBar->setObjectName(QStringLiteral("macroBar"));
    auto* macroLayout = new QHBoxLayout(m_macroBar);
    macroLayout->setContentsMargins(6, 2, 6, 2);
    m_macroText = new QLabel(m_macroBar);
    m_macroCancel = new QPushButton(tr("Cancel"), m_macroBar);
    m_macroCancel->setObjectName(QStringLiteral("macroCancel"));
    macroLayout->addWidget(m_macroText, 1);
    macroLayout->addWidget(m_macroCancel);
    connect(m_macroCancel, &QPushButton::clicked, this, [this] {
        if (m_macroRunner) m_macroRunner->cancel();
    });
    m_macroBar->hide();
    layout->addWidget(m_macroBar);
    m_recordBar = new QWidget(this);
    m_recordBar->setObjectName(QStringLiteral("recordBar"));
    m_recordBar->setAutoFillBackground(true);
    {
        QPalette rec = m_recordBar->palette();
        rec.setColor(QPalette::Window, QColor(0xFD, 0xE2, 0xE1));
        rec.setColor(QPalette::WindowText, QColor(0x7A, 0x12, 0x0B));
        m_recordBar->setPalette(rec);
    }
    auto* recordLayout = new QHBoxLayout(m_recordBar);
    recordLayout->setContentsMargins(6, 2, 6, 2);
    auto* recordText = new QLabel(tr("\u25CF Recording a macro: what you type here is captured (never at a password prompt)."), m_recordBar);
    auto* recordStop = new QPushButton(tr("Stop and Review..."), m_recordBar);
    recordStop->setObjectName(QStringLiteral("recordStop"));
    recordLayout->addWidget(recordText, 1);
    recordLayout->addWidget(recordStop);
    connect(recordStop, &QPushButton::clicked, this, &PaneFrame::stopRecordingRequested);
    m_recordBar->hide();
    layout->addWidget(m_recordBar);
    // Phase 13: a local shell that could not be started; another one can be picked here.
    m_shellBar = new QWidget(this);
    m_shellBar->setObjectName(QStringLiteral("shellBar"));
    auto* shellLayout = new QHBoxLayout(m_shellBar);
    shellLayout->setContentsMargins(6, 2, 6, 2);
    auto* shellText = new QLabel(tr("The shell could not be started. Start &another shell:"), m_shellBar);
    m_shellChoice = new QComboBox(m_shellBar);
    m_shellChoice->setObjectName(QStringLiteral("shellChoice"));
    m_shellChoice->setAccessibleName(tr("Shell to start"));
    shellText->setBuddy(m_shellChoice);
    m_shellStart = new QPushButton(tr("&Start"), m_shellBar);
    m_shellStart->setObjectName(QStringLiteral("shellStart"));
    auto* shellOther = new QPushButton(tr("&Other Program..."), m_shellBar);
    shellOther->setObjectName(QStringLiteral("shellOther"));
    shellLayout->addWidget(shellText);
    shellLayout->addWidget(m_shellChoice, 1);
    shellLayout->addWidget(m_shellStart);
    shellLayout->addWidget(shellOther);
    connect(m_shellStart, &QPushButton::clicked, this, [this] {
        const QString spec = m_shellChoice->currentData().toString();
        if (!spec.isEmpty()) emit shellChosen(spec);
    });
    connect(shellOther, &QPushButton::clicked, this, [this] {
        const QString program = QFileDialog::getOpenFileName(this, tr("Shell Program"), QString(), tr("Programs (*.exe)"));
        if (!program.isEmpty()) emit shellChosen(QDir::toNativeSeparators(program));
    });
    m_shellBar->hide();
    layout->insertWidget(0, m_shellBar);
}

void PaneFrame::setShellChoices(const std::vector<std::pair<QString, QString>>& choices, bool show) {
    m_shellChoice->clear();
    for (const auto& [name, spec] : choices) m_shellChoice->addItem(name, spec);
    m_shellStart->setEnabled(m_shellChoice->count() > 0);
    m_shellBar->setVisible(show);
}

void PaneFrame::setMacroRunner(MacroRunner* runner) {
    if (m_macroRunner != runner) {
        disconnect(m_macroConnection);
        m_macroRunner = runner;
        if (runner != nullptr) m_macroConnection = connect(runner, &MacroRunner::changed, this, &PaneFrame::refreshMacro);
    }
    refreshMacro();
}

void PaneFrame::refreshMacro() {
    if (!m_macroRunner || m_macroRunner->state() == MacroRunner::State::Idle || m_macroRunner->state() == MacroRunner::State::Done) {
        m_macroBar->hide();
        return;
    }
    m_macroText->setText(m_macroRunner->statusText());
    m_macroCancel->setVisible(m_macroRunner->running());
    m_macroBar->show();
}

void PaneFrame::setRecording(bool recording) { m_recordBar->setVisible(recording); }

void PaneFrame::setLogonRunner(LogonRunner* runner) {
    if (m_logonRunner != runner) {
        disconnect(m_logonConnection);
        m_logonRunner = runner;
        if (runner != nullptr) m_logonConnection = connect(runner, &LogonRunner::changed, this, &PaneFrame::refreshLogon);
    }
    refreshLogon();
}

void PaneFrame::refreshLogon() {
    if (!m_logonRunner || m_logonRunner->state() == LogonRunner::State::Idle || m_logonRunner->state() == LogonRunner::State::Done) {
        m_logonBar->hide();
        return;
    }
    m_logonText->setText(m_logonRunner->statusText());
    m_logonCancel->setVisible(m_logonRunner->state() == LogonRunner::State::Running);
    m_logonBar->show();
}

void PaneFrame::setAgentForwarding(bool active, quint64 requests) {
    if (!active) {
        m_agentIndicator->hide();
        return;
    }
    m_agentIndicator->setText(requests == 0
                                  ? tr("Agent forwarding requested: the server may use your SSH keys while connected")
                                  : tr("Agent forwarding in use: the server is using your SSH keys (%n request(s))", nullptr,
                                       static_cast<int>(requests)));
    m_agentIndicator->setToolTip(tr("Only key listing and signing are passed on; adding, removing or locking keys is refused."));
    m_agentIndicator->show();
}

void PaneFrame::setReconnectScheduler(ReconnectScheduler* scheduler) { m_reconnectBar->setScheduler(scheduler); }

void PaneFrame::setCleartext(bool unencrypted, const QString& description) {
    m_cleartextIndicator->setText(QStringLiteral("\U0001F513 ") + description);
    m_cleartextIndicator->setToolTip(tr("Telnet and raw TCP do not encrypt anything. Prefer SSH where the device supports it."));
    m_cleartextIndicator->setVisible(unencrypted);
}

void PaneFrame::setTerminalView(TerminalView* view) {
    if (m_view == view) {
        return;
    }
    m_view = view;
    if (view != nullptr) {
        layout()->addWidget(view);  // reparents; the view object itself is never recreated
        view->show();
    }
}

void PaneFrame::setActive(bool active, bool showBorder) {
    if (m_active != active || m_border != showBorder) {
        m_active = active;
        m_border = showBorder;
        update();
    }
}

void PaneFrame::paintEvent(QPaintEvent* event) {
    QFrame::paintEvent(event);
    if (m_active && m_border) {
        QPainter p(this);
        p.setPen(QPen(palette().color(QPalette::Highlight), 2));
        p.drawRect(rect().adjusted(1, 1, -1, -1));
    }
}

// ----------------------------------------------------------------- helpers

namespace {

QIcon dot(const QColor& color) {
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(color);
    p.setPen(Qt::NoPen);
    p.drawEllipse(QRectF(2, 2, 8, 8));
    return QIcon(pm);
}

QIcon iconFor(PaneStatus s) {
    static const QIcon green = dot(QColor(0x2e, 0xa0, 0x43)), amber = dot(QColor(0xd9, 0xa4, 0x00)), red = dot(QColor(0xd1, 0x24, 0x2f)),
                       grey = dot(QColor(0x80, 0x80, 0x80)), orange = dot(QColor(0xe0, 0x7a, 0x1f));
    switch (s) {
        case PaneStatus::Running:
        case PaneStatus::Connected: return green;
        case PaneStatus::Connecting:
        case PaneStatus::Authenticating:
        case PaneStatus::HostKeyVerification: return amber;
        case PaneStatus::Disconnecting: return orange;
        case PaneStatus::Failed: return red;
        case PaneStatus::Disconnected:
        case PaneStatus::Queued:
        case PaneStatus::Idle: return grey;
    }
    return grey;
}

}  // namespace

// ----------------------------------------------------------- WorkspaceView

WorkspaceView::WorkspaceView(WorkspaceController& controller, QWidget* parent) : QWidget(parent), m_controller(controller) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    m_tabs = new QTabWidget(this);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setDocumentMode(true);
    m_tabs->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tabs->tabBar()->installEventFilter(this);
    layout->addWidget(m_tabs);

    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int index) {
        if (!m_syncing) {
            m_controller.activateTab(tabAt(index));
        }
    });
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](int index) { m_controller.closeTab(tabAt(index)); });
    connect(m_tabs->tabBar(), &QTabBar::tabMoved, this, [this](int, int to) {
        if (!m_syncing) {
            m_controller.moveTab(tabAt(to), to);
        }
    });
    connect(m_tabs->tabBar(), &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        const int i = m_tabs->tabBar()->tabAt(pos);
        if (i >= 0) {
            emit tabContextMenuRequested(tabAt(i), m_tabs->tabBar()->mapToGlobal(pos));
        }
    });

    connect(&m_controller, &WorkspaceController::tabAdded, this, &WorkspaceView::onTabAdded);
    connect(&m_controller, &WorkspaceController::tabRemoved, this, &WorkspaceView::onTabRemoved);
    connect(&m_controller, &WorkspaceController::layoutChanged, this, &WorkspaceView::rebuild);
    connect(&m_controller, &WorkspaceController::paneSecurityChanged, this, [this](PaneId pane, bool unencrypted, const QString& text) {
        if (PaneFrame* f = frameFor(pane)) f->setCleartext(unencrypted, text);
    });
    connect(&m_controller, &WorkspaceController::agentForwardingChanged, this, [this](PaneId pane, bool active, quint64 requests) {
        if (PaneFrame* f = frameFor(pane)) {
            f->setAgentForwarding(active, requests);
        }
    });
    connect(&m_controller, &WorkspaceController::logonStateChanged, this, [this](PaneId pane) {
        if (PaneFrame* f = frameFor(pane)) {
            f->setLogonRunner(m_controller.logonRunner(pane));
        }
    });
    connect(&m_controller, &WorkspaceController::macroStateChanged, this, [this](PaneId pane) {
        if (PaneFrame* f = frameFor(pane)) {
            f->setMacroRunner(m_controller.macroRunner(pane));
        }
    });
    connect(&m_controller, &WorkspaceController::recordingChanged, this, [this](bool recording, PaneId pane) {
        if (PaneFrame* f = frameFor(pane)) {
            f->setRecording(recording);
        }
    });
    connect(&m_controller, &WorkspaceController::reconnectStateChanged, this, [this](PaneId pane) {
        if (PaneFrame* f = frameFor(pane)) {
            f->setReconnectScheduler(m_controller.reconnectScheduler(pane));
        }
    });
    connect(&m_controller, &WorkspaceController::paneStatusChanged, this, [this](PaneId pane, PaneStatus) {
        if (PaneFrame* f = frameFor(pane)) f->setShellChoices(m_controller.shellChoices(), m_controller.offersShellChoice(pane));
    });
    connect(&m_controller, &WorkspaceController::tabAppearanceChanged, this, &WorkspaceView::updateAppearance);
    connect(&m_controller, &WorkspaceController::tabMoved, this, [this](TabId tab, int index) {
        const int from = m_tabs->indexOf(pageFor(tab));
        if (from >= 0 && from != index) {
            m_syncing = true;
            m_tabs->tabBar()->moveTab(from, index);
            m_syncing = false;
        }
    });
    connect(&m_controller, &WorkspaceController::activeTabChanged, this, [this](TabId tab) {
        const int i = m_tabs->indexOf(pageFor(tab));
        if (i >= 0 && i != m_tabs->currentIndex()) {
            m_syncing = true;
            m_tabs->setCurrentIndex(i);
            m_syncing = false;
        }
    });
    connect(&m_controller, &WorkspaceController::activePaneChanged, this, [this](TabId tab, PaneId pane) {
        updateActiveFlags(tab);
        if (tab == m_controller.workspace().activeTabId()) {
            if (TerminalView* v = viewFor(pane)) {
                v->setFocus();
            }
        }
    });
}

WorkspaceView::~WorkspaceView() = default;

TabId WorkspaceView::tabAt(int index) const {
    QWidget* page = m_tabs->widget(index);
    for (const auto& [id, p] : m_pages) {
        if (p == page && page != nullptr) {
            return id;
        }
    }
    return kNoId;
}

QWidget* WorkspaceView::pageFor(TabId tab) const {
    const auto it = m_pages.find(tab);
    return it != m_pages.end() ? it->second.data() : nullptr;
}

PaneFrame* WorkspaceView::frameFor(PaneId pane) const {
    const auto it = m_frames.find(pane);
    return it != m_frames.end() ? it->second.data() : nullptr;
}

TerminalView* WorkspaceView::viewFor(PaneId pane) const {
    const ActiveTerminal* t = m_controller.terminal(pane);
    return t != nullptr ? t->view() : nullptr;
}

QSplitter* WorkspaceView::rootSplitter(TabId tab) const {
    QWidget* page = pageFor(tab);
    return page != nullptr ? page->findChild<QSplitter*>(QString(), Qt::FindDirectChildrenOnly) : nullptr;
}

bool WorkspaceView::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_tabs->tabBar() && event->type() == QEvent::MouseButtonDblClick) {
        const auto* me = static_cast<QMouseEvent*>(event);
        const int i = m_tabs->tabBar()->tabAt(me->position().toPoint());
        if (i >= 0) {
            emit tabRenameRequested(tabAt(i));
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void WorkspaceView::onTabAdded(TabId tab) {
    auto* page = new QWidget(m_tabs);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    m_pages[tab] = page;
    const int index = static_cast<int>(m_controller.workspace().tabIndex(tab).value_or(static_cast<std::size_t>(m_tabs->count())));
    m_syncing = true;
    m_tabs->insertTab(index, page, QString());
    m_syncing = false;
    rebuild(tab);
    updateAppearance(tab);
}

void WorkspaceView::onTabRemoved(TabId tab) {
    const auto it = m_pages.find(tab);
    if (it == m_pages.end()) {
        return;
    }
    QPointer<QWidget> page = it->second;
    m_pages.erase(it);
    if (page) {
        m_syncing = true;
        m_tabs->removeTab(m_tabs->indexOf(page));
        m_syncing = false;
        delete page.data();  // its frames are children; their terminals are already gone
    }
    for (auto f = m_frames.begin(); f != m_frames.end();) {
        f = f->second ? std::next(f) : m_frames.erase(f);
    }
}

QWidget* WorkspaceView::build(const LayoutNode& node, TabId tab) {
    if (node.isLeaf()) {
        PaneFrame* frame = frameFor(node.pane);
        if (frame == nullptr) {
            frame = new PaneFrame(node.pane, tab, pageFor(tab));
            m_frames[node.pane] = frame;
        }
        if (const ActiveTerminal* t = m_controller.terminal(node.pane)) {
            frame->setTerminalView(t->view());
        }
        frame->setReconnectScheduler(m_controller.reconnectScheduler(node.pane));
        frame->setLogonRunner(m_controller.logonRunner(node.pane));
        frame->setMacroRunner(m_controller.macroRunner(node.pane));
        frame->setRecording(m_controller.recordingPane() == node.pane);
        frame->setShellChoices(m_controller.shellChoices(), m_controller.offersShellChoice(node.pane));
        connect(frame, &PaneFrame::stopRecordingRequested, this, &WorkspaceView::stopRecordingRequested, Qt::UniqueConnection);
        connect(frame, &PaneFrame::shellChosen, this, &WorkspaceView::onShellChosen, Qt::UniqueConnection);
        if (const ActiveTerminal* t = m_controller.terminal(node.pane)) {
            frame->setAgentForwarding(t->agentForwardingActive(), t->agentRequests());
            frame->setCleartext(t->unencrypted(), t->securityNote());
        }
        return frame;
    }
    auto* splitter = new QSplitter(node.direction == SplitDirection::Horizontal ? Qt::Vertical : Qt::Horizontal);
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(4);
    splitter->addWidget(build(*node.first, tab));
    splitter->addWidget(build(*node.second, tab));
    // Sizes are only proportions; QSplitter keeps them proportional when the window is resized.
    splitter->setSizes({static_cast<int>(node.ratio * 10000), static_cast<int>((1.0 - node.ratio) * 10000)});
    const SplitId id = node.id;
    connect(splitter, &QSplitter::splitterMoved, this, [this, splitter, tab, id] {
        const QList<int> s = splitter->sizes();
        if (s.size() == 2 && s[0] + s[1] > 0) {
            m_controller.setSplitRatio(tab, id, static_cast<double>(s[0]) / static_cast<double>(s[0] + s[1]));
        }
    });
    return splitter;
}

void WorkspaceView::rebuild(TabId tab) {
    const Tab* t = m_controller.workspace().tab(tab);
    QWidget* page = pageFor(tab);
    if (t == nullptr || page == nullptr) {
        return;
    }
    const bool hadFocus = page->isAncestorOf(QApplication::focusWidget());
    const auto order = m_controller.workspace().paneOrder(tab);
    const std::unordered_set<PaneId> keep(order.begin(), order.end());
    for (auto it = m_frames.begin(); it != m_frames.end();) {
        PaneFrame* f = it->second.data();
        if (f == nullptr) {
            it = m_frames.erase(it);
        } else if (f->tabId() == tab && keep.count(it->first) == 0) {
            f->hide();
            f->deleteLater();
            it = m_frames.erase(it);
        } else {
            ++it;
        }
    }

    QWidget* oldRoot = rootSplitter(tab);
    if (oldRoot == nullptr) {  // a single-leaf tab keeps its frame as the direct child
        for (QObject* c : page->children()) {
            if (auto* w = dynamic_cast<PaneFrame*>(c)) {
                oldRoot = w;
            }
        }
    }
    QWidget* newRoot = build(*t->root, tab);
    auto* layout = static_cast<QVBoxLayout*>(page->layout());
    if (newRoot != oldRoot) {
        layout->addWidget(newRoot);  // also takes a kept frame out of the old splitter
        if (oldRoot != nullptr && !newRoot->isAncestorOf(oldRoot)) {
            layout->removeWidget(oldRoot);
            oldRoot->hide();
            oldRoot->setParent(nullptr);
            oldRoot->deleteLater();
        }
    }
    newRoot->show();
    updateActiveFlags(tab);
    if (hadFocus) {
        if (TerminalView* v = viewFor(t->activePane)) {
            v->setFocus();
        }
    }
}

void WorkspaceView::updateActiveFlags(TabId tab) {
    const Tab* t = m_controller.workspace().tab(tab);
    if (t == nullptr) {
        return;
    }
    const bool multi = m_controller.workspace().paneOrder(tab).size() > 1;
    for (const auto& [id, f] : m_frames) {
        if (f && f->tabId() == tab) {
            f->setActive(id == t->activePane, multi);
        }
    }
}

void WorkspaceView::updateAppearance(TabId tab) {
    const int i = m_tabs->indexOf(pageFor(tab));
    if (i < 0) {
        return;
    }
    const Workspace& ws = m_controller.workspace();
    const PaneStatus status = ws.tabStatus(tab);
    const QString title = m_controller.tabTitle(tab);
    // Console programs put the full path of their executable in the title (Phase 12): the tab shows the file name, the
    // tooltip the whole title. An "&" in a title is shown as such, not as a mnemonic.
    m_tabs->setTabText(i, shortTabTitle(title).replace(QLatin1Char('&'), QStringLiteral("&&")));
    m_tabs->setTabIcon(i, iconFor(status));
    m_tabs->setTabToolTip(i, QStringLiteral("%1 \u2014 %2").arg(title, QString::fromLatin1(toString(status))));
}

}  // namespace st::ui

namespace st::ui {
void WorkspaceView::onShellChosen(const QString& spec) {
    auto* frame = qobject_cast<PaneFrame*>(sender());
    if (frame == nullptr) return;
    const PaneId pane = frame->paneId();
    // Deferred: switching the shell replaces the frame's terminal view and rebuilds the layout.
    QMetaObject::invokeMethod(this, [this, pane, spec] { (void)m_controller.switchShell(pane, spec); }, Qt::QueuedConnection);
}
}  // namespace st::ui

#include "ui/WorkspaceView.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QEvent>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QHBoxLayout>
#include <QMimeData>
#include <QLabel>
#include <QPushButton>
#include <QMouseEvent>
#include <QPainter>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <unordered_set>

#include "ui/ActiveTerminal.h"
#include "ui/LogonRunner.h"
#include "ui/MacroRunner.h"
#include "ui/ReconnectScheduler.h"
#include "ui/SendQueue.h"
#include "ui/TabMarks.h"
#include "ui/TabTitle.h"
#include "ui/WorkspaceController.h"
#include "ui/LockWidgets.h"
#include "ui/Scratchpad.h"
#include "ui/WorkspaceDrag.h"
#include "ui/WorkspaceTabBar.h"
#include "ui/terminal/TerminalView.h"

namespace st::ui {

using namespace st::workspace;

// --------------------------------------------------------------- PaneHeader

PaneHeader::PaneHeader(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("paneHeader"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setCursor(Qt::OpenHandCursor);
}

QSize PaneHeader::sizeHint() const { return {80, std::max(18, fontMetrics().height() + 4)}; }

void PaneHeader::setContent(const QString& title, PaneStatus status, const PaneMarks& marks, const QColor& stripe) {
    m_title = title;
    m_status = status;
    m_marks = marks;
    m_stripe = stripe;
    const QString text = QStringLiteral("%1 \u2014 %2").arg(title, marksText(status, marks));
    setAccessibleName(tr("Pane %1").arg(text));
    setToolTip(tr("%1\nDrag to move this pane to another tab or window").arg(text));
    update();
}

void PaneHeader::setActive(bool active) {
    if (m_active == active) return;
    m_active = active;
    update();
}

void PaneHeader::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), palette().color(m_active ? QPalette::Button : QPalette::Window));
    const int side = std::min(16, height());
    const QIcon icon = marksIcon(m_status, m_marks);
    const QSize iconSize = icon.actualSize(QSize(side * kMaxMarkSlots, side));
    icon.paint(&p, QRect(QPoint(4, (height() - side) / 2), iconSize));
    const int left = 4 + iconSize.width() + 4;
    p.setPen(palette().color(QPalette::WindowText));
    QFont f = font();
    f.setBold(m_active);
    p.setFont(f);
    const QRect text(left, 0, width() - left - 4, height());
    p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft, QFontMetrics(f).elidedText(m_title, Qt::ElideRight, text.width()));
    if (m_stripe.isValid()) p.fillRect(QRect(0, height() - 2, width(), 2), m_stripe);
}

void PaneHeader::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        m_pressed = event->position().toPoint();
        emit clicked();
    }
}

void PaneHeader::mouseMoveEvent(QMouseEvent* event) {
    if (!m_pressed || (event->buttons() & Qt::LeftButton) == 0) return;
    if ((event->position().toPoint() - *m_pressed).manhattanLength() < QApplication::startDragDistance()) return;
    m_pressed.reset();
    emit dragRequested();
}

void PaneHeader::contextMenuEvent(QContextMenuEvent* event) { emit menuRequested(event->globalPos()); }

DropSide dropSideFor(const QPoint& pos, const QSize& size) {
    // Distances to the four edges, relative to the size, so a wide and a tall pane behave alike.
    const double x = size.width() > 0 ? static_cast<double>(pos.x()) / size.width() : 0.5;
    const double y = size.height() > 0 ? static_cast<double>(pos.y()) / size.height() : 0.5;
    const double nearest = std::min({x, 1.0 - x, y, 1.0 - y});
    if (nearest == x) return {SplitDirection::Vertical, true};
    if (nearest == 1.0 - x) return {SplitDirection::Vertical, false};
    if (nearest == y) return {SplitDirection::Horizontal, true};
    return {SplitDirection::Horizontal, false};
}

namespace {

// The half of a pane that a dropped pane would get, drawn over the terminal.
class DropMark final : public QWidget {
public:
    explicit DropMark(QWidget* parent) : QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        QColor c = palette().color(QPalette::Highlight);
        p.setPen(QPen(c, 3));
        c.setAlpha(90);
        p.setBrush(c);
        p.drawRect(rect().adjusted(1, 1, -2, -2));
    }
};

}  // namespace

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
    m_sendBar = new QWidget(this);
    m_sendBar->setObjectName(QStringLiteral("sendBar"));
    auto* sendLayout = new QHBoxLayout(m_sendBar);
    sendLayout->setContentsMargins(6, 2, 6, 2);
    m_sendText = new QLabel(m_sendBar);
    m_sendText->setTextFormat(Qt::PlainText);
    m_sendText->setWordWrap(true);
    m_sendCancel = new QPushButton(tr("Cancel"), m_sendBar);
    m_sendCancel->setObjectName(QStringLiteral("sendCancel"));
    sendLayout->addWidget(m_sendText, 1);
    sendLayout->addWidget(m_sendCancel);
    connect(m_sendCancel, &QPushButton::clicked, this, [this] {
        if (!m_sendQueue) return;
        if (m_sendQueue->busy()) m_sendQueue->stop(tr("you cancelled it"));
        else m_sendQueue->dismiss();
    });
    m_sendDelay.setSingleShot(true);
    m_sendDelay.setInterval(200);
    connect(&m_sendDelay, &QTimer::timeout, this, &PaneFrame::refreshSend);
    m_sendBar->hide();
    layout->addWidget(m_sendBar);
    m_captureBar = new QWidget(this);
    m_captureBar->setObjectName(QStringLiteral("captureBar"));
    auto* captureLayout = new QHBoxLayout(m_captureBar);
    captureLayout->setContentsMargins(6, 2, 6, 2);
    m_captureText = new QLabel(m_captureBar);
    m_captureText->setTextFormat(Qt::PlainText);
    m_captureText->setWordWrap(true);
    m_captureStop = new QPushButton(tr("Stop"), m_captureBar);
    m_captureStop->setObjectName(QStringLiteral("captureStop"));
    captureLayout->addWidget(m_captureText, 1);
    captureLayout->addWidget(m_captureStop);
    connect(m_captureStop, &QPushButton::clicked, this, [this] {
        if (!m_captureOf) return;
        if (m_captureOf->capturing()) m_captureOf->stopCapture();
        else m_captureOf->dismissCapture();
    });
    m_captureBar->hide();
    layout->addWidget(m_captureBar);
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
    // Phase 15: shown when the tab has more than one pane.
    m_header = new PaneHeader(this);
    m_header->hide();
    layout->insertWidget(0, m_header);
    m_dropMark = new DropMark(this);
    setAcceptDrops(true);
}

void PaneFrame::showDropMark(const std::optional<DropSide>& side) {
    if (!side) {
        m_dropMark->hide();
        return;
    }
    QRect r = rect();
    if (side->direction == SplitDirection::Vertical) {
        r.setWidth(width() / 2);
        if (!side->before) r.moveRight(width() - 1);
    } else {
        r.setHeight(height() / 2);
        if (!side->before) r.moveBottom(height() - 1);
    }
    m_dropMark->setGeometry(r);
    m_dropMark->show();
    m_dropMark->raise();
}

void PaneFrame::dragEnterEvent(QDragEnterEvent* event) {
    const auto item = WorkspaceDrag::itemOf(event->mimeData());
    if (!item || item->kind != DragItem::Kind::Pane || item->id == m_pane) {
        event->ignore();  // a tab is taken by the window (WorkspaceView)
        return;
    }
    event->acceptProposedAction();
    showDropMark(dropSideFor(event->position().toPoint(), size()));
}

void PaneFrame::dragMoveEvent(QDragMoveEvent* event) {
    const auto item = WorkspaceDrag::itemOf(event->mimeData());
    if (!item || item->kind != DragItem::Kind::Pane || item->id == m_pane) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    showDropMark(dropSideFor(event->position().toPoint(), size()));
}

void PaneFrame::dragLeaveEvent(QDragLeaveEvent* event) {
    showDropMark(std::nullopt);
    QFrame::dragLeaveEvent(event);
}

void PaneFrame::dropEvent(QDropEvent* event) {
    showDropMark(std::nullopt);
    const auto item = WorkspaceDrag::itemOf(event->mimeData());
    if (!item || item->kind != DragItem::Kind::Pane || item->id == m_pane) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    emit paneDropped(item->id, dropSideFor(event->position().toPoint(), size()));
}

void PaneFrame::releaseTerminalView() {
    if (m_view && m_view->parentWidget() == this) {  // else another frame has taken it over already
        m_view->hide();
        m_view->setParent(nullptr);
    }
    m_view = nullptr;
    if (m_pad && m_pad->parentWidget() == this) {
        m_pad->hide();
        m_pad->setParent(nullptr);
    }
    m_pad = nullptr;
}

void PaneFrame::setPadWidget(QWidget* pad) {
    if (m_pad == pad) return;
    m_pad = pad;
    if (pad != nullptr) {
        layout()->addWidget(pad);
        pad->show();
    }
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

void PaneFrame::setSendQueue(SendQueue* queue) {
    if (m_sendQueue != queue) {
        disconnect(m_sendConnection);
        m_sendQueue = queue;
        if (queue != nullptr) m_sendConnection = connect(queue, &SendQueue::changed, this, &PaneFrame::refreshSend);
    }
    refreshSend();
}

void PaneFrame::setCapture(ActiveTerminal* terminal) {
    if (m_captureOf != terminal) {
        if (m_captureOf) disconnect(m_captureOf, &ActiveTerminal::captureChanged, this, &PaneFrame::refreshCapture);
        m_captureOf = terminal;
        if (terminal != nullptr) connect(terminal, &ActiveTerminal::captureChanged, this, &PaneFrame::refreshCapture);
    }
    refreshCapture();
}

void PaneFrame::refreshCapture() {
    const QString text = m_captureOf ? m_captureOf->captureText() : QString();
    m_captureBar->setVisible(!text.isEmpty());
    if (text.isEmpty()) return;
    m_captureText->setText(text);
    m_captureStop->setText(m_captureOf->capturing() ? tr("Stop") : tr("Close"));
}

void PaneFrame::refreshSend() {
    const QString text = m_sendQueue ? m_sendQueue->statusText() : QString();
    if (text.isEmpty()) {
        m_sendDelay.stop();
        m_sendBar->hide();
        return;
    }
    if (m_sendQueue->busy() && m_sendBar->isHidden() && sender() != &m_sendDelay) {
        if (!m_sendDelay.isActive()) m_sendDelay.start();
        return;
    }
    m_sendText->setText(text);
    m_sendCancel->setText(m_sendQueue->busy() ? tr("Cancel") : tr("Close"));
    m_sendBar->show();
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
    m_header->setVisible(showBorder);  // only where a tab has several panes
    m_header->setActive(active);
}

void PaneFrame::setLock(WorkspaceController& controller, bool locked, bool panel, bool hidden, const QString& name) {
    for (QWidget* bar : {static_cast<QWidget*>(m_reconnectBar), m_logonBar, m_macroBar, m_sendBar, m_captureBar, m_recordBar, m_shellBar}) bar->setEnabled(!locked);
    if (m_lockPanel != nullptr && (!panel || hidden != m_lockHidden)) {
        m_lockPanel->hide();
        m_lockPanel->deleteLater();
        m_lockPanel = nullptr;
    }
    m_lockHidden = panel && hidden;
    // The terminal goes before the panel comes: sharing the space with it, even for a moment, would be a new terminal size,
    // which the server is told.
    const bool hadFocus = (m_view && m_view->hasFocus()) || (m_pad && m_pad->isAncestorOf(QApplication::focusWidget()));
    if (m_lockHidden) {
        if (m_view) m_view->hide();
        if (m_pad) m_pad->hide();
    }
    if (panel && m_lockPanel == nullptr) {
        m_lockPanel = new LockPanel(controller, LockScope::Pane, m_pane, !hidden, this);
        auto* box = static_cast<QVBoxLayout*>(layout());
        if (hidden) box->addWidget(m_lockPanel, 1);
        else box->insertWidget(1, m_lockPanel);  // below the header
        m_lockPanel->show();
    }
    if (m_lockPanel != nullptr) m_lockPanel->setText(hidden ? tr("%1 is locked.\nLocking does not end the connection.").arg(name) : tr("Locked"));
    if (!m_lockHidden) {
        if (m_view) m_view->show();
        if (m_pad) m_pad->show();
    } else if (hadFocus) {
        m_lockPanel->setFocus();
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

// ----------------------------------------------------------- WorkspaceView

WorkspaceView::WorkspaceView(WorkspaceController& controller, QWidget* parent, WindowId window)
    : QWidget(parent), m_controller(controller), m_window(window != kNoId ? window : controller.workspace().activeWindowId()) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* tabs = new WorkspaceTabs(this);
    m_tabs = tabs;
    m_bar = new WorkspaceTabBar(m_controller, [this](int i) { return tabAt(i); }, [this] { return m_window; }, m_tabs);
    tabs->installBar(m_bar);
    setAcceptDrops(true);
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
        updateHeader(pane);
    });
    connect(&m_controller, &WorkspaceController::paneMarksChanged, this, &WorkspaceView::updateHeader);
    connect(&m_controller, &WorkspaceController::locksChanged, this, [this] {
        for (const auto& [pane, frame] : m_frames) {
            updateLock(pane);
            updateHeader(pane);
        }
    });
    connect(&m_controller, &WorkspaceController::tabWindowChanged, this, [this](TabId tab, WindowId from, WindowId to) {
        if (from == m_window) removePage(tab);  // lets go of the terminals: they live on in the other window
        if (to == m_window) onTabAdded(tab);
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
        if (!shows(tab)) return;
        updateActiveFlags(tab);
        if (tab == m_controller.workspace().activeTabId(m_window)) {
            if (TerminalView* v = viewFor(pane)) {
                v->setFocus();
            }
        }
    });
}

WorkspaceView::~WorkspaceView() {
    // The terminals belong to the controller: none may be deleted with the widgets of this window.
    for (const auto& [pane, frame] : m_frames) {
        if (frame) frame->releaseTerminalView();
    }
}

bool WorkspaceView::shows(TabId tab) const {
    const Tab* t = m_controller.workspace().tab(tab);
    return t != nullptr && t->window == m_window;
}

void WorkspaceView::dragEnterEvent(QDragEnterEvent* event) {
    const auto item = WorkspaceDrag::itemOf(event->mimeData());
    const Tab* t = item && item->kind == DragItem::Kind::Tab ? m_controller.workspace().tab(item->id) : nullptr;
    if (t != nullptr && t->window != m_window) event->acceptProposedAction();
    else event->ignore();
}

void WorkspaceView::dropEvent(QDropEvent* event) {
    const auto item = WorkspaceDrag::itemOf(event->mimeData());
    if (!item || item->kind != DragItem::Kind::Tab || shows(item->id)) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    WorkspaceController* c = &m_controller;
    WorkspaceDrag::onDrop([c, id = item->id, window = m_window] { c->moveTabToWindow(id, window); });
}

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
    if (!shows(tab) || pageFor(tab) != nullptr) return;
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

void WorkspaceView::onTabRemoved(TabId tab) { removePage(tab); }

void WorkspaceView::removePage(TabId tab) {
    const auto it = m_pages.find(tab);
    if (it == m_pages.end()) {
        return;
    }
    QPointer<QWidget> page = it->second;
    m_pages.erase(it);
    // A terminal that still exists moved to another tab or window: it must not be deleted with the page.
    for (const auto& [pane, frame] : m_frames) {
        if (frame && frame->tabId() == tab) frame->releaseTerminalView();
    }
    if (page) {
        m_syncing = true;
        m_tabs->removeTab(m_tabs->indexOf(page));
        m_syncing = false;
        delete page.data();  // with its frames
    }
    for (auto f = m_frames.begin(); f != m_frames.end();) {
        f = f->second ? std::next(f) : m_frames.erase(f);
    }
}

QWidget* WorkspaceView::build(const LayoutNode& node, TabId tab) {
    if (node.isLeaf()) {
        PaneFrame* frame = frameFor(node.pane);
        if (frame != nullptr && frame->tabId() != tab) {  // the pane came from another tab of this window
            frame->releaseTerminalView();
            frame->hide();
            frame->deleteLater();
            frame = nullptr;
        }
        if (frame == nullptr) {
            frame = new PaneFrame(node.pane, tab, pageFor(tab));
            m_frames[node.pane] = frame;
        }
        if (const ActiveTerminal* t = m_controller.terminal(node.pane)) {
            frame->setTerminalView(t->view());
        }
        if (Scratchpad* pad = m_controller.scratchpad(node.pane)) frame->setPadWidget(pad);
        frame->setReconnectScheduler(m_controller.reconnectScheduler(node.pane));
        frame->setLogonRunner(m_controller.logonRunner(node.pane));
        frame->setMacroRunner(m_controller.macroRunner(node.pane));
        if (ActiveTerminal* t = m_controller.terminal(node.pane)) {
            frame->setSendQueue(t->sendQueue());
            frame->setCapture(t);
        }
        frame->setRecording(m_controller.recordingPane() == node.pane);
        frame->setShellChoices(m_controller.shellChoices(), m_controller.offersShellChoice(node.pane));
        connect(frame, &PaneFrame::stopRecordingRequested, this, &WorkspaceView::stopRecordingRequested, Qt::UniqueConnection);
        connect(frame, &PaneFrame::shellChosen, this, &WorkspaceView::onShellChosen, Qt::UniqueConnection);
        if (!frame->property("stWired").toBool()) {
            frame->setProperty("stWired", true);
            const PaneId pane = node.pane;
            connect(frame->header(), &PaneHeader::clicked, this, [this, pane] {
                m_controller.focusPane(pane);
                if (TerminalView* v = viewFor(pane)) v->setFocus();
            });
            connect(frame->header(), &PaneHeader::menuRequested, this, [this, pane](const QPoint& at) { emit paneContextMenuRequested(pane, at); });
            connect(frame->header(), &PaneHeader::dragRequested, this, [this, pane] {
                if (PaneFrame* f = frameFor(pane)) WorkspaceDrag::run(this, m_controller, {DragItem::Kind::Pane, pane}, f->header()->title());
            });
            connect(frame, &PaneFrame::paneDropped, this, [this, pane](PaneId dropped, DropSide side) {
                WorkspaceController* c = &m_controller;
                WorkspaceDrag::onDrop([c, dropped, pane, side] { c->movePaneNextTo(dropped, pane, side.direction, side.before); });
            });
        }
        if (const ActiveTerminal* t = m_controller.terminal(node.pane)) {
            frame->setAgentForwarding(t->agentForwardingActive(), t->agentRequests());
            frame->setCleartext(t->unencrypted(), t->securityNote());
        }
        updateLock(node.pane);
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
            f->releaseTerminalView();  // closed panes have none any more; a moved one is shown elsewhere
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
    for (PaneId pane : order) updateHeader(pane);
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

void WorkspaceView::updateHeader(PaneId pane) {
    PaneFrame* f = frameFor(pane);
    const Pane* p = m_controller.workspace().pane(pane);
    if (f == nullptr || p == nullptr) return;
    const QString title = m_controller.isOutputHidden(pane) ? m_controller.paneName(pane)  // the title comes from the program
                          : p->title.empty()               ? tr("Terminal")
                                                           : shortTabTitle(QString::fromStdString(p->title));
    f->header()->setContent(title, p->status, m_controller.marks(pane), tabColorValue(m_controller.paneColor(pane)));
}

void WorkspaceView::updateLock(PaneId pane) {
    PaneFrame* f = frameFor(pane);
    if (f == nullptr) return;
    const LockScope scope = m_controller.lockScope(pane);
    // Under a lock of the window, the window shows how to unlock it.
    f->setLock(m_controller, scope != LockScope::None, scope == LockScope::Pane, m_controller.isOutputHidden(pane), m_controller.paneName(pane));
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
    const PaneMarks marks = m_controller.tabMarks(tab);
    const auto color = m_controller.paneColor(ws.tab(tab)->activePane);
    m_bar->setMarks(i, status, marks);
    m_bar->setTabColor(i, tabColorValue(color));
    const QString state = marksText(status, marks, color);
    m_tabs->setTabToolTip(i, QStringLiteral("%1 \u2014 %2").arg(title, state));
    m_bar->setAccessibleTabName(i, QStringLiteral("%1, %2").arg(title, state));
    for (PaneId pane : ws.paneOrder(tab)) updateHeader(pane);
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

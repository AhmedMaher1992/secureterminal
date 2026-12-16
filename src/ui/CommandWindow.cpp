#include "ui/CommandWindow.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextBlock>
#include <QToolButton>
#include <QVBoxLayout>

#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/CommandHistory.h"
#include "ui/WorkspaceController.h"
#include "ui/terminal/KeyMapper.h"

namespace st::ui {

using st::workspace::PaneId;

namespace {
constexpr qint64 kEscapeTwiceMs = 600;
}

CommandWindow::CommandWindow(WorkspaceController& controller, CommandHistory& history, st::workspace::WindowId window, QWidget* parent)
    : QWidget(parent), m_controller(controller), m_history(history), m_window(window) {
    m_editor = new QPlainTextEdit(this);
    m_editor->setObjectName(QStringLiteral("commandEditor"));
    m_editor->setAccessibleName(tr("Text to send"));
    m_editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_editor->setPlaceholderText(tr("Write one or more lines. Ctrl+Enter sends, Ctrl+Up and Ctrl+Down show what was sent before."));
    m_editor->setTabChangesFocus(false);
    m_what = new QComboBox(this);
    m_what->setAccessibleName(tr("What to send"));
    m_what->addItem(tr("Everything"), static_cast<int>(What::Everything));
    m_what->addItem(tr("Selection"), static_cast<int>(What::Selection));
    m_what->addItem(tr("Current line"), static_cast<int>(What::Line));
    m_to = new QComboBox(this);
    m_to->setAccessibleName(tr("Where to send it"));
    m_to->addItem(tr("to the active session"), static_cast<int>(To::Active));
    m_to->addItem(tr("to the sessions selected in Active Sessions"), static_cast<int>(To::Selected));
    m_to->addItem(tr("to the visible sessions"), static_cast<int>(To::Visible));
    m_to->addItem(tr("to all sessions"), static_cast<int>(To::All));
    m_to->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_to->setMinimumContentsLength(16);
    m_enter = new QCheckBox(tr("Enter at the end"), this);
    m_enter->setChecked(true);
    m_send = new QPushButton(tr("Send"), this);
    m_historyButton = new QToolButton(this);
    m_historyButton->setText(tr("History"));
    m_historyButton->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(m_historyButton);
    m_historyButton->setMenu(menu);
    connect(menu, &QMenu::aboutToShow, this, &CommandWindow::fillHistoryMenu);
    m_immediate = new QPushButton(tr("Send Keys Immediately"), this);
    m_immediate->setCheckable(true);
    m_state = new QLabel(this);
    m_state->setObjectName(QStringLiteral("immediateState"));
    m_state->setWordWrap(true);
    m_state->setAutoFillBackground(true);
    m_state->setContentsMargins(6, 4, 6, 4);
    {
        QPalette p = m_state->palette();  // the colours of the broadcast banner
        p.setColor(QPalette::Window, QColor(0xb3, 0x26, 0x1e));
        p.setColor(QPalette::WindowText, Qt::white);
        m_state->setPalette(p);
        QFont bold = m_state->font();
        bold.setBold(true);
        m_state->setFont(bold);
    }
    m_state->hide();
    auto* row = new QHBoxLayout;
    row->addWidget(m_what);
    row->addWidget(m_to, 1);
    row->addWidget(m_enter);
    row->addWidget(m_send);
    row->addWidget(m_historyButton);
    row->addWidget(m_immediate);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->addWidget(m_state);
    layout->addWidget(m_editor, 1);
    layout->addLayout(row);
    m_editor->installEventFilter(this);

    connect(m_send, &QPushButton::clicked, this, &CommandWindow::send);
    connect(m_immediate, &QPushButton::clicked, this, &CommandWindow::setImmediate);
    connect(m_to, &QComboBox::currentIndexChanged, this, &CommandWindow::refresh);
    connect(m_what, &QComboBox::currentIndexChanged, this, &CommandWindow::refresh);
    connect(m_editor, &QPlainTextEdit::textChanged, this, &CommandWindow::refresh);
    connect(m_editor, &QPlainTextEdit::selectionChanged, this, &CommandWindow::refresh);
    for (const auto signal : {&WorkspaceController::activePaneChanged, &WorkspaceController::activePaneChanged}) connect(&m_controller, signal, this, &CommandWindow::refresh);
    connect(&m_controller, &WorkspaceController::paneStatusChanged, this, &CommandWindow::refresh);
    connect(&m_controller, &WorkspaceController::activeTabChanged, this, &CommandWindow::refresh);
    connect(&m_controller, &WorkspaceController::tabRemoved, this, &CommandWindow::refresh);
    connect(&m_controller, &WorkspaceController::locksChanged, this, [this] {
        // A lock anywhere ends it: what was a target a moment ago may not be one any more.
        if (m_keys && m_controller.hasLocks()) {
            setImmediate(false);
            emit message(tr("Keys are no longer sent immediately: something was locked."));
        }
        refresh();
    });
    refresh();
}

void CommandWindow::setWhat(What what) { m_what->setCurrentIndex(m_what->findData(static_cast<int>(what))); }
void CommandWindow::setTo(To to) { m_to->setCurrentIndex(m_to->findData(static_cast<int>(to))); }

std::vector<PaneId> CommandWindow::targets() const {
    std::vector<PaneId> wanted;
    switch (static_cast<To>(m_to->currentData().toInt())) {
        case To::Active: wanted = {m_controller.workspace().activePane(m_window)}; break;
        case To::Selected: wanted = selectedPanes ? selectedPanes() : std::vector<PaneId>(); break;
        case To::Visible: wanted = m_controller.visiblePanes(); break;
        case To::All:
            for (const auto& [id, title] : m_controller.livePanes()) wanted.push_back(id);
            break;
    }
    std::erase_if(wanted, [this](PaneId p) { return !m_controller.canSendTo(p); });
    return wanted;
}

QString CommandWindow::textToSend() const {
    const QTextCursor cursor = m_editor->textCursor();
    switch (static_cast<What>(m_what->currentData().toInt())) {
        case What::Everything: return m_editor->toPlainText();
        case What::Selection: return cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
        case What::Line: return cursor.block().text();
    }
    return {};
}

void CommandWindow::refresh() {
    if (!isVisibleTo(window())) return;
    const auto n = static_cast<int>(targets().size());
    const bool several = n > 1 || static_cast<To>(m_to->currentData().toInt()) != To::Active;
    m_send->setText(several ? tr("Send to %n Session(s)", nullptr, n) : tr("Send"));
    m_send->setEnabled(n > 0 && !m_keys && !textToSend().isEmpty());
    m_immediate->setEnabled(m_keys || n > 0);
    for (QWidget* w : {static_cast<QWidget*>(m_what), static_cast<QWidget*>(m_to), static_cast<QWidget*>(m_enter), static_cast<QWidget*>(m_historyButton)}) w->setEnabled(!m_keys);
    if (m_keys && n == 0) setImmediate(false);
    if (m_keys) {
        m_state->setText(tr("Every key goes to %n session(s) as you press it, commands included. End it with this button, or press Esc twice.", nullptr, n));
    }
}

void CommandWindow::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    refresh();
}

void CommandWindow::send() {
    QString text = textToSend();
    const auto panes = targets();
    if (text.isEmpty() || panes.empty() || m_keys) return;
    if (panes.size() > 1 && confirmSeveral && !confirmSeveral(static_cast<int>(panes.size()))) return;
    const QString entry = text;
    if (m_enter->isChecked() && !text.endsWith(QLatin1Char('\n'))) text += QLatin1Char('\n');
    const auto report = m_controller.sendText(text, tr("the command window's text"), panes);
    // Anything sent while a target asked for a password could be one: it never enters the history.
    if (report.sent > 0 && !report.atSecretPrompt) m_history.add(entry);
    m_at = -1;
    m_draft.clear();
    if (static_cast<What>(m_what->currentData().toInt()) == What::Everything) m_editor->selectAll();  // the next text replaces it
    if (!report.refused.isEmpty()) emit message(tr("Not sent to: %1").arg(report.refused.join(QStringLiteral("; "))));
    else if (report.sent > 1) emit message(tr("Sent to %n session(s).", nullptr, report.sent));
    m_editor->setFocus();
}

void CommandWindow::setImmediate(bool on) {
    if (on == m_keys) {
        m_immediate->setChecked(m_keys);
        return;
    }
    if (on) {
        const auto panes = targets();
        if (panes.empty() || (panes.size() > 1 && confirmSeveral && !confirmSeveral(static_cast<int>(panes.size())))) {
            m_immediate->setChecked(false);
            return;
        }
    }
    m_keys = on;
    m_escapeAt = 0;
    m_immediate->setChecked(on);
    m_immediate->setText(on ? tr("Stop Sending Keys") : tr("Send Keys Immediately"));
    m_state->setVisible(on);
    m_editor->setReadOnly(on);
    m_editor->setAttribute(Qt::WA_InputMethodEnabled, true);
    QPalette p = on ? m_state->palette() : QPalette();
    if (on) p.setColor(QPalette::Base, QColor(0xb3, 0x26, 0x1e).lighter(palette().color(QPalette::Base).lightness() > 127 ? 190 : 60));
    m_editor->setPalette(p);
    if (on) m_editor->setFocus();
    refresh();
}

void CommandWindow::sendKeys(const QByteArray& bytes) {
    if (!bytes.isEmpty()) m_controller.routeKeysTo(m_controller.workspace().activePane(m_window), targets(), bytes);
}

bool CommandWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched != m_editor) return QWidget::eventFilter(watched, event);
    if (!m_keys) {
        if (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride) {
            const auto* key = static_cast<QKeyEvent*>(event);
            const bool ctrl = key->modifiers() == Qt::ControlModifier || key->modifiers() == (Qt::ControlModifier | Qt::KeypadModifier);
            const bool sends = ctrl && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter);
            const bool browses = ctrl && (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down);
            if (sends || browses) {
                event->accept();
                if (event->type() == QEvent::KeyPress) {
                    if (sends) send();
                    else browseHistory(key->key() == Qt::Key_Up ? 1 : -1);
                }
                return true;
            }
        }
        return QWidget::eventFilter(watched, event);
    }
    switch (event->type()) {
        case QEvent::ShortcutOverride: event->accept(); return true;  // the keys belong to the sessions now
        case QEvent::KeyPress: {
            const auto* key = static_cast<QKeyEvent*>(event);
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (key->key() == Qt::Key_Escape) {
                if (now - m_escapeAt < kEscapeTwiceMs) {
                    setImmediate(false);
                    return true;
                }
                m_escapeAt = now;
            } else {
                m_escapeAt = 0;
            }
            const auto panes = targets();
            const ActiveTerminal* t = panes.empty() ? nullptr : m_controller.terminal(panes.front());
            if (t != nullptr) {
                const std::string bytes = encodeQtKey(*key, t->session()->terminal().inputModes());
                sendKeys(QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size())));
            }
            return true;
        }
        case QEvent::InputMethod: sendKeys(static_cast<QInputMethodEvent*>(event)->commitString().toUtf8()); return true;
        case QEvent::FocusOut:
            if (static_cast<QFocusEvent*>(event)->reason() != Qt::PopupFocusReason) setImmediate(false);  // never left on by mistake
            break;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::ContextMenu:
        case QEvent::Drop: return true;
        default: break;
    }
    return QWidget::eventFilter(watched, event);
}

void CommandWindow::browseHistory(int step) {
    const QStringList& all = m_history.entries();
    if (all.isEmpty()) return;
    if (m_at < 0) m_draft = m_editor->toPlainText();
    const int next = std::clamp(m_at + step, -1, static_cast<int>(all.size()) - 1);
    if (next == m_at) return;
    m_at = next;
    m_editor->selectAll();
    m_editor->insertPlainText(m_at < 0 ? m_draft : all[all.size() - 1 - m_at]);
}

void CommandWindow::fillHistoryMenu() {
    QMenu* menu = m_historyButton->menu();
    menu->clear();
    const QStringList& all = m_history.entries();
    for (qsizetype i = all.size() - 1; i >= 0 && i >= all.size() - 20; --i) {
        const QString text = all[i];
        menu->addAction(text.simplified().left(60).replace(QLatin1Char('&'), QStringLiteral("&&")), this, [this, text] {
            m_editor->selectAll();
            m_editor->insertPlainText(text);
            m_editor->setFocus();
        });
    }
    if (!all.isEmpty()) menu->addSeparator();
    menu->addAction(tr("Clear History"), this, [this] { m_history.clear(); })->setEnabled(!all.isEmpty());
    auto* keep = menu->addAction(tr("Keep the History After Exit"));
    keep->setCheckable(true);
    keep->setChecked(m_history.stored());
    connect(keep, &QAction::triggered, this, &CommandWindow::storeHistoryRequested);
}

}  // namespace st::ui

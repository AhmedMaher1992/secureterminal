#include "ui/ButtonBar.h"

#include <QAction>
#include <QMenu>
#include <QMessageBox>
#include <QTimer>
#include <QToolButton>
#include <algorithm>

#include "sessions/SessionManager.h"
#include "ui/MacroDialogs.h"
#include "ui/WorkspaceController.h"

namespace st::ui {

using st::sessions::ButtonAction;
using st::sessions::MacroButton;
using st::workspace::PaneId;

ButtonBar::ButtonBar(st::sessions::SessionManager* manager, WorkspaceController& controller, QWidget* parent)
    : QToolBar(tr("Button Bar"), parent), m_manager(manager), m_controller(controller) {
    setObjectName(QStringLiteral("buttonBar"));
    setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_addAction = new QAction(tr("+"), this);
    m_addAction->setToolTip(tr("New button or manage macros"));
    auto* addMenu = new QMenu(this);
    addMenu->addAction(tr("New Button..."), this, [this] { emit newButtonRequested(); });
    addMenu->addAction(tr("Manage Macros and Buttons..."), this, [this] { emit manageRequested(); });
    m_addAction->setMenu(addMenu);
    if (m_manager != nullptr) {
        m_observer = m_manager->addObserver([this](const st::sessions::Change& c) {
            using K = st::sessions::Change::Kind;
            if ((c.kind != K::Buttons && c.kind != K::Macros && c.kind != K::Sessions) || m_reloadPending) return;
            m_reloadPending = true;
            QTimer::singleShot(0, this, [this] {
                m_reloadPending = false;
                reload();
            });
        });
    }
    // Per-session buttons follow the active pane.
    connect(&m_controller, &WorkspaceController::activePaneChanged, this, [this] { rebuild(); });
    connect(&m_controller, &WorkspaceController::layoutChanged, this, [this] { rebuild(); });
    reload();
}

ButtonBar::~ButtonBar() {
    if (m_manager != nullptr) m_manager->removeObserver(m_observer);
}

PaneId ButtonBar::activePane() const { return m_controller.workspace().activePane(m_window); }

void ButtonBar::setWindow(st::workspace::WindowId window) {
    m_window = window;
    rebuild();
}

void ButtonBar::reload() {
    m_buttons.clear();
    m_macroList.clear();
    if (m_manager != nullptr) {
        if (auto b = m_manager->listButtons(); b.ok()) m_buttons = b.value();
        if (auto m = m_manager->listMacros(); m.ok()) m_macroList = m.value();
    }
    rebuild();
}

std::optional<std::string> ButtonBar::activeSessionId() const {
    const st::workspace::Pane* p = m_controller.workspace().pane(activePane());
    if (p == nullptr || p->kind != st::workspace::PaneKind::Saved) return std::nullopt;
    return p->savedSessionId;
}

void ButtonBar::rebuild() {
    for (QAction* a : actions()) {
        if (a->isSeparator()) a->deleteLater();  // separators belong to the bar; buttons and "+" are kept or deleted below
    }
    clear();
    qDeleteAll(m_buttonActions);
    m_buttonActions.clear();
    qDeleteAll(m_macroActions);
    m_macroActions.clear();
    m_visible.clear();
    const auto session = activeSessionId();
    for (const auto& b : m_buttons) {
        if (!b.sessionId || (session && *b.sessionId == *session)) m_visible.push_back(b);
    }
    // Global buttons first, then this session's.
    std::stable_partition(m_visible.begin(), m_visible.end(), [](const MacroButton& b) { return !b.sessionId; });
    bool separated = false;
    for (const auto& b : m_visible) {
        if (b.sessionId && !separated) {
            addSeparator();
            separated = true;
        }
        auto* a = new QAction(QString::fromStdString(b.label), this);
        if (b.action == ButtonAction::RunMacro) {
            const auto it = std::find_if(m_macroList.begin(), m_macroList.end(), [&](const auto& m) { return b.macroId && m.id == *b.macroId; });
            a->setToolTip(tr("Runs the macro \"%1\" in the active pane").arg(it != m_macroList.end() ? QString::fromStdString(it->name) : QString()));
        } else {
            a->setToolTip(tr("Sends \"%1\"%2 to the active pane").arg(QString::fromStdString(b.sendText), b.appendEnter ? tr(" and Enter") : QString()));
        }
        a->setData(QString::fromStdString(b.id));
        connect(a, &QAction::triggered, this, [this, b] { trigger(b); });
        addAction(a);
        m_buttonActions.push_back(a);
        auto* command = new QAction(tr("Button: %1").arg(QString::fromStdString(b.label)), this);
        connect(command, &QAction::triggered, this, [this, b] { trigger(b); });
        m_macroActions.push_back(command);
        if (auto* tool = qobject_cast<QToolButton*>(widgetForAction(a))) {
            tool->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(tool, &QWidget::customContextMenuRequested, this, [this, b, tool](const QPoint& pos) {
                QMenu menu;
                menu.addAction(tr("Run on Several Panes..."), this, [this, b] { triggerOnSeveral(b); });
                menu.addAction(tr("Edit..."), this, [this, b] { emit editRequested(b); });
                menu.addAction(tr("Delete"), this, [this, b] {
                    if (m_manager != nullptr) (void)m_manager->deleteButton(b.id);
                });
                menu.exec(tool->mapToGlobal(pos));
            });
        }
    }
    // With no buttons, "+" alone said nothing on a first start (Phase 12): it says what it adds.
    m_addAction->setText(m_visible.empty() ? tr("+ Add Button") : tr("+"));
    if (!m_visible.empty()) addSeparator();
    addAction(m_addAction);
    for (const auto& m : m_macroList) {
        auto* run = new QAction(tr("Macro: Run \"%1\"").arg(QString::fromStdString(m.name)), this);
        const std::string id = m.id;
        connect(run, &QAction::triggered, this, [this, id] { runMacro(id, false); });
        auto* several = new QAction(tr("Macro: Run \"%1\" on Several Panes...").arg(QString::fromStdString(m.name)), this);
        connect(several, &QAction::triggered, this, [this, id] { runMacro(id, true); });
        m_macroActions.push_back(run);
        m_macroActions.push_back(several);
    }
}

QList<QAction*> ButtonBar::paletteActions() const { return m_macroActions; }

std::optional<std::vector<PaneId>> ButtonBar::chooseTargets(const QString& what) {
    if (m_chooser) return m_chooser(what);
    TargetDialog dialog(what, m_controller.livePanes(), activePane(), window());
    if (dialog.exec() != QDialog::Accepted) return std::nullopt;
    return dialog.chosen();
}

void ButtonBar::trigger(const MacroButton& button) { act(button, {activePane()}); }

void ButtonBar::triggerOnSeveral(const MacroButton& button) {
    const QString what = button.action == ButtonAction::RunMacro ? tr("the button \"%1\" (a macro)").arg(QString::fromStdString(button.label))
                                                                 : tr("the text of \"%1\"").arg(QString::fromStdString(button.label));
    const auto targets = chooseTargets(what);
    if (!targets || targets->empty()) return;
    act(button, *targets);
}

void ButtonBar::runMacro(const st::sessions::Id& macroId, bool severalPanes) {
    const auto it = std::find_if(m_macroList.begin(), m_macroList.end(), [&](const auto& m) { return m.id == macroId; });
    if (it == m_macroList.end()) return;
    std::vector<PaneId> targets{activePane()};
    if (severalPanes) {
        const auto chosen = chooseTargets(tr("the macro \"%1\"").arg(QString::fromStdString(it->name)));
        if (!chosen || chosen->empty()) return;
        targets = *chosen;
    }
    QStringList refused;
    const int n = m_controller.runMacro(*it, targets, &refused);
    if (!refused.isEmpty()) emit message(tr("Macro not started: %1").arg(refused.join(QStringLiteral("; "))));
    else if (n > 1) emit message(tr("Macro \"%1\" started in %2 panes.").arg(QString::fromStdString(it->name)).arg(n));
}

void ButtonBar::act(const MacroButton& button, const std::vector<PaneId>& targets) {
    QStringList refused;
    if (button.action == ButtonAction::RunMacro) {
        const auto it = std::find_if(m_macroList.begin(), m_macroList.end(), [&](const auto& m) { return button.macroId && m.id == *button.macroId; });
        if (it == m_macroList.end()) {
            emit message(tr("The macro of \"%1\" no longer exists.").arg(QString::fromStdString(button.label)));
            return;
        }
        m_controller.runMacro(*it, targets, &refused);
    } else {
        m_controller.sendButtonText(QString::fromStdString(button.sendText), button.appendEnter, targets, &refused);
    }
    if (!refused.isEmpty()) emit message(tr("\"%1\" not sent: %2").arg(QString::fromStdString(button.label), refused.join(QStringLiteral("; "))));
}

}  // namespace st::ui

#pragma once

#include <QList>
#include <QToolBar>
#include <functional>
#include <optional>
#include <vector>

#include "sessions/Model.h"
#include "workspace/WorkspaceModel.h"

class QAction;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

class WorkspaceController;

/// The button bar (Phase 10): global buttons, then the buttons of the active pane's saved session. A click acts on the
/// active pane only. "Run on Several Panes..." (context menu, and for macros the command palette) first asks for the
/// panes explicitly, with the broadcast warning. Buttons and macros are also commands of the command palette.
class ButtonBar : public QToolBar {
    Q_OBJECT
public:
    ButtonBar(st::sessions::SessionManager* manager, WorkspaceController& controller, QWidget* parent = nullptr);
    ~ButtonBar() override;
    /// The window whose active pane the buttons act on (default: the active window).
    void setWindow(st::workspace::WindowId window);
    /// The folder of commands this bar shows; empty: none (it still runs commands for the Command Manager).
    void setFolder(const st::sessions::Id& folder);
    [[nodiscard]] const st::sessions::Id& folder() const noexcept { return m_folder; }
    /// Not limited to a session, or to the one of the active pane.
    [[nodiscard]] bool applies(const st::sessions::MacroButton& command) const;
    /// Panes that are checked when the list of targets opens.
    [[nodiscard]] std::vector<st::workspace::PaneId> panesFor(st::sessions::CommandTarget target) const;

    /// Re-reads buttons and macros (also done on every change the session manager reports).
    void reload();
    /// "Button: <label>" for every visible button and "Macro: Run <name>" / "Macro: Run <name> on Several Panes..." for
    /// every macro, for the command palette.
    [[nodiscard]] QList<QAction*> paletteActions(bool macros = true) const;
    /// The visible buttons' actions, in order (tests).
    [[nodiscard]] QList<QAction*> buttonActions() const { return m_buttonActions; }
    [[nodiscard]] const std::vector<st::sessions::MacroButton>& visibleButtons() const noexcept { return m_visible; }

    /// The explicit choice of panes (default: TargetDialog). Receives what is sent ("the macro \"x\"") and returns
    /// the chosen panes, or nullopt when the user cancelled.
    using TargetChooser = std::function<std::optional<std::vector<st::workspace::PaneId>>(const QString& what)>;
    void setTargetChooser(TargetChooser chooser) { m_chooser = std::move(chooser); }

    /// What a click does: the command goes to the active pane, or to the panes the user confirms first when it is meant for more.
    void trigger(const st::sessions::MacroButton& button);
    /// The button's action on panes the user picks first.
    void triggerOnSeveral(const st::sessions::MacroButton& button);
    void runMacro(const st::sessions::Id& macroId, bool severalPanes);

signals:
    void message(const QString& text);
    void editRequested(const st::sessions::MacroButton& button);
    void newButtonRequested();
    void manageRequested();
    /// Its folder was deleted.
    void folderGone();

private:
    void rebuild();
    [[nodiscard]] st::workspace::PaneId activePane() const;
    st::workspace::WindowId m_window = st::workspace::kNoId;
    void act(const st::sessions::MacroButton& button, const std::vector<st::workspace::PaneId>& targets);
    [[nodiscard]] std::optional<std::string> activeSessionId() const;
    [[nodiscard]] std::optional<std::vector<st::workspace::PaneId>> chooseTargets(const QString& what, const std::vector<st::workspace::PaneId>& checked = {});
    st::sessions::Id m_folder;
    qsizetype m_commandCount = 0;  // of m_macroActions, those for buttons come first

    st::sessions::SessionManager* m_manager = nullptr;
    WorkspaceController& m_controller;
    int m_observer = 0;
    bool m_reloadPending = false;
    std::vector<st::sessions::MacroButton> m_buttons;
    std::vector<st::sessions::Macro> m_macroList;
    std::vector<st::sessions::MacroButton> m_visible;
    QList<QAction*> m_buttonActions;
    QList<QAction*> m_macroActions;
    QAction* m_addAction = nullptr;
    TargetChooser m_chooser;
};

}  // namespace st::ui

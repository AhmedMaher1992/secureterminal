#pragma once

#include <QPointer>
#include <QTreeWidget>
#include <QWidget>
#include <functional>
#include <optional>
#include <set>
#include <vector>

#include "sessions/Model.h"
#include "workspace/WorkspaceModel.h"

class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QToolButton;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

class WorkspaceController;
class ButtonBar;

/// View > Command Manager: the commands in their folders, with a filter (docs/productivity/commands.md). The last group, *Macros*,
/// lists every macro, so everything that can be run is here. It shares the store with the button bars and runs commands the
/// same way they do. GUI thread.
class CommandPanel final : public QWidget {
    Q_OBJECT
public:
    CommandPanel(st::sessions::SessionManager* manager, WorkspaceController& controller, ButtonBar& runner, QWidget* parent = nullptr);
    ~CommandPanel() override;

    [[nodiscard]] QTreeWidget* tree() const noexcept { return m_tree; }
    [[nodiscard]] QLineEdit* filter() const noexcept { return m_filter; }
    [[nodiscard]] QPushButton* runButton() const noexcept { return m_run; }
    void reload();
    /// The command or macro with this id becomes the current one.
    bool select(const st::sessions::Id& id);
    void runCurrent();
    void fillMenu(QMenu* menu);

    /// Which folders this window shows as button bars.
    std::function<bool(const st::sessions::Id& folder)> isBar;

    // Tests answer these instead of a dialog.
    std::function<std::optional<QString>(const QString& title, const QString& current)> askName;
    enum class FolderAnswer { Cancel, MoveCommands, DeleteCommands };
    std::function<FolderAnswer(const QString& folder, int commands, bool canMove)> askDeleteFolder;
    std::function<bool(const QString& question)> confirm;

signals:
    void editCommandRequested(const st::sessions::MacroButton& command);
    void editMacroRequested(const st::sessions::Id& macro, bool create);
    void barToggled(const st::sessions::Id& folder, bool show);
    void message(const QString& text);

private:
    enum ItemKind { FolderItem = QTreeWidgetItem::UserType, CommandItem, MacroGroup, MacroItem };
    friend class CommandTree;
    void applyFilter();
    void updateButtons();
    void newFolder();
    void renameFolder(const st::sessions::Id& id);
    void deleteCurrent();
    void editCurrent();
    void newCommand();
    void dropped(const std::vector<st::sessions::Id>& commands, const st::sessions::Id& folder, int index);
    void moveFolder(const st::sessions::Id& id, int delta);
    [[nodiscard]] const st::sessions::MacroButton* commandOf(const QTreeWidgetItem* item) const;
    [[nodiscard]] QTreeWidgetItem* folderItem(const st::sessions::Id& id) const;
    [[nodiscard]] std::vector<st::sessions::Id> selectedCommands() const;

    st::sessions::SessionManager* m_manager = nullptr;
    WorkspaceController& m_controller;
    QPointer<ButtonBar> m_runner;
    int m_observer = 0;
    bool m_reloadPending = false;
    std::vector<st::sessions::CommandFolder> m_folders;
    std::vector<st::sessions::MacroButton> m_commands;
    std::vector<st::sessions::Macro> m_macros;
    std::set<st::sessions::Id> m_collapsed;
    QTreeWidget* m_tree = nullptr;
    QLineEdit* m_filter = nullptr;
    QPushButton* m_run = nullptr;
    QPushButton* m_edit = nullptr;
    QPushButton* m_delete = nullptr;
    QToolButton* m_new = nullptr;
};

}  // namespace st::ui

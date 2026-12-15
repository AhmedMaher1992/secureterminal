#pragma once

#include <QStandardItemModel>
#include <QWidget>
#include <optional>
#include <set>
#include <vector>

#include "sessions/Model.h"
#include "shell/ShellDiscovery.h"

class QLineEdit;
class QComboBox;
class QTreeView;
class QLabel;
class QMenu;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Tree of folders and saved sessions as a Qt model. It is rebuilt from two batched manager queries (all folders,
/// all sessions): no per-node queries. Items carry the object id and kind in item data roles.
class SessionTreeModel : public QStandardItemModel {
    Q_OBJECT
public:
    enum Role { KindRole = Qt::UserRole + 1, IdRole, ProtocolRole, FavoriteRole, LastUsedRole };
    enum class Kind { Folder, Session };

    explicit SessionTreeModel(QObject* parent = nullptr);
    void load(const std::vector<st::sessions::Folder>& folders, const std::vector<st::sessions::SavedSession>& sessions);
    [[nodiscard]] std::optional<Kind> kindAt(const QModelIndex& index) const;
    [[nodiscard]] std::optional<st::sessions::Id> idAt(const QModelIndex& index) const;
    [[nodiscard]] QModelIndex indexOf(const st::sessions::Id& id) const;
};

/// Result of asking the user for a destination folder: nullopt = cancelled, otherwise the chosen parent
/// (an inner nullopt is the root).
[[nodiscard]] std::optional<std::optional<st::sessions::Id>> pickFolder(QWidget* parent, const QString& title,
                                                                         const std::vector<st::sessions::Folder>& folders,
                                                                         const std::set<st::sessions::Id>& excluded,
                                                                         const std::optional<st::sessions::Id>& current);

/// "Folder / Sub-folder" display path of a folder.
[[nodiscard]] QString folderPath(const std::vector<st::sessions::Folder>& folders, const st::sessions::Id& id);

/// The session browser: a tree plus a toolbar and context menu for the operations of SessionManager. It contains no SQL
/// and no connection logic; it asks the manager to change data and tells the main window which session to connect.
class SessionBrowser : public QWidget {
    Q_OBJECT
public:
    SessionBrowser(st::sessions::SessionManager& manager, std::vector<st::shell::ShellInfo> shells, QWidget* parent = nullptr);
    ~SessionBrowser() override;

    // Rebuilds the tree from the manager (keeps expansion and selection).
    void reload();
    [[nodiscard]] SessionTreeModel* model() const noexcept { return m_model; }
    [[nodiscard]] QTreeView* view() const noexcept { return m_view; }
    /// The first-start hint shown instead of an empty tree (Phase 12).
    [[nodiscard]] QLabel* emptyHint() const noexcept { return m_emptyHint; }
    [[nodiscard]] qint64 lastLoadMilliseconds() const noexcept { return m_lastLoadMs; }

public slots:
    void newSession(st::sessions::Protocol protocol);
    void newFolder();
    void connectSelected();
    void openForwardingForSelected();  // SSH sessions only
    void openSftpForSelected();     // SSH sessions only; the browser knows nothing about SFTP itself
    [[nodiscard]] bool selectedIsSsh() const;
    void openSelectedIn(int mode);  // 0 = new tab, 1 = current pane, 2 = new pane (the browser knows nothing about panes)
    void editSelected();
    void renameSelected();
    void duplicateSelected();
    void moveSelected();
    void deleteSelected();
    void toggleFavoriteSelected();
    /// The same setting for every selected session, also those in selected folders (docs/sessions/session-manager.md).
    void editSeveralSelected();
    void undoEditSeveral();
    void editDefaultSession();
    void filterChanged(const QString& text);
    /// The selected session or folder is in the auto-start list (docs/workspace/startup.md).
    [[nodiscard]] bool selectedOpensAtStart() const;
    void setSelectedOpensAtStart(bool on);

public:
    /// The selected sessions and those in selected folders, each once, in the order of the tree.
    [[nodiscard]] std::vector<st::sessions::Id> selectedSessions() const;
    /// The context menu for what is selected (filled; not shown).
    void fillContextMenu(QMenu* menu, const QModelIndex& index);

signals:
    void connectRequested(const QString& sessionId);
    void sftpRequested(const QString& sessionId);
    void forwardingRequested(const QString& sessionId);
    void openRequested(const QString& sessionId, int mode);  // mode as in openSelectedIn()
    void statusMessage(const QString& message);

private:
    void showContextMenu(const QPoint& pos);
    void report(const QString& title, const std::string& message);
    [[nodiscard]] std::optional<st::sessions::Id> currentFolderForNewItems() const;
    void applyFilter(const QString& text);
    /// The name without the star of a favourite.
    [[nodiscard]] QString nameAt(const QModelIndex& index) const;
    void deleteSeveral(const std::vector<st::sessions::Id>& sessions);
    void moveSeveral(const std::vector<st::sessions::Id>& sessions);

    st::sessions::SessionManager& m_manager;
    std::vector<st::shell::ShellInfo> m_shells;
    SessionTreeModel* m_model = nullptr;
    QTreeView* m_view = nullptr;
    QLabel* m_emptyHint = nullptr;
    QLineEdit* m_filter = nullptr;
    QComboBox* m_scope = nullptr;
    int m_observer = 0;
    bool m_reloadPending = false;
    qint64 m_lastLoadMs = 0;
    std::vector<st::sessions::Folder> m_folders;
    std::set<st::sessions::Id> m_recentIds;
};

}  // namespace st::ui

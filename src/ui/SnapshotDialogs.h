#pragma once

#include <QDialog>
#include <functional>
#include <string>

#include "sessions/Model.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// What would go into a snapshot right now (docs/workspace/startup.md).
struct SnapshotContent {
    std::string json;
    int windows = 0;
    int tabs = 0;
    int panes = 0;
    int leftOut = 0;  // Quick Connect panes: they cannot be opened again without typing something
};
/// `thisWindowOnly`: the window the command was given in.
using SnapshotSource = std::function<SnapshotContent(bool thisWindowOnly)>;

/// File > Save Snapshot...: a name, all windows or only this one, and what is left out. Asks before it replaces one.
class SaveSnapshotDialog : public QDialog {
    Q_OBJECT
public:
    SaveSnapshotDialog(st::sessions::SessionManager& manager, SnapshotSource source, bool severalWindows, QWidget* parent = nullptr);
    [[nodiscard]] QLineEdit* nameEdit() const noexcept { return m_name; }
    [[nodiscard]] QCheckBox* thisWindowCheck() const noexcept { return m_thisWindow; }
    [[nodiscard]] QLabel* summary() const noexcept { return m_summary; }
    [[nodiscard]] const st::sessions::StoredSnapshot& saved() const noexcept { return m_saved; }
    /// Tests: the question before a snapshot is replaced.
    std::function<bool(const QString& name)> confirmReplace;

public slots:
    void accept() override;

private:
    void refresh();
    st::sessions::SessionManager& m_manager;
    SnapshotSource m_source;
    QLineEdit* m_name = nullptr;
    QCheckBox* m_thisWindow = nullptr;
    QLabel* m_summary = nullptr;
    QLabel* m_problem = nullptr;
    QPushButton* m_save = nullptr;
    st::sessions::StoredSnapshot m_saved;
};

/// File > Manage Snapshots...: open, rename, replace with what is open now, delete.
class SnapshotManagerDialog : public QDialog {
    Q_OBJECT
public:
    SnapshotManagerDialog(st::sessions::SessionManager& manager, SnapshotSource source, QWidget* parent = nullptr);
    ~SnapshotManagerDialog() override;
    [[nodiscard]] QListWidget* list() const noexcept { return m_list; }
    /// The snapshot to open after the dialog closed; empty: none.
    [[nodiscard]] const QString& chosen() const noexcept { return m_chosen; }
    std::function<bool(const QString& question)> confirm;                                    // tests replace these
    std::function<std::optional<QString>(const QString& current)> askName;

    void openSelected();
    void renameSelected();
    void replaceSelected();
    void deleteSelected();

private:
    void reload();
    void refresh();
    [[nodiscard]] QString selectedId() const;
    st::sessions::SessionManager& m_manager;
    SnapshotSource m_source;
    QListWidget* m_list = nullptr;
    QLabel* m_details = nullptr;
    QPushButton* m_open = nullptr;
    QPushButton* m_rename = nullptr;
    QPushButton* m_replace = nullptr;
    QPushButton* m_delete = nullptr;
    QString m_chosen;
    int m_observer = 0;
};

}  // namespace st::ui

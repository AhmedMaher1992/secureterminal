#pragma once

#include <QDialog>
#include <vector>

#include "sessions/Model.h"

class QComboBox;
class QLabel;
class QTreeWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Sessions > Startup > Auto Sessions...: which sessions, folders and which one snapshot open at start
/// (docs/workspace/startup.md). A checked folder stands for everything in it at that moment.
class AutoStartDialog : public QDialog {
    Q_OBJECT
public:
    explicit AutoStartDialog(st::sessions::SessionManager& manager, QWidget* parent = nullptr);
    [[nodiscard]] QTreeWidget* tree() const noexcept { return m_tree; }
    [[nodiscard]] QComboBox* snapshotBox() const noexcept { return m_snapshot; }
    /// What is checked, in the order of the tree.
    [[nodiscard]] std::vector<st::sessions::AutoStartItem> items() const;

public slots:
    void accept() override;

private:
    void refresh();
    st::sessions::SessionManager& m_manager;
    QTreeWidget* m_tree = nullptr;
    QComboBox* m_snapshot = nullptr;
    QLabel* m_summary = nullptr;
    QLabel* m_problem = nullptr;
};

}  // namespace st::ui

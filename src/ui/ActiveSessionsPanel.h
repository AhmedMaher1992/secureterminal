#pragma once

#include <QAbstractTableModel>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <vector>

#include "workspace/WorkspaceModel.h"

class QLineEdit;
class QMenu;
class QPushButton;
class QSortFilterProxyModel;
class QTableView;

namespace st::ui {

class WorkspaceController;

/// One open pane as the Active Sessions panel shows it.
struct ActiveSessionRow {
    st::workspace::PaneId pane = st::workspace::kNoId;
    QString name;
    QString target;
    st::workspace::PaneStatus status = st::workspace::PaneStatus::Idle;
    bool locked = false;
    qint64 seconds = -1;   // connected for; -1: never connected
    int notUploaded = 0;   // edited remote files of the same saved session
    int window = 0;        // 1-based
    [[nodiscard]] bool operator==(const ActiveSessionRow&) const = default;
};

class ActiveSessionsModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Target, State, Duration, NotUploaded, WindowColumn, kColumns };
    static constexpr int kSortRole = Qt::UserRole + 1;
    using QAbstractTableModel::QAbstractTableModel;
    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    /// Same panes in the same order: only what changed is announced, so a selection stays as it is.
    void setRows(std::vector<ActiveSessionRow> rows);
    [[nodiscard]] const std::vector<ActiveSessionRow>& rows() const noexcept { return m_rows; }

private:
    std::vector<ActiveSessionRow> m_rows;
};

/// Sessions > Active Sessions: every open pane of every window (docs/sessions/session-manager.md). It keeps no state of its
/// own: the rows come from the controller, again after each change and once a second while the panel is visible.
class ActiveSessionsPanel : public QWidget {
    Q_OBJECT
public:
    /// `notUploaded`: edited remote files of a saved session that were not uploaded.
    ActiveSessionsPanel(WorkspaceController& controller, std::function<int(const std::string& sessionId)> notUploaded, QWidget* parent = nullptr);

    [[nodiscard]] QTableView* view() const noexcept { return m_view; }
    [[nodiscard]] QLineEdit* filter() const noexcept { return m_filter; }
    [[nodiscard]] ActiveSessionsModel* model() const noexcept { return m_model; }
    [[nodiscard]] std::vector<st::workspace::PaneId> selected() const;
    void selectPanes(const std::vector<st::workspace::PaneId>& panes);

    void refresh();
    void disconnectSelected();
    void reconnectSelected();
    void closeSelected();
    /// The context menu's commands for the selection (filled; not shown).
    void fillMenu(QMenu* menu);

signals:
    /// Bring the pane to the front, in whichever window it is.
    void showPane(st::workspace::PaneId pane);
    void lockRequested(const std::vector<st::workspace::PaneId>& panes);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void refreshSoon();
    void updateButtons();
    void showFirstSelected();

    WorkspaceController& m_controller;
    std::function<int(const std::string&)> m_notUploaded;
    ActiveSessionsModel* m_model = nullptr;
    QSortFilterProxyModel* m_proxy = nullptr;
    QTableView* m_view = nullptr;
    QLineEdit* m_filter = nullptr;
    QPushButton* m_show = nullptr;
    QPushButton* m_disconnect = nullptr;
    QPushButton* m_reconnect = nullptr;
    QPushButton* m_close = nullptr;
    QPushButton* m_lock = nullptr;
    void lockSelected();
    QTimer m_second;
    QTimer m_soon;
};

/// "1:02:03", "2 d 3:04"; empty for a negative value.
[[nodiscard]] QString durationText(qint64 seconds);

}  // namespace st::ui

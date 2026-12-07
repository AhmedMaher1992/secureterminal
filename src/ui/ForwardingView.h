#pragma once

#include <QAbstractTableModel>
#include <QDialog>
#include <QHash>
#include <QLabel>
#include <QPushButton>
#include <QTableView>
#include <QWidget>
#include <optional>
#include <vector>

#include "forwarding/ForwardTypes.h"

class QCheckBox;
class QComboBox;
class QLineEdit;
class QSpinBox;

namespace st::ui {

/// Rows = saved rules of one session, columns = configuration plus the live status reported by the service.
class ForwardingRulesModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Type, Listen, Destination, State, Connections, Detail, ColumnCount };

    explicit ForwardingRulesModel(QObject* parent = nullptr) : QAbstractTableModel(parent) {}

    void setRules(std::vector<st::forwarding::ForwardRule> rules);
    void setStatus(const QString& id, const st::forwarding::ForwardStatus& status);
    void clearStatuses();
    [[nodiscard]] const std::vector<st::forwarding::ForwardRule>& rules() const noexcept { return m_rules; }
    [[nodiscard]] const st::forwarding::ForwardRule* ruleAt(int row) const;
    [[nodiscard]] std::optional<st::forwarding::ForwardStatus> statusOf(const QString& id) const;

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : static_cast<int>(m_rules.size()); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : ColumnCount; }
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

private:
    std::vector<st::forwarding::ForwardRule> m_rules;
    QHash<QString, st::forwarding::ForwardStatus> m_status;
};

/// Add/edit dialog for one rule. Validation is the same code the service and the database use.
class ForwardRuleDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ForwardRuleDialog(const st::forwarding::ForwardRule& rule, QWidget* parent = nullptr);
    [[nodiscard]] st::forwarding::ForwardRule rule() const;

private:
    void updateVisibility();
    void accept() override;

    st::forwarding::ForwardRule m_rule;
    QLineEdit* m_name = nullptr;
    QComboBox* m_kind = nullptr;
    QLineEdit* m_bindAddress = nullptr;
    QSpinBox* m_bindPort = nullptr;
    QLineEdit* m_destHost = nullptr;
    QSpinBox* m_destPort = nullptr;
    QCheckBox* m_external = nullptr;
    QCheckBox* m_enabled = nullptr;
    QLabel* m_warning = nullptr;
    QLabel* m_error = nullptr;
    QLabel* m_destLabel = nullptr;
};

/// The forwarding tab of one saved session: rule table, actions and connection state. Pure UI: every action is a
/// signal, ForwardingController performs it (and persists edits).
class ReconnectBar;
class ReconnectScheduler;

class ForwardingView final : public QWidget {
    Q_OBJECT
public:
    explicit ForwardingView(QWidget* parent = nullptr);

    [[nodiscard]] ForwardingRulesModel* model() const noexcept { return m_model; }
    void setConnectionText(const QString& text, bool connected);
    [[nodiscard]] QString connectionText() const { return m_connection->text(); }
    [[nodiscard]] QTableView* table() const noexcept { return m_table; }
    [[nodiscard]] QStringList selectedIds() const;
    /// Automatic reconnect countdown above the rules (nullptr hides it).
    void setReconnectScheduler(ReconnectScheduler* scheduler);
    [[nodiscard]] ReconnectBar* reconnectBar() const noexcept { return m_reconnectBar; }

    // actions usable from tests
    void addRuleInteractively();
    void editSelectedInteractively();
    void copySelectedPort();

signals:
    void connectRequested();
    void disconnectRequested();
    void ruleAdded(const st::forwarding::ForwardRule& rule);
    void ruleEdited(const st::forwarding::ForwardRule& rule);
    void ruleDeleted(const QString& id);
    void startRequested(const QStringList& ids);
    void stopRequested(const QStringList& ids);
    void startAllRequested();
    void stopAllRequested();

private:
    void updateButtons();

    ForwardingRulesModel* m_model;
    QTableView* m_table;
    ReconnectBar* m_reconnectBar = nullptr;
    QLabel* m_connection;
    QPushButton* m_connect;
    QPushButton* m_disconnect;
    QPushButton* m_add;
    QPushButton* m_edit;
    QPushButton* m_delete;
    QPushButton* m_start;
    QPushButton* m_stop;
    QPushButton* m_startAll;
    QPushButton* m_stopAll;
    QPushButton* m_copy;
    bool m_connected = false;
};

}  // namespace st::ui

#pragma once

#include <QDialog>
#include <map>
#include <vector>

#include "sessions/BulkEdit.h"

class QCheckBox;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

class SendPacingEditor;
class AntiIdleEditor;

/// Sessions > Edit Several Sessions...: the same setting for many saved sessions (docs/sessions/session-manager.md). Only
/// checked settings are written; every change is listed before anything is stored, and all of it is one step that can be
/// undone.
class BulkEditDialog : public QDialog {
    Q_OBJECT
public:
    BulkEditDialog(st::sessions::SessionManager& manager, std::vector<st::sessions::SavedSession> sessions, QWidget* parent = nullptr);

    [[nodiscard]] QCheckBox* check(st::sessions::BulkField field) const;
    /// The (first) editor of a setting.
    [[nodiscard]] QWidget* editor(st::sessions::BulkField field) const;
    [[nodiscard]] QTableWidget* preview() const noexcept { return m_preview; }
    [[nodiscard]] QLabel* summary() const noexcept { return m_summary; }
    [[nodiscard]] QLabel* problem() const noexcept { return m_problem; }
    [[nodiscard]] QPushButton* applyButton() const noexcept { return m_apply; }
    [[nodiscard]] st::sessions::BulkChange change() const;
    /// How many sessions were changed (after Apply).
    [[nodiscard]] int changedSessions() const noexcept { return m_changed; }

public slots:
    void accept() override;

private:
    struct Row {
        QCheckBox* check = nullptr;
        QWidget* editor = nullptr;
    };
    void addRow(QGridLayout* grid, st::sessions::BulkField field, QWidget* editor, QWidget* first = nullptr);
    void refresh();

    st::sessions::SessionManager& m_manager;
    std::vector<st::sessions::SavedSession> m_sessions;
    st::sessions::BulkNames m_names;
    std::map<st::sessions::BulkField, Row> m_rows;
    QComboBox* m_profile = nullptr;
    QComboBox* m_color = nullptr;
    QComboBox* m_enabled = nullptr;
    QComboBox* m_favorite = nullptr;
    QSpinBox* m_port = nullptr;
    QLineEdit* m_user = nullptr;
    QComboBox* m_set = nullptr;
    QComboBox* m_auth = nullptr;
    QLineEdit* m_keyFile = nullptr;
    QComboBox* m_hostKeys = nullptr;
    QLineEdit* m_termType = nullptr;
    QSpinBox* m_timeout = nullptr;
    QCheckBox* m_keepalive = nullptr;
    QSpinBox* m_keepaliveInterval = nullptr;
    QSpinBox* m_keepaliveCount = nullptr;
    QComboBox* m_reconnect = nullptr;
    QSpinBox* m_reconnectAttempts = nullptr;
    QComboBox* m_agent = nullptr;
    QLineEdit* m_startup = nullptr;
    QLineEdit* m_sftpStart = nullptr;
    QComboBox* m_baud = nullptr;
    SendPacingEditor* m_sending = nullptr;
    AntiIdleEditor* m_antiIdle = nullptr;
    QTableWidget* m_preview = nullptr;
    QLabel* m_summary = nullptr;
    QLabel* m_problem = nullptr;
    QPushButton* m_apply = nullptr;
    int m_changed = 0;
    QList<QWidget*> m_stops;  // in Tab order
};

}  // namespace st::ui

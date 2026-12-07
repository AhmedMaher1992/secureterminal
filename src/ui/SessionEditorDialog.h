#pragma once

#include <QDialog>
#include <functional>
#include <optional>
#include <vector>

#include "sessions/Model.h"
#include "shell/ShellDiscovery.h"

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTabWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Creates or edits one saved session. It works on a private copy: nothing is written until Save succeeds, Cancel
/// leaves the saved session as it was (asking first when there are unsaved changes), and a connection that is
/// currently running from this session is never touched (it was built from a snapshot).
///
/// Tabs: General (name, folder, protocol, profile, notes), Connection (SSH or local shell settings),
/// Authentication (method, key file, saved secret). The saved password/passphrase goes to the Windows credential store
/// through SessionManager::setSecret(); it is never part of the session object.
class SessionEditorDialog : public QDialog {
    Q_OBJECT
public:
    SessionEditorDialog(st::sessions::SessionManager& manager, st::sessions::SavedSession initial, bool isNew,
                        std::vector<st::shell::ShellInfo> shells, QWidget* parent = nullptr);

    // The id of the saved session after a successful Save.
    [[nodiscard]] st::sessions::Id savedId() const { return m_savedId; }
    [[nodiscard]] bool isDirty() const noexcept { return m_dirty; }
    // Builds the session from the widgets (for tests and for Save).
    [[nodiscard]] st::sessions::SavedSession collect() const;

    // Widgets are exposed read/write for tests.
    QLineEdit* nameEdit() const noexcept { return m_name; }
    QComboBox* protocolCombo() const noexcept { return m_protocol; }
    QLineEdit* hostEdit() const noexcept { return m_host; }
    QSpinBox* portSpin() const noexcept { return m_port; }
    QComboBox* reconnectModeCombo() const noexcept { return m_reconnectMode; }
    QCheckBox* forwardAgentCheck() const noexcept { return m_forwardAgent; }
    QLabel* forwardAgentWarning() const noexcept { return m_forwardAgentWarning; }
    QSpinBox* reconnectAttemptsSpin() const noexcept { return m_reconnectAttempts; }
    QLineEdit* userEdit() const noexcept { return m_user; }
    QComboBox* authCombo() const noexcept { return m_auth; }
    QLineEdit* keyFileEdit() const noexcept { return m_keyFile; }
    QLineEdit* secretEdit() const noexcept { return m_secret; }
    QCheckBox* removeSecretCheck() const noexcept { return m_removeSecret; }
    QComboBox* folderCombo() const noexcept { return m_folder; }
    QComboBox* shellCombo() const noexcept { return m_shell; }
    QTableWidget* environmentTable() const noexcept { return m_env; }
    QLineEdit* startupCommandEdit() const noexcept { return m_startupCommand; }
    QTableWidget* sshEnvironmentTable() const noexcept { return m_sshEnv; }
    QTableWidget* logonActionsTable() const noexcept { return m_logon; }
    void addSshEnvironmentRow(const QString& name, const QString& value);
    /// kind: 0 = text, 1 = the saved secret
    void addLogonActionRow(const QString& expect, bool regex, double timeoutSeconds, int kind, const QString& text, bool enter);
    QDialogButtonBox* buttons() const noexcept { return m_buttons; }

    // The two confirmations are replaceable so tests (and future automation) never block on a modal box.
    void setDiscardConfirmation(std::function<bool()> confirm) { m_confirmDiscard = std::move(confirm); }
    void setWarningConfirmation(std::function<bool(const QString&)> confirm) { m_confirmWarnings = std::move(confirm); }

public slots:
    void accept() override;
    void reject() override;

private:
    void buildGeneralTab(QTabWidget* tabs);
    void buildConnectionTab(QTabWidget* tabs);
    void buildAuthTab(QTabWidget* tabs);
    void load(const st::sessions::SavedSession& s);
    void markDirty();
    void updateVisibility();
    void showProblem(const QString& text);
    void addEnvironmentRow(const QString& name, const QString& value, bool unset);

    st::sessions::SessionManager& m_manager;
    st::sessions::SavedSession m_original;
    bool m_isNew;
    std::vector<st::shell::ShellInfo> m_shells;
    st::sessions::Id m_savedId;
    bool m_dirty = false;
    bool m_loading = true;

    QLineEdit* m_name = nullptr;
    QComboBox* m_folder = nullptr;
    QComboBox* m_protocol = nullptr;
    QComboBox* m_profile = nullptr;
    QCheckBox* m_enabled = nullptr;
    QPlainTextEdit* m_notes = nullptr;
    QStackedWidget* m_connectionStack = nullptr;
    // SSH
    QLineEdit* m_host = nullptr;
    QSpinBox* m_port = nullptr;
    QLineEdit* m_user = nullptr;
    QLineEdit* m_termType = nullptr;
    QComboBox* m_hostKeyPolicy = nullptr;
    QSpinBox* m_connectTimeout = nullptr;
    QCheckBox* m_keepalive = nullptr;
    QSpinBox* m_keepaliveInterval = nullptr;
    QSpinBox* m_keepaliveCount = nullptr;
    QLineEdit* m_sftpStart = nullptr;
    QLineEdit* m_jumpHosts = nullptr;
    QCheckBox* m_forwardingAutostart = nullptr;
    QComboBox* m_reconnectMode = nullptr;
    QCheckBox* m_forwardAgent = nullptr;
    QLabel* m_forwardAgentWarning = nullptr;
    QSpinBox* m_reconnectAttempts = nullptr;
    std::vector<st::ssh::JumpHop> m_originalJumpChain;
    mutable QString m_jumpError;
    // local shell
    QComboBox* m_shell = nullptr;
    QLineEdit* m_executable = nullptr;
    QComboBox* m_workDirMode = nullptr;
    QLineEdit* m_workDir = nullptr;
    QTableWidget* m_env = nullptr;
    QWidget* m_logonTab = nullptr;
    QLineEdit* m_startupCommand = nullptr;
    QTableWidget* m_sshEnv = nullptr;
    QTableWidget* m_logon = nullptr;
    // authentication
    QWidget* m_authTab = nullptr;
    QComboBox* m_auth = nullptr;
    QLineEdit* m_keyFile = nullptr;
    QPushButton* m_browseKey = nullptr;
    QLabel* m_secretLabel = nullptr;
    QLineEdit* m_secret = nullptr;
    QLabel* m_secretState = nullptr;
    QCheckBox* m_removeSecret = nullptr;
    QLabel* m_problem = nullptr;
    QDialogButtonBox* m_buttons = nullptr;
    std::vector<st::sessions::Folder> m_folders;
    std::function<bool()> m_confirmDiscard;
    std::function<bool(const QString&)> m_confirmWarnings;
};

}  // namespace st::ui

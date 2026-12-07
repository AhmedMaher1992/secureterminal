#include "ui/SessionEditorDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <tuple>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include "security/SecureString.h"
#include "sessions/SessionManager.h"
#include "sessions/Validation.h"
#include "ui/SessionBrowser.h"

namespace st::ui {

using namespace st::sessions;

namespace {

std::string u8(const QString& s) { return s.toUtf8().toStdString(); }
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }

}  // namespace

SessionEditorDialog::SessionEditorDialog(SessionManager& manager, SavedSession initial, bool isNew, std::vector<st::shell::ShellInfo> shells,
                                         QWidget* parent)
    : QDialog(parent), m_manager(manager), m_original(initial), m_isNew(isNew), m_shells(std::move(shells)) {
    setWindowTitle(isNew ? tr("New Session") : tr("Edit Session"));
    setMinimumWidth(560);
    m_confirmDiscard = [this] {
        return QMessageBox::question(this, tr("Discard changes?"), tr("This session has unsaved changes. Discard them?"),
                                     QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Discard;
    };
    m_confirmWarnings = [this](const QString& text) {
        return QMessageBox::question(this, tr("Save with warnings?"), text + tr("\n\nSave anyway?"), QMessageBox::Save | QMessageBox::Cancel,
                                     QMessageBox::Cancel) == QMessageBox::Save;
    };
    if (auto folders = m_manager.listFolders(); folders.ok()) {
        m_folders = std::move(folders.value());
    }

    auto* tabs = new QTabWidget(this);
    buildGeneralTab(tabs);
    buildConnectionTab(tabs);
    buildAuthTab(tabs);

    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    m_problem->setStyleSheet(QStringLiteral("color: #b00020;"));
    m_problem->hide();
    m_buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    connect(m_buttons, &QDialogButtonBox::accepted, this, &SessionEditorDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &SessionEditorDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(tabs);
    layout->addWidget(m_problem);
    layout->addWidget(m_buttons);

    load(initial);
    m_loading = false;
    m_dirty = false;
}

void SessionEditorDialog::buildGeneralTab(QTabWidget* tabs) {
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);
    m_name = new QLineEdit(page);
    m_folder = new QComboBox(page);
    m_folder->addItem(tr("(top level)"), QString());
    for (const auto& f : m_folders) {
        m_folder->addItem(folderPath(m_folders, f.id), q(f.id));
    }
    m_protocol = new QComboBox(page);
    m_protocol->addItem(tr("Local shell"), static_cast<int>(Protocol::LocalShell));
    m_protocol->addItem(tr("SSH"), static_cast<int>(Protocol::Ssh));
    m_profile = new QComboBox(page);
    m_profile->addItem(tr("(default profile)"), QString());
    if (auto profiles = m_manager.listProfiles(); profiles.ok()) {
        for (const auto& p : profiles.value()) {
            m_profile->addItem(q(p.name), q(p.id));
        }
    }
    m_enabled = new QCheckBox(tr("Enabled (a disabled session cannot be connected)"), page);
    m_notes = new QPlainTextEdit(page);
    m_notes->setMaximumHeight(90);
    form->addRow(tr("Name"), m_name);
    form->addRow(tr("Folder"), m_folder);
    form->addRow(tr("Protocol"), m_protocol);
    form->addRow(tr("Terminal profile"), m_profile);
    form->addRow(QString(), m_enabled);
    form->addRow(tr("Notes"), m_notes);
    tabs->addTab(page, tr("General"));
    connect(m_protocol, &QComboBox::currentIndexChanged, this, [this] {
        updateVisibility();
        markDirty();
    });
}

void SessionEditorDialog::buildConnectionTab(QTabWidget* tabs) {
    m_connectionStack = new QStackedWidget(this);

    // index 0: local shell
    auto* local = new QWidget(this);
    auto* lform = new QFormLayout(local);
    m_shell = new QComboBox(local);
    m_shell->addItem(tr("Default (best installed shell)"), static_cast<int>(LocalShellKind::Default));
    auto installed = [this](st::shell::ShellType type) {
        return std::any_of(m_shells.begin(), m_shells.end(), [type](const auto& s) { return s.type == type; });
    };
    m_shell->addItem(tr("Command Prompt") + (installed(st::shell::ShellType::Cmd) ? QString() : tr(" (not found)")), static_cast<int>(LocalShellKind::Cmd));
    m_shell->addItem(tr("Windows PowerShell") + (installed(st::shell::ShellType::WindowsPowerShell) ? QString() : tr(" (not found)")),
                     static_cast<int>(LocalShellKind::WindowsPowerShell));
    m_shell->addItem(tr("PowerShell 7 (pwsh)") + (installed(st::shell::ShellType::PowerShell) ? QString() : tr(" (not found)")),
                     static_cast<int>(LocalShellKind::PowerShell));
    m_shell->addItem(tr("Custom executable..."), static_cast<int>(LocalShellKind::Custom));
    m_executable = new QLineEdit(local);
    m_workDirMode = new QComboBox(local);
    m_workDirMode->addItem(tr("User's home directory"), static_cast<int>(WorkingDirMode::Home));
    m_workDirMode->addItem(tr("Configured directory"), static_cast<int>(WorkingDirMode::Configured));
    m_workDirMode->addItem(tr("Inherit from the application"), static_cast<int>(WorkingDirMode::Inherit));
    m_workDir = new QLineEdit(local);
    m_env = new QTableWidget(0, 3, local);
    m_env->setHorizontalHeaderLabels({tr("Variable"), tr("Value"), tr("Remove")});
    m_env->horizontalHeader()->setStretchLastSection(false);
    m_env->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_env->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_env->setMaximumHeight(130);
    auto* envButtons = new QHBoxLayout;
    auto* addVar = new QPushButton(tr("Add variable"), local);
    auto* delVar = new QPushButton(tr("Delete row"), local);
    envButtons->addWidget(addVar);
    envButtons->addWidget(delVar);
    envButtons->addStretch();
    lform->addRow(tr("Shell"), m_shell);
    lform->addRow(tr("Executable"), m_executable);
    lform->addRow(tr("Start in"), m_workDirMode);
    lform->addRow(tr("Directory"), m_workDir);
    lform->addRow(tr("Environment (this session only)"), m_env);
    lform->addRow(QString(), envButtons);
    connect(addVar, &QPushButton::clicked, this, [this] {
        addEnvironmentRow({}, {}, false);
        markDirty();
    });
    connect(delVar, &QPushButton::clicked, this, [this] {
        if (const int row = m_env->currentRow(); row >= 0) {
            m_env->removeRow(row);
            markDirty();
        }
    });
    m_connectionStack->addWidget(local);

    // index 1: SSH
    auto* ssh = new QWidget(this);
    auto* sform = new QFormLayout(ssh);
    m_host = new QLineEdit(ssh);
    m_port = new QSpinBox(ssh);
    m_port->setRange(1, 65535);
    m_port->setValue(22);
    m_user = new QLineEdit(ssh);
    m_termType = new QLineEdit(QStringLiteral("xterm-256color"), ssh);
    m_hostKeyPolicy = new QComboBox(ssh);
    m_hostKeyPolicy->addItem(tr("Ask for unknown hosts (recommended)"), static_cast<int>(KnownHostPolicy::Ask));
    m_hostKeyPolicy->addItem(tr("Trust new hosts automatically (changed keys are still rejected)"), static_cast<int>(KnownHostPolicy::AcceptNew));
    m_hostKeyPolicy->addItem(tr("Only connect to known hosts"), static_cast<int>(KnownHostPolicy::Strict));
    m_connectTimeout = new QSpinBox(ssh);
    m_connectTimeout->setRange(1, 600);
    m_connectTimeout->setSuffix(tr(" s"));
    m_keepalive = new QCheckBox(tr("Send keepalives"), ssh);
    m_keepaliveInterval = new QSpinBox(ssh);
    m_keepaliveInterval->setRange(1, 86400);
    m_keepaliveInterval->setSuffix(tr(" s"));
    m_keepaliveCount = new QSpinBox(ssh);
    m_keepaliveCount->setRange(1, 100);
    sform->addRow(tr("Host"), m_host);
    sform->addRow(tr("Port"), m_port);
    sform->addRow(tr("User name"), m_user);
    sform->addRow(tr("Terminal type"), m_termType);
    sform->addRow(tr("Host keys"), m_hostKeyPolicy);
    sform->addRow(tr("Connection timeout"), m_connectTimeout);
    sform->addRow(QString(), m_keepalive);
    sform->addRow(tr("Keepalive interval"), m_keepaliveInterval);
    sform->addRow(tr("Keepalive failures allowed"), m_keepaliveCount);
    m_sftpStart = new QLineEdit(ssh);
    m_sftpStart->setPlaceholderText(tr("empty = the login (home) directory"));
    sform->addRow(tr("SFTP start directory"), m_sftpStart);
    m_jumpHosts = new QLineEdit(ssh);
    m_jumpHosts->setPlaceholderText(tr("none; e.g. user@bastion:22,user2@second-hop (ProxyJump syntax, in connection order)"));
    sform->addRow(tr("Jump hosts"), m_jumpHosts);
    m_forwardingAutostart = new QCheckBox(tr("Start the enabled forwarding rules when the forwarding connection opens"), ssh);
    sform->addRow(QString(), m_forwardingAutostart);
    m_forwardAgent = new QCheckBox(tr("Forward the SSH agent to this server"), ssh);
    m_forwardAgentWarning = new QLabel(tr("Warning: while connected, anyone with root (or your user) on this server can use "
                                          "the keys in your agent to log in elsewhere as you. Enable it only for hosts you trust. "
                                          "SecureTerminal passes on key listing and signing only."),
                                       ssh);
    m_forwardAgentWarning->setObjectName(QStringLiteral("forwardAgentWarning"));
    m_forwardAgentWarning->setWordWrap(true);
    m_forwardAgentWarning->setStyleSheet(QStringLiteral("color: #a1260d;"));
    m_forwardAgentWarning->setVisible(false);
    sform->addRow(QString(), m_forwardAgent);
    sform->addRow(QString(), m_forwardAgentWarning);
    connect(m_forwardAgent, &QCheckBox::toggled, m_forwardAgentWarning, &QWidget::setVisible);
    m_reconnectMode = new QComboBox(ssh);
    m_reconnectMode->addItem(tr("Off"), static_cast<int>(st::ssh::ReconnectMode::Off));
    m_reconnectMode->addItem(tr("Ask"), static_cast<int>(st::ssh::ReconnectMode::Ask));
    m_reconnectMode->addItem(tr("Automatic"), static_cast<int>(st::ssh::ReconnectMode::Automatic));
    m_reconnectMode->setToolTip(tr("After a lost connection (terminal, SFTP and forwarding). Never after an authentication "
                                   "failure, a changed host key or a cancel. Saved credentials are reused; typed ones are "
                                   "asked for again."));
    m_reconnectAttempts = new QSpinBox(ssh);
    m_reconnectAttempts->setRange(st::ssh::ReconnectSettings::kMinAttempts, st::ssh::ReconnectSettings::kMaxAttempts);
    m_reconnectAttempts->setSuffix(tr(" attempts"));
    auto* reconnectRow = new QHBoxLayout;
    reconnectRow->addWidget(m_reconnectMode);
    reconnectRow->addWidget(m_reconnectAttempts);
    reconnectRow->addStretch();
    sform->addRow(tr("Reconnect"), reconnectRow);
    connect(m_reconnectMode, &QComboBox::currentIndexChanged, this, [this] {
        m_reconnectAttempts->setEnabled(m_reconnectMode->currentData().toInt() == static_cast<int>(st::ssh::ReconnectMode::Automatic));
        markDirty();
    });
    m_connectionStack->addWidget(ssh);

    tabs->addTab(m_connectionStack, tr("Connection"));
    connect(m_shell, &QComboBox::currentIndexChanged, this, [this] {
        updateVisibility();
        markDirty();
    });
    connect(m_workDirMode, &QComboBox::currentIndexChanged, this, [this] {
        updateVisibility();
        markDirty();
    });
}

void SessionEditorDialog::buildAuthTab(QTabWidget* tabs) {
    m_authTab = new QWidget(this);
    auto* form = new QFormLayout(m_authTab);
    m_auth = new QComboBox(m_authTab);
    m_auth->addItem(tr("Automatic (agent, keyboard-interactive, password)"), static_cast<int>(SshAuthMethod::Automatic));
    m_auth->addItem(tr("Password"), static_cast<int>(SshAuthMethod::Password));
    m_auth->addItem(tr("Public key file"), static_cast<int>(SshAuthMethod::PublicKey));
    m_auth->addItem(tr("Keyboard-interactive"), static_cast<int>(SshAuthMethod::KeyboardInteractive));
    m_auth->addItem(tr("SSH agent"), static_cast<int>(SshAuthMethod::Agent));
    auto* keyRow = new QWidget(m_authTab);
    auto* keyLayout = new QHBoxLayout(keyRow);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    m_keyFile = new QLineEdit(keyRow);
    m_browseKey = new QPushButton(tr("Browse..."), keyRow);
    keyLayout->addWidget(m_keyFile);
    keyLayout->addWidget(m_browseKey);
    connect(m_browseKey, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Private key file"));
        if (!f.isEmpty()) {
            m_keyFile->setText(f);
        }
    });
    m_secretLabel = new QLabel(tr("Password"), m_authTab);
    m_secret = new QLineEdit(m_authTab);
    m_secret->setEchoMode(QLineEdit::Password);
    m_secret->setPlaceholderText(tr("(leave empty to keep the saved one)"));
    m_secretState = new QLabel(m_authTab);
    m_removeSecret = new QCheckBox(tr("Remove the saved secret from the Windows credential store"), m_authTab);
    auto* note = new QLabel(tr("Saved passwords and passphrases are kept only in the Windows credential store, never in the session database."), m_authTab);
    note->setWordWrap(true);
    form->addRow(tr("Method"), m_auth);
    form->addRow(tr("Private key"), keyRow);
    form->addRow(m_secretLabel, m_secret);
    form->addRow(QString(), m_secretState);
    form->addRow(QString(), m_removeSecret);
    form->addRow(note);
    tabs->addTab(m_authTab, tr("Authentication"));
    connect(m_auth, &QComboBox::currentIndexChanged, this, [this] {
        updateVisibility();
        markDirty();
    });

    // ---- Logon (SSH): startup command, environment, logon actions
    m_logonTab = new QWidget(this);
    auto* logon = new QVBoxLayout(m_logonTab);
    auto* cmdForm = new QFormLayout;
    m_startupCommand = new QLineEdit(m_logonTab);
    m_startupCommand->setPlaceholderText(tr("empty = the login shell; otherwise this command runs instead (the session ends with it)"));
    cmdForm->addRow(tr("Startup command"), m_startupCommand);
    logon->addLayout(cmdForm);
    logon->addWidget(new QLabel(tr("Environment variables (the server accepts only names listed in its AcceptEnv setting):"), m_logonTab));
    m_sshEnv = new QTableWidget(0, 2, m_logonTab);
    m_sshEnv->setObjectName(QStringLiteral("sshEnvironment"));
    m_sshEnv->setHorizontalHeaderLabels({tr("Variable"), tr("Value")});
    m_sshEnv->horizontalHeader()->setStretchLastSection(true);
    logon->addWidget(m_sshEnv);
    auto* envButtons = new QHBoxLayout;
    auto* addEnv = new QPushButton(tr("Add variable"), m_logonTab);
    auto* removeEnv = new QPushButton(tr("Remove"), m_logonTab);
    envButtons->addWidget(addEnv);
    envButtons->addWidget(removeEnv);
    envButtons->addStretch();
    logon->addLayout(envButtons);
    connect(addEnv, &QPushButton::clicked, this, [this] {
        addSshEnvironmentRow({}, {});
        markDirty();
    });
    connect(removeEnv, &QPushButton::clicked, this, [this] {
        if (m_sshEnv->currentRow() >= 0) {
            m_sshEnv->removeRow(m_sshEnv->currentRow());
            markDirty();
        }
    });
    auto* actionsNote = new QLabel(tr("Logon actions run once after login, in order: wait for the expected text (or regular expression), "
                                      "then send. They are never broadcast and stop at the first timeout. To send a password, choose "
                                      "\"Saved secret\" (taken from the Windows credential store); never type secrets as text."),
                                   m_logonTab);
    actionsNote->setWordWrap(true);
    logon->addWidget(actionsNote);
    m_logon = new QTableWidget(0, 6, m_logonTab);
    m_logon->setObjectName(QStringLiteral("logonActions"));
    m_logon->setHorizontalHeaderLabels({tr("Expect"), tr("Regex"), tr("Timeout (s)"), tr("Send"), tr("Text"), tr("Enter")});
    m_logon->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_logon->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    logon->addWidget(m_logon, 1);
    auto* actionButtons = new QHBoxLayout;
    auto* addAction = new QPushButton(tr("Add step"), m_logonTab);
    auto* removeAction = new QPushButton(tr("Remove"), m_logonTab);
    auto* upAction = new QPushButton(tr("Up"), m_logonTab);
    auto* downAction = new QPushButton(tr("Down"), m_logonTab);
    for (auto* b : {addAction, removeAction, upAction, downAction}) actionButtons->addWidget(b);
    actionButtons->addStretch();
    logon->addLayout(actionButtons);
    connect(addAction, &QPushButton::clicked, this, [this] {
        addLogonActionRow({}, false, 10.0, 0, {}, true);
        markDirty();
    });
    connect(removeAction, &QPushButton::clicked, this, [this] {
        if (m_logon->currentRow() >= 0) {
            m_logon->removeRow(m_logon->currentRow());
            markDirty();
        }
    });
    auto move = [this](int delta) {
        const int row = m_logon->currentRow();
        const int to = row + delta;
        if (row < 0 || to < 0 || to >= m_logon->rowCount()) return;
        // Rebuild both rows from their values (cell widgets cannot be moved between rows).
        auto read = [this](int r) {
            auto* spin = qobject_cast<QDoubleSpinBox*>(m_logon->cellWidget(r, 2));
            auto* kind = qobject_cast<QComboBox*>(m_logon->cellWidget(r, 3));
            return std::tuple{m_logon->item(r, 0)->text(), m_logon->item(r, 1)->checkState() == Qt::Checked, spin->value(),
                              kind->currentIndex(), m_logon->item(r, 4)->text(), m_logon->item(r, 5)->checkState() == Qt::Checked};
        };
        auto a = read(row), b = read(to);
        auto write = [this](int r, const auto& v) {
            m_logon->item(r, 0)->setText(std::get<0>(v));
            m_logon->item(r, 1)->setCheckState(std::get<1>(v) ? Qt::Checked : Qt::Unchecked);
            qobject_cast<QDoubleSpinBox*>(m_logon->cellWidget(r, 2))->setValue(std::get<2>(v));
            qobject_cast<QComboBox*>(m_logon->cellWidget(r, 3))->setCurrentIndex(std::get<3>(v));
            m_logon->item(r, 4)->setText(std::get<4>(v));
            m_logon->item(r, 5)->setCheckState(std::get<5>(v) ? Qt::Checked : Qt::Unchecked);
        };
        write(row, b);
        write(to, a);
        m_logon->setCurrentCell(to, 0);
        markDirty();
    };
    connect(upAction, &QPushButton::clicked, this, [move] { move(-1); });
    connect(downAction, &QPushButton::clicked, this, [move] { move(1); });
    connect(m_logon, &QTableWidget::itemChanged, this, &SessionEditorDialog::markDirty);
    connect(m_sshEnv, &QTableWidget::itemChanged, this, &SessionEditorDialog::markDirty);
    tabs->addTab(m_logonTab, tr("Logon"));
}

void SessionEditorDialog::addSshEnvironmentRow(const QString& name, const QString& value) {
    const int row = m_sshEnv->rowCount();
    m_sshEnv->insertRow(row);
    m_sshEnv->setItem(row, 0, new QTableWidgetItem(name));
    m_sshEnv->setItem(row, 1, new QTableWidgetItem(value));
}

void SessionEditorDialog::addLogonActionRow(const QString& expect, bool regex, double timeoutSeconds, int kind, const QString& text,
                                            bool enter) {
    const int row = m_logon->rowCount();
    m_logon->insertRow(row);
    m_logon->setItem(row, 0, new QTableWidgetItem(expect));
    auto* re = new QTableWidgetItem;
    re->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
    re->setCheckState(regex ? Qt::Checked : Qt::Unchecked);
    m_logon->setItem(row, 1, re);
    auto* spin = new QDoubleSpinBox(m_logon);
    spin->setRange(0.1, 600.0);
    spin->setDecimals(1);
    spin->setValue(timeoutSeconds);
    m_logon->setCellWidget(row, 2, spin);
    auto* combo = new QComboBox(m_logon);
    combo->addItem(tr("Text"));
    combo->addItem(tr("Saved secret"));
    combo->setCurrentIndex(kind);
    m_logon->setCellWidget(row, 3, combo);
    auto* textItem = new QTableWidgetItem(kind == 1 ? QString() : text);
    m_logon->setItem(row, 4, textItem);
    auto* en = new QTableWidgetItem;
    en->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
    en->setCheckState(enter ? Qt::Checked : Qt::Unchecked);
    m_logon->setItem(row, 5, en);
    connect(spin, &QDoubleSpinBox::valueChanged, this, &SessionEditorDialog::markDirty);
    connect(combo, &QComboBox::currentIndexChanged, this, [this, combo] {
        // A secret step never keeps text: clear it so nothing typed there can be stored by mistake.
        for (int r = 0; r < m_logon->rowCount(); ++r) {
            if (m_logon->cellWidget(r, 3) == combo && combo->currentIndex() == 1) m_logon->item(r, 4)->setText(QString());
        }
        markDirty();
    });
}

void SessionEditorDialog::addEnvironmentRow(const QString& name, const QString& value, bool unset) {
    const int row = m_env->rowCount();
    m_env->insertRow(row);
    m_env->setItem(row, 0, new QTableWidgetItem(name));
    m_env->setItem(row, 1, new QTableWidgetItem(value));
    auto* check = new QTableWidgetItem;
    check->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
    check->setCheckState(unset ? Qt::Checked : Qt::Unchecked);
    m_env->setItem(row, 2, check);
}

void SessionEditorDialog::load(const SavedSession& s) {
    m_name->setText(q(s.name));
    m_folder->setCurrentIndex(std::max(0, m_folder->findData(s.folderId ? q(*s.folderId) : QString())));
    m_protocol->setCurrentIndex(m_protocol->findData(static_cast<int>(s.protocol)));
    m_profile->setCurrentIndex(std::max(0, m_profile->findData(s.profileId ? q(*s.profileId) : QString())));
    m_enabled->setChecked(s.enabled);
    m_notes->setPlainText(q(s.description));

    m_host->setText(q(s.ssh.host));
    m_port->setValue(s.ssh.port);
    m_user->setText(q(s.ssh.username));
    m_termType->setText(q(s.ssh.terminalType));
    m_hostKeyPolicy->setCurrentIndex(std::max(0, m_hostKeyPolicy->findData(static_cast<int>(s.ssh.hostKeyPolicy))));
    m_connectTimeout->setValue(s.ssh.connectTimeoutSeconds);
    m_keepalive->setChecked(s.ssh.keepaliveEnabled);
    m_keepaliveInterval->setValue(s.ssh.keepaliveIntervalSeconds);
    m_keepaliveCount->setValue(s.ssh.keepaliveCountMax);
    m_sftpStart->setText(q(s.ssh.sftpStartPath));
    m_jumpHosts->setText(q(st::ssh::toProxyJump(s.ssh.jumpChain)));
    m_forwardingAutostart->setChecked(s.ssh.forwardingAutostart);
    m_reconnectMode->setCurrentIndex(std::max(0, m_reconnectMode->findData(static_cast<int>(s.ssh.reconnectMode))));
    m_reconnectAttempts->setValue(s.ssh.reconnectMaxAttempts);
    m_forwardAgent->setChecked(s.ssh.forwardAgent);
    m_startupCommand->setText(q(s.ssh.startupCommand));
    m_sshEnv->setRowCount(0);
    for (const auto& [name, value] : s.ssh.environment) addSshEnvironmentRow(q(name), q(value));
    m_logon->setRowCount(0);
    for (const auto& a : s.ssh.logonActions) {
        addLogonActionRow(q(a.expect), a.regex, a.timeoutMs / 1000.0, a.sendKind == LogonSendKind::SavedSecret ? 1 : 0, q(a.sendText),
                          a.appendEnter);
    }
    m_forwardAgentWarning->setVisible(s.ssh.forwardAgent);
    m_reconnectAttempts->setEnabled(s.ssh.reconnectMode == st::ssh::ReconnectMode::Automatic);
    m_originalJumpChain = s.ssh.jumpChain;
    m_auth->setCurrentIndex(std::max(0, m_auth->findData(static_cast<int>(s.ssh.auth))));
    m_keyFile->setText(q(s.ssh.privateKeyPath));

    m_shell->setCurrentIndex(std::max(0, m_shell->findData(static_cast<int>(s.local.shell))));
    m_executable->setText(q(s.local.executable));
    m_workDirMode->setCurrentIndex(std::max(0, m_workDirMode->findData(static_cast<int>(s.local.workingDirMode))));
    m_workDir->setText(q(s.local.workingDirectory));
    m_env->setRowCount(0);
    for (const auto& e : s.local.environment) {
        addEnvironmentRow(q(e.name), e.value ? q(*e.value) : QString(), !e.value.has_value());
    }

    if (!m_isNew) {
        const auto state = m_manager.secretState(s.id);
        if (state.ok()) {
            switch (state.value()) {
                case SecretState::Present: m_secretState->setText(tr("A secret is saved in the Windows credential store.")); break;
                case SecretState::Missing: m_secretState->setText(tr("A secret was saved but is no longer in the credential store; enter it again to repair.")); break;
                case SecretState::StoreUnavailable: m_secretState->setText(tr("The Windows credential store could not be read.")); break;
                default: m_secretState->setText(tr("No secret is saved; it will be asked for when connecting.")); break;
            }
        }
    } else {
        m_secretState->setText(tr("No secret is saved; it will be asked for when connecting."));
    }

    // Edits to any field mark the dialog dirty.
    for (auto* e : findChildren<QLineEdit*>()) connect(e, &QLineEdit::textChanged, this, &SessionEditorDialog::markDirty);
    for (auto* e : findChildren<QSpinBox*>()) connect(e, &QSpinBox::valueChanged, this, &SessionEditorDialog::markDirty);
    for (auto* e : findChildren<QComboBox*>()) connect(e, &QComboBox::currentIndexChanged, this, &SessionEditorDialog::markDirty);
    for (auto* e : findChildren<QCheckBox*>()) connect(e, &QCheckBox::toggled, this, &SessionEditorDialog::markDirty);
    connect(m_notes, &QPlainTextEdit::textChanged, this, &SessionEditorDialog::markDirty);
    connect(m_env, &QTableWidget::cellChanged, this, &SessionEditorDialog::markDirty);
    updateVisibility();
}

void SessionEditorDialog::markDirty() {
    if (!m_loading) {
        m_dirty = true;
    }
}

void SessionEditorDialog::updateVisibility() {
    const bool ssh = m_protocol->currentData().toInt() == static_cast<int>(Protocol::Ssh);
    m_connectionStack->setCurrentIndex(ssh ? 1 : 0);
    m_authTab->setEnabled(ssh);
    m_logonTab->setEnabled(ssh);
    m_executable->setEnabled(m_shell->currentData().toInt() == static_cast<int>(LocalShellKind::Custom));
    m_workDir->setEnabled(m_workDirMode->currentData().toInt() == static_cast<int>(WorkingDirMode::Configured));
    const auto method = static_cast<SshAuthMethod>(m_auth->currentData().toInt());
    const bool key = method == SshAuthMethod::PublicKey;
    m_keyFile->setEnabled(ssh && key);
    m_browseKey->setEnabled(ssh && key);
    const bool secret = ssh && (method == SshAuthMethod::Automatic || method == SshAuthMethod::Password || key);
    m_secret->setEnabled(secret);
    m_removeSecret->setEnabled(secret && !m_isNew);
    m_secretLabel->setText(key ? tr("Key passphrase") : tr("Password"));
}

SavedSession SessionEditorDialog::collect() const {
    SavedSession s = m_original;
    s.name = u8(m_name->text());
    const QString folder = m_folder->currentData().toString();
    s.folderId = folder.isEmpty() ? std::nullopt : std::optional<Id>(u8(folder));
    s.protocol = static_cast<Protocol>(m_protocol->currentData().toInt());
    const QString profile = m_profile->currentData().toString();
    s.profileId = profile.isEmpty() ? std::nullopt : std::optional<Id>(u8(profile));
    s.enabled = m_enabled->isChecked();
    s.description = u8(m_notes->toPlainText());

    s.ssh.host = u8(m_host->text().trimmed());
    s.ssh.port = m_port->value();
    s.ssh.username = u8(m_user->text().trimmed());
    s.ssh.auth = static_cast<SshAuthMethod>(m_auth->currentData().toInt());
    s.ssh.privateKeyPath = s.ssh.auth == SshAuthMethod::PublicKey ? u8(m_keyFile->text().trimmed()) : std::string();
    s.ssh.hostKeyPolicy = static_cast<KnownHostPolicy>(m_hostKeyPolicy->currentData().toInt());
    s.ssh.terminalType = u8(m_termType->text().trimmed());
    s.ssh.connectTimeoutSeconds = m_connectTimeout->value();
    s.ssh.keepaliveEnabled = m_keepalive->isChecked();
    s.ssh.keepaliveIntervalSeconds = m_keepaliveInterval->value();
    s.ssh.keepaliveCountMax = m_keepaliveCount->value();
    s.ssh.sftpStartPath = u8(m_sftpStart->text().trimmed());
    s.ssh.forwardingAutostart = m_forwardingAutostart->isChecked();
    s.ssh.reconnectMode = static_cast<st::ssh::ReconnectMode>(m_reconnectMode->currentData().toInt());
    s.ssh.reconnectMaxAttempts = m_reconnectAttempts->value();
    s.ssh.forwardAgent = m_forwardAgent->isChecked();
    s.ssh.startupCommand = u8(m_startupCommand->text().trimmed());
    s.ssh.environment.clear();
    for (int r = 0; r < m_sshEnv->rowCount(); ++r) {
        const QString name = m_sshEnv->item(r, 0) ? m_sshEnv->item(r, 0)->text().trimmed() : QString();
        const QString value = m_sshEnv->item(r, 1) ? m_sshEnv->item(r, 1)->text() : QString();
        if (!name.isEmpty()) s.ssh.environment.emplace_back(u8(name), u8(value));
    }
    s.ssh.logonActions.clear();
    for (int r = 0; r < m_logon->rowCount(); ++r) {
        st::sessions::LogonAction a;
        a.expect = u8(m_logon->item(r, 0)->text());
        a.regex = m_logon->item(r, 1)->checkState() == Qt::Checked;
        a.timeoutMs = static_cast<int>(qobject_cast<QDoubleSpinBox*>(m_logon->cellWidget(r, 2))->value() * 1000.0 + 0.5);
        a.sendKind = qobject_cast<QComboBox*>(m_logon->cellWidget(r, 3))->currentIndex() == 1 ? LogonSendKind::SavedSecret
                                                                                               : LogonSendKind::Text;
        a.sendText = a.sendKind == LogonSendKind::Text ? u8(m_logon->item(r, 4)->text()) : std::string();
        a.appendEnter = m_logon->item(r, 5)->checkState() == Qt::Checked;
        s.ssh.logonActions.push_back(std::move(a));
    }
    {
        // Edit the chain as text but keep what the text cannot express (credential references, per-hop authentication)
        // for hops that are unchanged.
        std::vector<st::ssh::JumpHop> hops;
        const std::string text = u8(m_jumpHosts->text().trimmed());
        if (const auto err = st::ssh::parseProxyJump(text, hops, s.ssh.username)) {
            m_jumpError = q(*err);
        } else {
            m_jumpError.clear();
            for (auto& hop : hops) {
                for (const auto& old : m_originalJumpChain) {
                    if (old.host == hop.host && old.port == hop.port && old.username == hop.username) {
                        hop.authMethods = old.authMethods;
                        hop.savedSessionId = old.savedSessionId;
                        hop.credentialRef = old.credentialRef;
                    }
                }
            }
            s.ssh.jumpChain = std::move(hops);
        }
    }

    s.local.shell = static_cast<LocalShellKind>(m_shell->currentData().toInt());
    s.local.executable = s.local.shell == LocalShellKind::Custom ? u8(m_executable->text().trimmed()) : std::string();
    s.local.workingDirMode = static_cast<WorkingDirMode>(m_workDirMode->currentData().toInt());
    s.local.workingDirectory = s.local.workingDirMode == WorkingDirMode::Configured ? u8(m_workDir->text().trimmed()) : std::string();
    s.local.environment.clear();
    for (int row = 0; row < m_env->rowCount(); ++row) {
        const QString name = m_env->item(row, 0) ? m_env->item(row, 0)->text().trimmed() : QString();
        const QString value = m_env->item(row, 1) ? m_env->item(row, 1)->text() : QString();
        const bool unset = m_env->item(row, 2) && m_env->item(row, 2)->checkState() == Qt::Checked;
        if (name.isEmpty() && value.isEmpty()) {
            continue;  // an untouched row
        }
        s.local.environment.push_back({u8(name), unset ? std::nullopt : std::optional<std::string>(u8(value))});
    }
    return s;
}

void SessionEditorDialog::showProblem(const QString& text) {
    m_problem->setText(text);
    m_problem->setVisible(!text.isEmpty());
}

void SessionEditorDialog::accept() {
    showProblem({});
    SavedSession s = collect();
    if (!m_jumpError.isEmpty()) {
        showProblem(tr("Jump hosts: %1").arg(m_jumpError));
        return;
    }
    const auto issues = validate(s, m_manager.validationContext());
    if (hasErrors(issues)) {
        std::vector<Issue> errors;
        for (const auto& i : issues) {
            if (i.severity == Issue::Severity::Error) errors.push_back(i);
        }
        showProblem(q(summarize(errors)));
        return;
    }
    std::vector<Issue> warnings;
    for (const auto& i : issues) {
        if (i.severity == Issue::Severity::Warning) warnings.push_back(i);
    }
    if (!warnings.empty() && !m_confirmWarnings(q(summarize(warnings)))) {
        return;
    }

    auto saved = m_isNew ? m_manager.createSession(s) : m_manager.updateSession(s);
    if (!saved.ok()) {
        showProblem(q(saved.error().message));
        return;
    }
    const Id id = saved.value().id;

    // The secret goes straight to the credential store; the field is cleared right after use.
    QString note;
    if (m_removeSecret->isChecked() && m_removeSecret->isEnabled()) {
        if (auto st = m_manager.clearSecret(id); !st.ok()) {
            note = q(st.error().message);
        }
    } else if (m_secret->isEnabled() && !m_secret->text().isEmpty()) {
        QByteArray bytes = m_secret->text().toUtf8();
        st::security::SecureString secret{std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size()))};
        st::security::secureZero(bytes.data(), static_cast<std::size_t>(bytes.size()));
        m_secret->clear();
        if (auto st = m_manager.setSecret(id, secret); !st.ok()) {
            note = tr("The session was saved, but its password/passphrase could not be stored: %1").arg(q(st.error().message));
        }
    }
    m_savedId = id;
    m_dirty = false;
    if (!note.isEmpty()) {
        QMessageBox::warning(this, tr("Session saved"), note);
    }
    QDialog::accept();
}

void SessionEditorDialog::reject() {
    if (m_dirty && !m_confirmDiscard()) {
        return;
    }
    m_secret->clear();
    QDialog::reject();
}

}  // namespace st::ui

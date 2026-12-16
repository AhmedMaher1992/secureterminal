#include "ui/SessionEditorDialog.h"
#include "ui/SendPacingEditor.h"
#include "ui/AntiIdleEditor.h"

#include "ui/TabMarks.h"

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
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include "conn/SerialPorts.h"
#include "security/SecureString.h"
#include "sessions/SessionManager.h"
#include "sessions/Validation.h"
#include "ui/ThemeColors.h"
#include "ui/SessionBrowser.h"

namespace st::ui {

using namespace st::sessions;

namespace {

// A tab page that scrolls instead of making the dialog taller than a small screen (Phase 12: the editor needed 483
// device-independent pixels of height, a 1366x768 screen at 150 % has 425).
QWidget* scrolled(QWidget* page) {
    auto* area = new QScrollArea;
    area->setWidget(page);
    area->setWidgetResizable(true);
    area->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);  // full size where the screen allows
    area->setFrameShape(QFrame::NoFrame);
    area->setFocusPolicy(Qt::NoFocus);  // the fields inside take focus, not the area
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    return area;
}

std::string u8(const QString& s) { return s.toUtf8().toStdString(); }
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }

}  // namespace

SessionEditorDialog::SessionEditorDialog(SessionManager& manager, SavedSession initial, bool isNew, std::vector<st::shell::ShellInfo> shells,
                                         QWidget* parent, Purpose purpose)
    : QDialog(parent), m_manager(manager), m_original(initial), m_isNew(isNew), m_purpose(purpose), m_shells(std::move(shells)) {
    setWindowTitle(purpose == Purpose::Defaults ? tr("Default Session") : isNew ? tr("New Session") : tr("Edit Session"));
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
    if (auto sets = m_manager.listCredentialSets(); sets.ok()) m_sets = std::move(sets.value());

    auto* tabs = new QTabWidget(this);
    buildGeneralTab(tabs);
    buildConnectionTab(tabs);
    buildAuthTab(tabs);

    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    setTextTone(m_problem, TextTone::Error);
    m_problem->hide();
    m_buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    connect(m_buttons, &QDialogButtonBox::accepted, this, &SessionEditorDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &SessionEditorDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(tabs);
    layout->addWidget(m_problem);
    layout->addWidget(m_buttons);

    if (purpose == Purpose::Defaults) {
        auto* reset = m_buttons->addButton(tr("Use Built-in Values"), QDialogButtonBox::ResetRole);
        connect(reset, &QPushButton::clicked, this, [this] {
            if (const auto status = m_manager.clearDefaultSession(); !status.ok()) {
                showProblem(q(status.error().message));
                return;
            }
            m_dirty = false;
            QDialog::accept();
        });
        hideWhatBelongsToOneSession();
        auto* note = new QLabel(tr("New sessions start with these values. Sessions you already have do not change."), this);
        note->setWordWrap(true);
        layout->insertWidget(0, note);
    }
    load(initial);
    m_loading = false;
    m_dirty = false;

    // Open at the size of the largest page, so that no page scrolls where the screen has room (Phase 12 gallery: the
    // editor opened at the General page's size and the Connection and Logon pages scrolled on a large screen). A
    // smaller screen shrinks it when shown (DialogRules) and the pages scroll.
    QSize pages;
    for (int i = 0; i < tabs->count(); ++i) {
        if (auto* area = qobject_cast<QScrollArea*>(tabs->widget(i)); area != nullptr && area->widget() != nullptr) {
            pages = pages.expandedTo(area->widget()->sizeHint());
        }
    }
    const QSize chrome(40, tabs->tabBar()->sizeHint().height() + m_buttons->sizeHint().height() + 56);
    resize(sizeHint().expandedTo(pages + chrome));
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
    m_protocol->addItem(tr("Telnet (not encrypted)"), static_cast<int>(Protocol::Telnet));
    m_protocol->addItem(tr("Serial (COM port)"), static_cast<int>(Protocol::Serial));
    m_protocol->addItem(tr("Raw TCP (not encrypted)"), static_cast<int>(Protocol::RawTcp));
    m_profile = new QComboBox(page);
    m_profile->addItem(tr("(default profile)"), QString());
    if (auto profiles = m_manager.listProfiles(); profiles.ok()) {
        for (const auto& p : profiles.value()) {
            m_profile->addItem(q(p.name), q(p.id));
        }
    }
    m_tabColor = new QComboBox(page);
    m_tabColor->setObjectName(QStringLiteral("tabColor"));
    for (const TabColor c : kTabColors) m_tabColor->addItem(tabColorIcon(c), tabColorName(c), static_cast<int>(c));
    connect(m_tabColor, &QComboBox::currentIndexChanged, this, [this] { markDirty(); });
    m_enabled = new QCheckBox(tr("Enabled (a disabled session cannot be connected)"), page);
    m_notes = new QPlainTextEdit(page);
    m_notes->setMaximumHeight(90);
    form->addRow(tr("Name"), m_name);
    form->addRow(tr("Folder"), m_folder);
    form->addRow(tr("Protocol"), m_protocol);
    form->addRow(tr("Terminal profile"), m_profile);
    form->addRow(tr("Tab colour"), m_tabColor);
    form->addRow(QString(), m_enabled);
    form->addRow(tr("Notes"), m_notes);
    tabs->addTab(scrolled(page), tr("General"));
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
    m_env->setAccessibleName(tr("Environment variables"));  // Phase 12: no label names it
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
    setTextTone(m_forwardAgentWarning, TextTone::Caution);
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

    auto unencryptedNote = [this](QWidget* page, const QString& what) {
        auto* label = new QLabel(tr("%1 is not encrypted: everything you type and see, including passwords, crosses the network "
                                    "in clear text. Use SSH where the device supports it.").arg(what),
                                 page);
        label->setWordWrap(true);
        setTextTone(label, TextTone::Caution);
        return label;
    };
    auto newlineCombo = [this](QWidget* page) {
        auto* combo = new QComboBox(page);
        combo->addItem(tr("CR (\\r)"), static_cast<int>(NewlineMode::Cr));
        combo->addItem(tr("CR LF (\\r\\n)"), static_cast<int>(NewlineMode::CrLf));
        combo->addItem(tr("LF (\\n)"), static_cast<int>(NewlineMode::Lf));
        return combo;
    };

    // index 2: Telnet
    auto* telnet = new QWidget(this);
    auto* tform = new QFormLayout(telnet);
    m_telnetWarning = unencryptedNote(telnet, tr("Telnet"));
    m_telnetWarning->setObjectName(QStringLiteral("telnetWarning"));
    tform->addRow(m_telnetWarning);
    m_telnetHost = new QLineEdit(telnet);
    m_telnetPort = new QSpinBox(telnet);
    m_telnetPort->setRange(1, 65535);
    m_telnetPort->setValue(23);
    m_telnetTerm = new QLineEdit(QStringLiteral("xterm-256color"), telnet);
    m_telnetTimeout = new QSpinBox(telnet);
    m_telnetTimeout->setRange(1, 600);
    m_telnetTimeout->setSuffix(tr(" s"));
    tform->addRow(tr("Host"), m_telnetHost);
    tform->addRow(tr("Port"), m_telnetPort);
    tform->addRow(tr("Terminal type"), m_telnetTerm);
    tform->addRow(tr("Connection timeout"), m_telnetTimeout);
    m_telnetReconnect = addReconnectRow(telnet, tform);
    auto* telnetLogin = new QLabel(tr("No login is sent automatically: add logon actions (Logon tab) to answer the login prompt."), telnet);
    telnetLogin->setWordWrap(true);
    tform->addRow(telnetLogin);
    m_connectionStack->addWidget(telnet);

    // index 3: Serial
    auto* serial = new QWidget(this);
    auto* cform = new QFormLayout(serial);
    m_serialPort = new QComboBox(serial);
    m_serialPort->setEditable(true);
    // The ports present now, with the driver's name; a port that is not plugged in can still be typed.
    for (const auto& port : st::conn::enumerateSerialPorts()) {
        m_serialPort->addItem(QString::fromStdString(st::conn::describe(port)), QString::fromStdString(port.name));
    }
    m_serialBaud = new QComboBox(serial);
    m_serialBaud->setEditable(true);
    for (int b : {300, 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600}) {
        m_serialBaud->addItem(QString::number(b), b);
    }
    m_serialDataBits = new QComboBox(serial);
    for (int d : {8, 7, 6, 5}) m_serialDataBits->addItem(QString::number(d), d);
    m_serialParity = new QComboBox(serial);
    m_serialParity->addItem(tr("None"), static_cast<int>(SerialParity::None));
    m_serialParity->addItem(tr("Odd"), static_cast<int>(SerialParity::Odd));
    m_serialParity->addItem(tr("Even"), static_cast<int>(SerialParity::Even));
    m_serialParity->addItem(tr("Mark"), static_cast<int>(SerialParity::Mark));
    m_serialParity->addItem(tr("Space"), static_cast<int>(SerialParity::Space));
    m_serialStopBits = new QComboBox(serial);
    m_serialStopBits->addItem(QStringLiteral("1"), static_cast<int>(SerialStopBits::One));
    m_serialStopBits->addItem(QStringLiteral("1.5"), static_cast<int>(SerialStopBits::OnePointFive));
    m_serialStopBits->addItem(QStringLiteral("2"), static_cast<int>(SerialStopBits::Two));
    m_serialFlow = new QComboBox(serial);
    m_serialFlow->addItem(tr("None"), static_cast<int>(SerialFlowControl::None));
    m_serialFlow->addItem(tr("RTS/CTS (hardware)"), static_cast<int>(SerialFlowControl::RtsCts));
    m_serialFlow->addItem(tr("XON/XOFF (software)"), static_cast<int>(SerialFlowControl::XonXoff));
    connect(m_serialFlow, &QComboBox::currentIndexChanged, this, [this] { updateVisibility(); });
    m_serialDtr = new QCheckBox(tr("Raise DTR when the port opens"), serial);
    m_serialRts = new QCheckBox(tr("Raise RTS when the port opens (not with RTS/CTS)"), serial);
    m_serialEcho = new QCheckBox(tr("Local echo"), serial);
    m_serialNewline = newlineCombo(serial);
    m_serialLfCrLf = new QCheckBox(tr("Treat a received LF as CR LF"), serial);
    cform->addRow(tr("Port"), m_serialPort);
    cform->addRow(tr("Baud rate"), m_serialBaud);
    m_serialPort->lineEdit()->setAccessibleName(tr("Port"));  // Phase 13: named for UI Automation
    m_serialBaud->lineEdit()->setAccessibleName(tr("Baud rate"));
    cform->addRow(tr("Data bits"), m_serialDataBits);
    cform->addRow(tr("Parity"), m_serialParity);
    cform->addRow(tr("Stop bits"), m_serialStopBits);
    cform->addRow(tr("Flow control"), m_serialFlow);
    cform->addRow(QString(), m_serialDtr);
    cform->addRow(QString(), m_serialRts);
    cform->addRow(QString(), m_serialEcho);
    cform->addRow(tr("Enter sends"), m_serialNewline);
    cform->addRow(QString(), m_serialLfCrLf);
    m_serialReconnect = addReconnectRow(serial, cform);
    m_connectionStack->addWidget(serial);

    // index 4: Raw TCP
    auto* raw = new QWidget(this);
    auto* rform = new QFormLayout(raw);
    rform->addRow(unencryptedNote(raw, tr("Raw TCP")));
    m_rawHost = new QLineEdit(raw);
    m_rawPort = new QSpinBox(raw);
    m_rawPort->setRange(1, 65535);
    m_rawTimeout = new QSpinBox(raw);
    m_rawTimeout->setRange(1, 600);
    m_rawTimeout->setSuffix(tr(" s"));
    m_rawEcho = new QCheckBox(tr("Local echo"), raw);
    m_rawNewline = newlineCombo(raw);
    m_rawLfCrLf = new QCheckBox(tr("Treat a received LF as CR LF"), raw);
    rform->addRow(tr("Host"), m_rawHost);
    rform->addRow(tr("Port"), m_rawPort);
    rform->addRow(tr("Connection timeout"), m_rawTimeout);
    rform->addRow(QString(), m_rawEcho);
    rform->addRow(tr("Enter sends"), m_rawNewline);
    rform->addRow(QString(), m_rawLfCrLf);
    m_rawReconnect = addReconnectRow(raw, rform);
    m_connectionStack->addWidget(raw);

    tabs->addTab(scrolled(m_connectionStack), tr("Connection"));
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
    m_credentialSet = new QComboBox(m_authTab);
    m_credentialSet->setObjectName(QStringLiteral("credentialSet"));
    m_credentialSet->setToolTip(tr("A user name and a password that several sessions share (Sessions > Credential Sets...)."));
    m_credentialSet->addItem(tr("(none: this session's own)"), QString());
    for (const auto& c : m_sets) m_credentialSet->addItem(q(c.name), q(c.id));
    m_setNote = new QLabel(m_authTab);
    m_setNote->setWordWrap(true);
    connect(m_credentialSet, &QComboBox::currentIndexChanged, this, [this] {
        updateVisibility();
        markDirty();
    });
    auto* note = new QLabel(tr("Saved passwords and passphrases are kept only in the Windows credential store, never in the session database."), m_authTab);
    note->setWordWrap(true);
    form->addRow(tr("Method"), m_auth);
    form->addRow(tr("Private key"), keyRow);
    form->addRow(tr("Credential set"), m_credentialSet);
    form->addRow(QString(), m_setNote);
    setTabOrder(m_browseKey, m_credentialSet);
    setTabOrder(m_credentialSet, m_secret);
    form->addRow(m_secretLabel, m_secret);
    form->addRow(QString(), m_secretState);
    form->addRow(QString(), m_removeSecret);
    form->addRow(note);
    tabs->addTab(scrolled(m_authTab), tr("Authentication"));
    connect(m_auth, &QComboBox::currentIndexChanged, this, [this] {
        updateVisibility();
        markDirty();
    });

    // ---- Logon (SSH): startup command, environment, logon actions
    m_logonTab = new QWidget(this);
    auto* logon = new QVBoxLayout(m_logonTab);
    m_sshOnlyLogon = new QWidget(m_logonTab);
    auto* sshOnly = new QVBoxLayout(m_sshOnlyLogon);
    sshOnly->setContentsMargins(0, 0, 0, 0);
    logon->addWidget(m_sshOnlyLogon);
    auto* cmdForm = new QFormLayout;
    m_startupCommand = new QLineEdit(m_sshOnlyLogon);
    m_startupCommand->setPlaceholderText(tr("empty = the login shell; otherwise this command runs instead (the session ends with it)"));
    cmdForm->addRow(tr("Startup command"), m_startupCommand);
    sshOnly->addLayout(cmdForm);
    sshOnly->addWidget(new QLabel(tr("Environment variables (the server accepts only names listed in its AcceptEnv setting):"), m_sshOnlyLogon));
    m_sshEnv = new QTableWidget(0, 2, m_sshOnlyLogon);
    m_sshEnv->setAccessibleName(tr("Environment variables"));  // Phase 12: no label names it
    m_sshEnv->setObjectName(QStringLiteral("sshEnvironment"));
    m_sshEnv->setHorizontalHeaderLabels({tr("Variable"), tr("Value")});
    m_sshEnv->horizontalHeader()->setStretchLastSection(true);
    sshOnly->addWidget(m_sshEnv);
    auto* envButtons = new QHBoxLayout;
    auto* addEnv = new QPushButton(tr("Add variable"), m_sshOnlyLogon);
    auto* removeEnv = new QPushButton(tr("Remove"), m_sshOnlyLogon);
    envButtons->addWidget(addEnv);
    envButtons->addWidget(removeEnv);
    envButtons->addStretch();
    sshOnly->addLayout(envButtons);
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
    m_logon->setAccessibleName(tr("Logon actions"));  // Phase 12: no label names it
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
    tabs->addTab(scrolled(m_logonTab), tr("Logon"));

    auto* sending = new QWidget(this);
    auto* sendingLayout = new QVBoxLayout(sending);
    auto* sendingNote = new QLabel(tr("For devices that lose characters when text arrives too fast. Applies to what is sent for you: paste, buttons, "
                                      "macros, commands and text files. What you type is never delayed."), sending);
    sendingNote->setWordWrap(true);
    m_sending = new SendPacingEditor(sending);
    connect(m_sending, &SendPacingEditor::changed, this, [this] { markDirty(); });
    sendingLayout->addWidget(sendingNote);
    sendingLayout->addWidget(m_sending);
    auto* idleNote = new QLabel(tr("Against being logged out when nobody types (TMOUT, exec-timeout):"), sending);
    idleNote->setWordWrap(true);
    m_antiIdle = new AntiIdleEditor(sending);
    connect(m_antiIdle, &AntiIdleEditor::changed, this, [this] { markDirty(); });
    sendingLayout->addSpacing(12);
    sendingLayout->addWidget(idleNote);
    sendingLayout->addWidget(m_antiIdle);
    sendingLayout->addStretch(1);
    tabs->addTab(scrolled(sending), tr("Sending"));
}

SessionEditorDialog::ReconnectRow SessionEditorDialog::addReconnectRow(QWidget* page, QFormLayout* form) {
    ReconnectRow row;
    row.mode = new QComboBox(page);
    row.mode->addItem(tr("Off"), static_cast<int>(st::ssh::ReconnectMode::Off));
    row.mode->addItem(tr("Ask"), static_cast<int>(st::ssh::ReconnectMode::Ask));
    row.mode->addItem(tr("Automatic"), static_cast<int>(st::ssh::ReconnectMode::Automatic));
    row.mode->setToolTip(tr("After the connection is lost or closed unexpectedly. A close right after your own input (exit, logout) "
                            "is a normal end and is not retried."));
    row.attempts = new QSpinBox(page);
    row.attempts->setRange(st::ssh::ReconnectSettings::kMinAttempts, st::ssh::ReconnectSettings::kMaxAttempts);
    row.attempts->setSuffix(tr(" attempts"));
    auto* box = new QHBoxLayout;
    box->addWidget(row.mode);
    box->addWidget(row.attempts);
    box->addStretch();
    form->addRow(tr("Reconnect"), box);
    QComboBox* mode = row.mode;
    QSpinBox* attempts = row.attempts;
    connect(mode, &QComboBox::currentIndexChanged, this, [mode, attempts] {
        attempts->setEnabled(mode->currentData().toInt() == static_cast<int>(st::ssh::ReconnectMode::Automatic));
    });
    return row;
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
    spin->setAccessibleName(tr("Timeout (s)"));
    spin->setRange(0.1, 600.0);
    spin->setDecimals(1);
    spin->setValue(timeoutSeconds);
    m_logon->setCellWidget(row, 2, spin);
    auto* combo = new QComboBox(m_logon);
    combo->setAccessibleName(tr("Send"));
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
    m_tabColor->setCurrentIndex(std::max(0, m_tabColor->findData(static_cast<int>(s.tabColor))));
    m_credentialSet->setCurrentIndex(std::max(0, m_credentialSet->findData(s.credentialSetId ? q(*s.credentialSetId) : QString())));
    m_enabled->setChecked(s.enabled);
    m_notes->setPlainText(q(s.description));
    m_sending->setPacing(s.sendPacing);
    m_antiIdle->setValue(s.antiIdle);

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
    for (const auto& a : logonActionsOf(s)) {
        addLogonActionRow(q(a.expect), a.regex, a.timeoutMs / 1000.0, a.sendKind == LogonSendKind::SavedSecret ? 1 : 0, q(a.sendText),
                          a.appendEnter);
    }
    m_forwardAgentWarning->setVisible(s.ssh.forwardAgent);
    m_reconnectAttempts->setEnabled(s.ssh.reconnectMode == st::ssh::ReconnectMode::Automatic);
    m_originalJumpChain = s.ssh.jumpChain;
    m_auth->setCurrentIndex(std::max(0, m_auth->findData(static_cast<int>(s.ssh.auth))));
    m_keyFile->setText(q(s.ssh.privateKeyPath));

    auto setReconnect = [](ReconnectRow& row, st::ssh::ReconnectMode mode, int attempts) {
        row.mode->setCurrentIndex(std::max(0, row.mode->findData(static_cast<int>(mode))));
        row.attempts->setValue(attempts);
        row.attempts->setEnabled(mode == st::ssh::ReconnectMode::Automatic);
    };
    m_telnetHost->setText(q(s.telnet.host));
    m_telnetPort->setValue(s.telnet.port);
    m_telnetTerm->setText(q(s.telnet.terminalType));
    m_telnetTimeout->setValue(s.telnet.connectTimeoutSeconds);
    setReconnect(m_telnetReconnect, s.telnet.reconnectMode, s.telnet.reconnectMaxAttempts);
    m_rawHost->setText(q(s.raw.host));
    m_rawPort->setValue(std::max(1, s.raw.port));
    m_rawTimeout->setValue(s.raw.connectTimeoutSeconds);
    m_rawEcho->setChecked(s.raw.localEcho);
    m_rawNewline->setCurrentIndex(std::max(0, m_rawNewline->findData(static_cast<int>(s.raw.sendNewline))));
    m_rawLfCrLf->setChecked(s.raw.receiveLfAsCrLf);
    setReconnect(m_rawReconnect, s.raw.reconnectMode, s.raw.reconnectMaxAttempts);
    if (!s.serial.port.empty()) {
        if (m_serialPort->findData(q(s.serial.port)) < 0) m_serialPort->addItem(q(s.serial.port), q(s.serial.port));
        m_serialPort->setCurrentIndex(m_serialPort->findData(q(s.serial.port)));
    }
    if (m_serialBaud->findData(s.serial.baudRate) < 0) m_serialBaud->addItem(QString::number(s.serial.baudRate), s.serial.baudRate);
    m_serialBaud->setCurrentIndex(m_serialBaud->findData(s.serial.baudRate));
    m_serialDataBits->setCurrentIndex(std::max(0, m_serialDataBits->findData(s.serial.dataBits)));
    m_serialParity->setCurrentIndex(std::max(0, m_serialParity->findData(static_cast<int>(s.serial.parity))));
    m_serialStopBits->setCurrentIndex(std::max(0, m_serialStopBits->findData(static_cast<int>(s.serial.stopBits))));
    m_serialFlow->setCurrentIndex(std::max(0, m_serialFlow->findData(static_cast<int>(s.serial.flowControl))));
    m_serialDtr->setChecked(s.serial.dtr);
    m_serialRts->setChecked(s.serial.rts);
    m_serialEcho->setChecked(s.serial.localEcho);
    m_serialNewline->setCurrentIndex(std::max(0, m_serialNewline->findData(static_cast<int>(s.serial.sendNewline))));
    m_serialLfCrLf->setChecked(s.serial.receiveLfAsCrLf);
    setReconnect(m_serialReconnect, s.serial.reconnectMode, s.serial.reconnectMaxAttempts);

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
    const auto protocol = static_cast<Protocol>(m_protocol->currentData().toInt());
    const bool ssh = protocol == Protocol::Ssh;
    const bool connection = protocol != Protocol::LocalShell;
    switch (protocol) {
        case Protocol::LocalShell: m_connectionStack->setCurrentIndex(0); break;
        case Protocol::Ssh: m_connectionStack->setCurrentIndex(1); break;
        case Protocol::Telnet: m_connectionStack->setCurrentIndex(2); break;
        case Protocol::Serial: m_connectionStack->setCurrentIndex(3); break;
        case Protocol::RawTcp: m_connectionStack->setCurrentIndex(4); break;
    }
    m_authTab->setEnabled(connection);
    m_logonTab->setEnabled(connection);
    m_sshOnlyLogon->setEnabled(ssh);
    m_serialRts->setEnabled(m_serialFlow->currentData().toInt() != static_cast<int>(SerialFlowControl::RtsCts));
    m_executable->setEnabled(m_shell->currentData().toInt() == static_cast<int>(LocalShellKind::Custom));
    m_workDir->setEnabled(m_workDirMode->currentData().toInt() == static_cast<int>(WorkingDirMode::Configured));
    const auto method = static_cast<SshAuthMethod>(m_auth->currentData().toInt());
    const bool key = method == SshAuthMethod::PublicKey;
    m_keyFile->setEnabled(ssh && key);
    m_browseKey->setEnabled(ssh && key);
    m_auth->setEnabled(ssh);
    // Telnet, raw TCP and serial: the saved password exists only for "saved secret" logon steps.
    const bool secret = (ssh && (method == SshAuthMethod::Automatic || method == SshAuthMethod::Password || key)) || (connection && !ssh);
    const auto set = std::find_if(m_sets.begin(), m_sets.end(), [this](const CredentialSet& c) { return q(c.id) == m_credentialSet->currentData().toString(); });
    const bool usesSet = connection && set != m_sets.end();
    m_credentialSet->setEnabled(connection);
    m_secret->setEnabled(secret && !usesSet);
    m_removeSecret->setEnabled(secret && !m_isNew && !usesSet);
    m_user->setPlaceholderText(usesSet && !set->username.empty() ? tr("from the credential set: %1").arg(q(set->username)) : QString());
    QString note;
    if (usesSet) {
        const bool wantsPassphrase = ssh && key;
        if (secret && wantsPassphrase != (set->kind == CredentialKind::Passphrase)) {
            note = wantsPassphrase ? tr("This set holds a password, but the key file needs a passphrase: its secret is not used here.")
                                   : tr("This set holds a key passphrase, not a password: its secret is not used here.");
        } else if (set->alwaysAsk) {
            note = tr("This set always asks; its secret is never stored.");
        } else if (secret) {
            note = tr("The set's secret is used instead of one of this session.");
        }
        if (ssh && !set->username.empty()) note += (note.isEmpty() ? QString() : QStringLiteral(" ")) + tr("Its user name is used for the connection.");
    }
    m_setNote->setText(note);
    m_setNote->setVisible(!note.isEmpty());
    m_secretState->setVisible(!usesSet && m_purpose == Purpose::Session);
    m_secretLabel->setText(ssh && key ? tr("Key passphrase") : (ssh ? tr("Password") : tr("Password for logon actions")));
}

SavedSession SessionEditorDialog::collect() const {
    SavedSession s = m_original;
    s.name = u8(m_name->text());
    const QString folder = m_folder->currentData().toString();
    s.folderId = folder.isEmpty() ? std::nullopt : std::optional<Id>(u8(folder));
    s.protocol = static_cast<Protocol>(m_protocol->currentData().toInt());
    const QString profile = m_profile->currentData().toString();
    s.profileId = profile.isEmpty() ? std::nullopt : std::optional<Id>(u8(profile));
    s.tabColor = static_cast<TabColor>(m_tabColor->currentData().toInt());
    s.enabled = m_enabled->isChecked();
    s.sendPacing = m_sending->pacing();
    s.antiIdle = m_antiIdle->value();
    s.description = u8(m_notes->toPlainText());
    const QString set = m_credentialSet->currentData().toString();
    s.credentialSetId = set.isEmpty() || s.protocol == Protocol::LocalShell ? std::nullopt : std::optional<Id>(u8(set));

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
    std::vector<st::sessions::LogonAction> actions;
    for (int r = 0; r < m_logon->rowCount(); ++r) {
        st::sessions::LogonAction a;
        a.expect = u8(m_logon->item(r, 0)->text());
        a.regex = m_logon->item(r, 1)->checkState() == Qt::Checked;
        a.timeoutMs = static_cast<int>(qobject_cast<QDoubleSpinBox*>(m_logon->cellWidget(r, 2))->value() * 1000.0 + 0.5);
        a.sendKind = qobject_cast<QComboBox*>(m_logon->cellWidget(r, 3))->currentIndex() == 1 ? LogonSendKind::SavedSecret
                                                                                               : LogonSendKind::Text;
        a.sendText = a.sendKind == LogonSendKind::Text ? u8(m_logon->item(r, 4)->text()) : std::string();
        a.appendEnter = m_logon->item(r, 5)->checkState() == Qt::Checked;
        actions.push_back(std::move(a));
    }
    if (auto* target = mutableLogonActionsOf(s)) *target = std::move(actions);
    auto reconnect = [](const ReconnectRow& row, st::ssh::ReconnectMode& mode, int& attempts) {
        mode = static_cast<st::ssh::ReconnectMode>(row.mode->currentData().toInt());
        attempts = row.attempts->value();
    };
    s.telnet.host = u8(m_telnetHost->text().trimmed());
    s.telnet.port = m_telnetPort->value();
    s.telnet.terminalType = u8(m_telnetTerm->text().trimmed());
    s.telnet.connectTimeoutSeconds = m_telnetTimeout->value();
    reconnect(m_telnetReconnect, s.telnet.reconnectMode, s.telnet.reconnectMaxAttempts);
    s.raw.host = u8(m_rawHost->text().trimmed());
    s.raw.port = m_rawPort->value();
    s.raw.connectTimeoutSeconds = m_rawTimeout->value();
    s.raw.localEcho = m_rawEcho->isChecked();
    s.raw.sendNewline = static_cast<NewlineMode>(m_rawNewline->currentData().toInt());
    s.raw.receiveLfAsCrLf = m_rawLfCrLf->isChecked();
    reconnect(m_rawReconnect, s.raw.reconnectMode, s.raw.reconnectMaxAttempts);
    {
        // A listed entry carries its port name as data ("COM3 - USB Serial Device" -> COM3); typed text is the name.
        const int index = m_serialPort->findText(m_serialPort->currentText());
        const QString name = index >= 0 && !m_serialPort->itemData(index).toString().isEmpty() ? m_serialPort->itemData(index).toString()
                                                                                                : m_serialPort->currentText().trimmed();
        s.serial.port = u8(name.toUpper());
    }
    s.serial.baudRate = m_serialBaud->currentText().trimmed().toInt();
    s.serial.dataBits = m_serialDataBits->currentData().toInt();
    s.serial.parity = static_cast<SerialParity>(m_serialParity->currentData().toInt());
    s.serial.stopBits = static_cast<SerialStopBits>(m_serialStopBits->currentData().toInt());
    s.serial.flowControl = static_cast<SerialFlowControl>(m_serialFlow->currentData().toInt());
    s.serial.dtr = m_serialDtr->isChecked();
    s.serial.rts = m_serialRts->isChecked();
    s.serial.localEcho = m_serialEcho->isChecked();
    s.serial.sendNewline = static_cast<NewlineMode>(m_serialNewline->currentData().toInt());
    s.serial.receiveLfAsCrLf = m_serialLfCrLf->isChecked();
    reconnect(m_serialReconnect, s.serial.reconnectMode, s.serial.reconnectMaxAttempts);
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

void SessionEditorDialog::hideWhatBelongsToOneSession() {
    for (QWidget* field : std::initializer_list<QWidget*>{m_name, m_folder, m_host, m_jumpHosts, m_telnetHost, m_rawHost, m_rawPort, m_serialPort, m_secret,
                                                         m_secretState, m_removeSecret}) {
        if (auto* form = qobject_cast<QFormLayout*>(field->parentWidget()->layout())) form->setRowVisible(field, false);
    }
    m_notes->setMaximumHeight(QWIDGETSIZE_MAX);  // takes the room of the hidden rows, instead of spreading the others
    m_notes->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    if (auto* form = qobject_cast<QFormLayout*>(m_protocol->parentWidget()->layout())) {
        if (auto* label = qobject_cast<QLabel*>(form->labelForField(m_protocol))) label->setText(tr("Show settings for"));
    }
}

void SessionEditorDialog::saveDefaults() {
    SavedSession s = collect();
    s.name.clear();
    s.folderId.reset();
    s.ssh.host.clear();
    s.ssh.jumpChain.clear();
    s.telnet.host.clear();
    s.raw.host.clear();
    s.raw.port = 0;
    s.serial.port.clear();
    // A set is for the SSH sessions; collect() leaves it out while the local shell's settings are shown.
    const QString set = m_credentialSet->currentData().toString();
    s.credentialSetId = set.isEmpty() ? std::nullopt : std::optional<Id>(u8(set));
    if (const auto status = m_manager.setDefaultSession(s); !status.ok()) {
        showProblem(q(status.error().message));
        return;
    }
    m_dirty = false;
    QDialog::accept();
}

void SessionEditorDialog::accept() {
    showProblem({});
    if (m_purpose == Purpose::Defaults) {
        saveDefaults();
        return;
    }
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

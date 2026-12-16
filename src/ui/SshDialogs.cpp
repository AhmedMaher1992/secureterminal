#include "ui/SshDialogs.h"

#include "ui/Question.h"
#include "ui/ThemeColors.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include "conn/SerialPorts.h"
#include "ssh/SshTransport.h"
#include "ssh/SshUri.h"

namespace st::ui {

using namespace st::ssh;

namespace {

enum AuthChoice { Automatic, PasswordOnly, PublicKeyFile, KeyboardInteractiveOnly, AgentOnly };

std::string utf8(const QString& s) { return s.toUtf8().toStdString(); }

}  // namespace

QuickConnectDialog::QuickConnectDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Quick Connect"));
    auto* form = new QFormLayout;
    m_form = form;
    m_kind = new QComboBox(this);
    m_kind->addItem(tr("SSH"), static_cast<int>(Kind::Ssh));
    m_kind->addItem(tr("Telnet (not encrypted)"), static_cast<int>(Kind::Telnet));
    m_kind->addItem(tr("Raw TCP (not encrypted)"), static_cast<int>(Kind::RawTcp));
    m_kind->addItem(tr("Serial (COM port)"), static_cast<int>(Kind::Serial));
    form->addRow(tr("Protocol"), m_kind);
    m_cleartext = new QLabel(tr("Not encrypted: everything typed, including passwords, crosses the network in clear text."), this);
    m_cleartext->setWordWrap(true);
    setTextTone(m_cleartext, TextTone::Caution);
    form->addRow(m_cleartext);
    m_host = new QLineEdit(this);
    m_host->setPlaceholderText(tr("host name, address, or ssh://user@host:port"));
    m_port = new QSpinBox(this);
    m_port->setRange(1, 65535);
    m_port->setValue(22);
    m_user = new QLineEdit(this);
    m_auth = new QComboBox(this);
    m_auth->addItem(tr("Automatic (agent, keyboard-interactive, password)"), Automatic);
    m_auth->addItem(tr("Password"), PasswordOnly);
    m_auth->addItem(tr("Public key file"), PublicKeyFile);
    m_auth->addItem(tr("Keyboard-interactive"), KeyboardInteractiveOnly);
    m_auth->addItem(tr("SSH agent"), AgentOnly);

    m_keyRow = new QWidget(this);
    auto* keyLayout = new QHBoxLayout(m_keyRow);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    m_keyFile = new QLineEdit(m_keyRow);
    auto* browse = new QPushButton(tr("Browse..."), m_keyRow);
    keyLayout->addWidget(m_keyFile);
    keyLayout->addWidget(browse);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Private key file"));
        if (!f.isEmpty()) {
            m_keyFile->setText(f);
        }
    });

    m_hostKeyPolicy = new QComboBox(this);
    m_hostKeyPolicy->addItem(tr("Ask for unknown hosts (recommended)"), static_cast<int>(HostKeyPolicy::Ask));
    m_hostKeyPolicy->addItem(tr("Trust new hosts automatically (changed keys are still rejected)"), static_cast<int>(HostKeyPolicy::AcceptNew));
    m_hostKeyPolicy->addItem(tr("Only connect to known hosts"), static_cast<int>(HostKeyPolicy::Strict));
    m_term = new QLineEdit(QStringLiteral("xterm-256color"), this);

    form->addRow(tr("Host"), m_host);
    form->addRow(tr("Port"), m_port);
    form->addRow(tr("User name"), m_user);
    form->addRow(tr("Authentication"), m_auth);
    form->addRow(tr("Key file"), m_keyRow);
    form->addRow(tr("Host keys"), m_hostKeyPolicy);
    form->addRow(tr("Terminal type"), m_term);
    m_serialPort = new QComboBox(this);
    m_serialPort->setEditable(true);
    for (const auto& port : st::conn::enumerateSerialPorts()) {
        m_serialPort->addItem(QString::fromStdString(st::conn::describe(port)), QString::fromStdString(port.name));
    }
    m_serialBaud = new QComboBox(this);
    m_serialBaud->setEditable(true);
    for (int b : {300, 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600}) m_serialBaud->addItem(QString::number(b));
    m_serialBaud->setCurrentText(QStringLiteral("9600"));
    m_serialFrame = new QComboBox(this);
    for (const char* f : {"8N1", "7E1", "7O1", "8E1", "8O1", "8N2", "7N2"}) m_serialFrame->addItem(QString::fromLatin1(f));
    m_serialFlow = new QComboBox(this);
    m_serialFlow->addItem(tr("None"), static_cast<int>(st::conn::FlowControl::None));
    m_serialFlow->addItem(tr("RTS/CTS"), static_cast<int>(st::conn::FlowControl::RtsCts));
    m_serialFlow->addItem(tr("XON/XOFF"), static_cast<int>(st::conn::FlowControl::XonXoff));
    m_newline = new QComboBox(this);
    m_newline->addItem(tr("CR (\\r)"), static_cast<int>(st::conn::NewlineMode::Cr));
    m_newline->addItem(tr("CR LF (\\r\\n)"), static_cast<int>(st::conn::NewlineMode::CrLf));
    m_newline->addItem(tr("LF (\\n)"), static_cast<int>(st::conn::NewlineMode::Lf));
    m_localEcho = new QCheckBox(tr("Local echo"), this);
    form->addRow(tr("Serial port"), m_serialPort);
    form->addRow(tr("Baud rate"), m_serialBaud);
    // Phase 13: the editable combo boxes' text fields are separate controls for UI Automation; they need the name too.
    m_serialPort->lineEdit()->setAccessibleName(tr("Serial port"));
    m_serialBaud->lineEdit()->setAccessibleName(tr("Baud rate"));
    form->addRow(tr("Data/parity/stop"), m_serialFrame);
    form->addRow(tr("Flow control"), m_serialFlow);
    form->addRow(tr("Enter sends"), m_newline);
    form->addRow(QString(), m_localEcho);
    m_placement = new QComboBox(this);
    m_placement->addItem(tr("New tab"), 0);
    m_placement->addItem(tr("Current pane (replaces it)"), 1);
    m_placement->addItem(tr("New pane (split)"), 2);
    form->addRow(tr("Open in"), m_placement);

    auto* note = new QLabel(tr("Passwords and passphrases are requested when needed and are never saved."), this);
    note->setWordWrap(true);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Connect"));
    auto* sftp = buttons->addButton(tr("Open SFTP"), QDialogButtonBox::ActionRole);
    sftp->setObjectName(QStringLiteral("openSftp"));
    connect(m_kind, &QComboBox::currentIndexChanged, sftp, [this, sftp] { sftp->setVisible(kind() == Kind::Ssh); });
    connect(sftp, &QPushButton::clicked, this, [this] {
        if (sessionConfig()) {
            m_sftpRequested = true;
            QDialog::accept();
        }
    });
    auto* saveAs = buttons->addButton(tr("Save As..."), QDialogButtonBox::ActionRole);
    connect(saveAs, &QPushButton::clicked, this, [this] {
        if (currentValid()) {
            m_saveRequested = true;
            QDialog::accept();
        }
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(note);
    layout->addWidget(buttons);

    const auto updateKeyRow = [this] { m_keyRow->setEnabled(m_auth->currentData().toInt() == PublicKeyFile); };
    connect(m_auth, &QComboBox::currentIndexChanged, this, updateKeyRow);
    updateKeyRow();
    connect(m_kind, &QComboBox::currentIndexChanged, this, [this] { updateRows(); });
    updateRows();
    setMinimumWidth(480);
}

QuickConnectDialog::Kind QuickConnectDialog::kind() const { return static_cast<Kind>(m_kind->currentData().toInt()); }

void QuickConnectDialog::setKind(Kind kind) { m_kind->setCurrentIndex(m_kind->findData(static_cast<int>(kind))); }

void QuickConnectDialog::updateRows() {
    const Kind k = kind();
    const bool net = k != Kind::Serial;
    const bool ssh = k == Kind::Ssh;
    const bool raw = k == Kind::RawTcp || k == Kind::Serial;
    m_form->setRowVisible(m_cleartext, k == Kind::Telnet || k == Kind::RawTcp);
    m_form->setRowVisible(m_host, net);
    m_form->setRowVisible(m_port, net);
    for (QWidget* w : {static_cast<QWidget*>(m_user), static_cast<QWidget*>(m_auth), m_keyRow, static_cast<QWidget*>(m_hostKeyPolicy)}) {
        m_form->setRowVisible(w, ssh);
    }
    m_form->setRowVisible(m_term, ssh || k == Kind::Telnet);
    for (QWidget* w : {m_serialPort, m_serialBaud, m_serialFrame, m_serialFlow}) m_form->setRowVisible(w, k == Kind::Serial);
    m_form->setRowVisible(m_newline, raw);
    m_form->setRowVisible(m_localEcho, raw);
    // The usual port of the protocol, unless the user already chose another one.
    if (k == Kind::Ssh && m_port->value() == 23) m_port->setValue(22);
    if (k == Kind::Telnet && m_port->value() == 22) m_port->setValue(23);
    m_host->setPlaceholderText(ssh ? tr("host name, address, or ssh://user@host:port") : tr("host name or address"));
}

bool QuickConnectDialog::currentValid() const {
    switch (kind()) {
        case Kind::Ssh: return sessionConfig().has_value();
        case Kind::Telnet: return telnetConfig().has_value();
        case Kind::RawTcp: return rawConfig().has_value();
        case Kind::Serial: return serialConfig().has_value();
    }
    return false;
}

std::optional<st::conn::TelnetConfig> QuickConnectDialog::telnetConfig() const {
    st::conn::TelnetConfig c;
    c.endpoint.host = utf8(m_host->text().trimmed());
    c.endpoint.port = static_cast<std::uint16_t>(m_port->value());
    c.terminalType = utf8(m_term->text().trimmed());
    if (const auto problem = st::conn::validate(c.endpoint)) {
        QMessageBox::warning(const_cast<QuickConnectDialog*>(this), tr("Quick Connect"), QString::fromStdString(*problem));
        return std::nullopt;
    }
    return c;
}

std::optional<st::conn::RawTcpConfig> QuickConnectDialog::rawConfig() const {
    st::conn::RawTcpConfig c;
    c.endpoint.host = utf8(m_host->text().trimmed());
    c.endpoint.port = static_cast<std::uint16_t>(m_port->value());
    c.line.localEcho = m_localEcho->isChecked();
    c.line.sendNewline = static_cast<st::conn::NewlineMode>(m_newline->currentData().toInt());
    if (const auto problem = st::conn::validate(c.endpoint)) {
        QMessageBox::warning(const_cast<QuickConnectDialog*>(this), tr("Quick Connect"), QString::fromStdString(*problem));
        return std::nullopt;
    }
    return c;
}

std::optional<st::conn::SerialConfig> QuickConnectDialog::serialConfig() const {
    st::conn::SerialConfig c;
    {
        const int index = m_serialPort->findText(m_serialPort->currentText());
        const QString name = index >= 0 && !m_serialPort->itemData(index).toString().isEmpty() ? m_serialPort->itemData(index).toString()
                                                                                                : m_serialPort->currentText().trimmed();
        c.port = utf8(name.toUpper());
    }
    c.baudRate = m_serialBaud->currentText().trimmed().toUInt();
    const QString frame = m_serialFrame->currentText();  // e.g. "8N1"
    c.dataBits = frame.at(0).digitValue();
    switch (frame.at(1).toLatin1()) {
        case 'E': c.parity = st::conn::Parity::Even; break;
        case 'O': c.parity = st::conn::Parity::Odd; break;
        default: c.parity = st::conn::Parity::None; break;
    }
    c.stopBits = frame.at(2) == QLatin1Char('2') ? st::conn::StopBits::Two : st::conn::StopBits::One;
    c.flowControl = static_cast<st::conn::FlowControl>(m_serialFlow->currentData().toInt());
    c.line.localEcho = m_localEcho->isChecked();
    c.line.sendNewline = static_cast<st::conn::NewlineMode>(m_newline->currentData().toInt());
    if (const auto problem = st::conn::validate(c)) {
        QMessageBox::warning(const_cast<QuickConnectDialog*>(this), tr("Quick Connect"), QString::fromStdString(*problem));
        return std::nullopt;
    }
    return c;
}

bool QuickConnectDialog::setTarget(const QString& text, QString* error) {
    const QString t = text.trimmed();
    if (t.startsWith(QStringLiteral("ssh://"), Qt::CaseInsensitive)) {
        const auto parsed = parseSshUri(utf8(t));
        if (const auto* e = std::get_if<SshUriError>(&parsed)) {
            if (error != nullptr) {
                *error = QString::fromStdString(e->message);
            }
            return false;
        }
        const auto& uri = std::get<SshUri>(parsed);
        m_host->setText(QString::fromStdString(uri.host));
        m_port->setValue(uri.port);
        if (uri.username) {
            m_user->setText(QString::fromStdString(*uri.username));
        }
        return true;
    }
    m_host->setText(t);
    return true;
}

std::optional<SshSessionConfig> QuickConnectDialog::sessionConfig() const {
    QString host = m_host->text().trimmed();
    QString user = m_user->text().trimmed();
    int port = m_port->value();
    if (host.startsWith(QStringLiteral("ssh://"), Qt::CaseInsensitive)) {
        const auto parsed = parseSshUri(utf8(host));
        if (const auto* uri = std::get_if<SshUri>(&parsed)) {
            host = QString::fromStdString(uri->host);
            port = uri->port;
            if (uri->username && user.isEmpty()) {
                user = QString::fromStdString(*uri->username);
            }
        }
    } else if (const int at = host.lastIndexOf(QLatin1Char('@')); at > 0) {
        if (user.isEmpty()) {
            user = host.left(at);
        }
        host = host.mid(at + 1);
    }

    SshSessionConfig c;
    c.host = utf8(host);
    c.port = static_cast<std::uint16_t>(port);
    c.username = utf8(user);
    c.terminalType = utf8(m_term->text().trimmed());
    c.hostKeyPolicy = static_cast<HostKeyPolicy>(m_hostKeyPolicy->currentData().toInt());
    switch (m_auth->currentData().toInt()) {
        case PasswordOnly: c.authMethods = {{AuthMethodKind::Password, {}}}; break;
        case PublicKeyFile: c.authMethods = {{AuthMethodKind::PublicKey, utf8(m_keyFile->text().trimmed())}}; break;
        case KeyboardInteractiveOnly: c.authMethods = {{AuthMethodKind::KeyboardInteractive, {}}}; break;
        case AgentOnly: c.authMethods = {{AuthMethodKind::Agent, {}}}; break;
        default: break;  // Automatic: the defaults of SshSessionConfig
    }
    if (const auto problem = validate(c)) {
        QMessageBox::warning(const_cast<QuickConnectDialog*>(this), tr("Quick Connect"), QString::fromStdString(*problem));
        return std::nullopt;
    }
    return c;
}

int QuickConnectDialog::placement() const { return m_placement->currentData().toInt(); }

void QuickConnectDialog::accept() {
    if (currentValid()) {
        QDialog::accept();
    }
}

// ----------------------------------------------------------------------------------- prompts

SshPromptHandler::SshPromptHandler(SshTransport* transport, DialogParent dialogParent, std::function<void()> held)
    : QObject(transport), m_source(transport), m_parent(std::move(dialogParent)), m_held(std::move(held)) {
    m_answerHostKey = [transport](quint64 id, HostKeyDecision d) { transport->answerHostKey(id, d); };
    m_answerSecret = [transport](quint64 id, std::optional<st::security::SecureString> s) { transport->answerSecret(id, std::move(s)); };
    m_answerKeyboardInteractive = [transport](quint64 id, std::optional<std::vector<st::security::SecureString>> a) {
        transport->answerKeyboardInteractive(id, std::move(a));
    };
    connect(transport, &SshTransport::hostKeyDecisionRequested, this, &SshPromptHandler::onHostKey);
    connect(transport, &SshTransport::passwordRequested, this, &SshPromptHandler::onPassword);
    connect(transport, &SshTransport::passphraseRequested, this, &SshPromptHandler::onPassphrase);
    connect(transport, &SshTransport::keyboardInteractiveRequested, this, &SshPromptHandler::onKeyboardInteractive);
}

SshPromptHandler::SshPromptHandler(st::ssh::QtInteraction* interaction, QObject* owner, DialogParent dialogParent, std::function<void()> held)
    : QObject(owner), m_source(interaction), m_parent(std::move(dialogParent)), m_held(std::move(held)) {
    m_answerHostKey = [interaction](quint64 id, HostKeyDecision d) { interaction->answerHostKey(id, d); };
    m_answerSecret = [interaction](quint64 id, std::optional<st::security::SecureString> s) { interaction->answerSecret(id, std::move(s)); };
    m_answerKeyboardInteractive = [interaction](quint64 id, std::optional<std::vector<st::security::SecureString>> a) {
        interaction->answerKeyboardInteractive(id, std::move(a));
    };
    connect(interaction, &st::ssh::QtInteraction::hostKeyDecisionRequested, this, &SshPromptHandler::onHostKey);
    connect(interaction, &st::ssh::QtInteraction::passwordRequested, this, &SshPromptHandler::onPassword);
    connect(interaction, &st::ssh::QtInteraction::passphraseRequested, this, &SshPromptHandler::onPassphrase);
    connect(interaction, &st::ssh::QtInteraction::keyboardInteractiveRequested, this, &SshPromptHandler::onKeyboardInteractive);
}

QString SshPromptHandler::hostKeyMessage(const HostKeyPrompt& p) {
    const QString where = QStringLiteral("%1:%2").arg(QString::fromStdString(p.host)).arg(p.port);
    const QString key = QStringLiteral("%1 key fingerprint:\n    %2\n    %3")
                            .arg(QString::fromStdString(p.keyType), QString::fromStdString(p.sha256), QString::fromStdString(p.md5));
    if (p.status == st::security::HostKeyMatch::Changed) {
        QString stored;
        for (const auto& f : p.storedFingerprints) {
            stored += QStringLiteral("    %1\n").arg(QString::fromStdString(f));
        }
        return QObject::tr("WARNING: THE HOST KEY FOR %1 HAS CHANGED!\n\n"
                           "Someone could be eavesdropping on this connection (a man-in-the-middle attack), or the "
                           "server's key was legitimately replaced (reinstall, new hardware).\n\n"
                           "Key on record:\n%2\nKey presented now:\n%3\n\n"
                           "Do not continue unless you have verified the new fingerprint with the server's administrator.")
            .arg(where, stored, key);
    }
    return QObject::tr("The authenticity of host %1 cannot be established.\n\n%2\n\n"
                       "Compare the fingerprint with one obtained from the server through a trusted channel before connecting.")
        .arg(where, key);
}

// The worker keeps waiting for an answer it will not get: the owner ends the connection, which wakes it up.
void SshPromptHandler::reportHeld() {
    if (m_source && m_held) m_held();
}

void SshPromptHandler::onHostKey(quint64 id, const HostKeyPrompt& prompt) {
    if (m_source.isNull()) {
        return;
    }
    const bool changed = prompt.status == st::security::HostKeyMatch::Changed;
    QMessageBox box(parentWidget());
    box.setIcon(changed ? QMessageBox::Critical : QMessageBox::Question);
    box.setWindowTitle(changed ? tr("HOST KEY CHANGED") : tr("New host key"));
    box.setText(hostKeyMessage(prompt));
    QPushButton* cancel = box.addButton(changed ? tr("Reject (recommended)") : tr("Cancel"), QMessageBox::RejectRole);
    QPushButton* once = nullptr;
    QPushButton* save = nullptr;
    if (changed) {
        // The dangerous choice is never the default and takes a deliberate click on a differently named button.
        save = box.addButton(tr("Replace the stored key and connect"), QMessageBox::DestructiveRole);
        once = box.addButton(tr("Connect once without saving"), QMessageBox::ActionRole);
    } else {
        once = box.addButton(tr("Connect once"), QMessageBox::ActionRole);
        save = box.addButton(tr("Accept and save"), QMessageBox::AcceptRole);
    }
    box.setDefaultButton(cancel);
    box.setEscapeButton(cancel);
    QPointer<SshPromptHandler> self(this);  // the connection, and this object with it, can end while the question is open
    const bool answered = askUnlessLocked(box, m_parent);
    if (!self) return;
    if (!answered) return reportHeld();
    HostKeyDecision decision = HostKeyDecision::Reject;
    if (box.clickedButton() == once) {
        decision = HostKeyDecision::AcceptOnce;
    } else if (box.clickedButton() == save) {
        decision = changed ? HostKeyDecision::ReplaceAndSave : HostKeyDecision::AcceptAndSave;
    }
    if (m_source) {
        m_answerHostKey(id, decision);
    }
}

namespace {
// Prompts for a secret. The text is moved straight into a SecureString.
std::optional<st::security::SecureString> askSecret(const DialogParent& place, const QString& title, const QString& label, bool echo, bool& held) {
    QInputDialog dialog(place());
    dialog.setWindowTitle(title);
    dialog.setLabelText(label);
    dialog.setTextEchoMode(echo ? QLineEdit::Normal : QLineEdit::Password);
    held = !askUnlessLocked(dialog, place);
    if (held || dialog.result() != QDialog::Accepted) {
        return std::nullopt;
    }
    QByteArray bytes = dialog.textValue().toUtf8();
    st::security::SecureString secret{std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size()))};
    st::security::secureZero(bytes.data(), static_cast<std::size_t>(bytes.size()));
    dialog.setTextValue(QString());
    return secret;
}

// All prompts of one keyboard-interactive round in one dialog (Phase 12: one dialog per prompt showed "Answer both
// prompts" above a single field). Fields of prompts the server marks as not echoed are password fields. The answers
// become SecureStrings and the fields are cleared.
std::optional<std::vector<st::security::SecureString>> askRound(const DialogParent& place, const QString& head, const QStringList& prompts,
                                                                const QList<bool>& echo, bool& held) {
    QDialog dialog(place());
    dialog.setWindowTitle(QCoreApplication::translate("st::ui::SshPromptHandler", "Authentication"));
    auto* layout = new QVBoxLayout(&dialog);
    if (!head.isEmpty()) {
        auto* text = new QLabel(head, &dialog);
        text->setWordWrap(true);
        text->setTextFormat(Qt::PlainText);
        layout->addWidget(text);
    }
    auto* form = new QFormLayout;
    QList<QLineEdit*> fields;
    for (int i = 0; i < prompts.size(); ++i) {
        auto* field = new QLineEdit(&dialog);
        field->setEchoMode(i < echo.size() && echo[i] ? QLineEdit::Normal : QLineEdit::Password);
        auto* label = new QLabel(prompts[i].trimmed(), &dialog);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setBuddy(field);
        form->addRow(label, field);
        fields << field;
    }
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    held = !askUnlessLocked(dialog, place);
    const bool ok = !held && dialog.result() == QDialog::Accepted;
    std::vector<st::security::SecureString> answers;
    for (QLineEdit* field : fields) {
        QByteArray bytes = field->text().toUtf8();
        if (ok) answers.emplace_back(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
        st::security::secureZero(bytes.data(), static_cast<std::size_t>(bytes.size()));
        field->clear();
    }
    if (!ok) return std::nullopt;
    return answers;
}
}  // namespace

void SshPromptHandler::onPassword(quint64 id, const QString& user, const QString& host, bool retry) {
    if (m_source.isNull()) {
        return;
    }
    const QString label = retry ? tr("Wrong password. Password for %1@%2:") : tr("Password for %1@%2:");
    bool held = false;
    QPointer<SshPromptHandler> self(this);
    auto secret = askSecret(m_parent, tr("Password"), label.arg(user, host), false, held);
    if (!self) return;
    if (held) return reportHeld();
    if (m_source) {
        m_answerSecret(id, std::move(secret));
    }
}

void SshPromptHandler::onPassphrase(quint64 id, const QString& keyPath) {
    if (m_source.isNull()) {
        return;
    }
    bool held = false;
    QPointer<SshPromptHandler> self(this);
    auto secret = askSecret(m_parent, tr("Key passphrase"), tr("Passphrase for the private key\n%1:").arg(QDir::toNativeSeparators(keyPath)), false, held);
    if (!self) return;
    if (held) return reportHeld();
    if (m_source) {
        m_answerSecret(id, std::move(secret));
    }
}

void SshPromptHandler::onKeyboardInteractive(quint64 id, const QString& name, const QString& instruction, const QStringList& prompts,
                                             const QList<bool>& echo) {
    if (m_source.isNull()) {
        return;
    }
    const QString head = name.isEmpty() ? instruction : (instruction.isEmpty() ? name : name + QLatin1Char('\n') + instruction);
    bool held = false;
    QPointer<SshPromptHandler> self(this);
    auto answers = askRound(m_parent, head.trimmed(), prompts, echo, held);
    if (!self) return;
    if (held) return reportHeld();
    if (m_source) m_answerKeyboardInteractive(id, std::move(answers));
}

}  // namespace st::ui

#include "ui/SshDialogs.h"

#include <QCheckBox>
#include <QComboBox>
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
    connect(sftp, &QPushButton::clicked, this, [this] {
        if (sessionConfig()) {
            m_sftpRequested = true;
            QDialog::accept();
        }
    });
    auto* saveAs = buttons->addButton(tr("Save As..."), QDialogButtonBox::ActionRole);
    connect(saveAs, &QPushButton::clicked, this, [this] {
        if (sessionConfig()) {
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
    setMinimumWidth(480);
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
    if (sessionConfig()) {
        QDialog::accept();
    }
}

// ----------------------------------------------------------------------------------- prompts

SshPromptHandler::SshPromptHandler(SshTransport* transport, QWidget* dialogParent)
    : QObject(transport), m_source(transport), m_parent(dialogParent) {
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

SshPromptHandler::SshPromptHandler(st::ssh::QtInteraction* interaction, QObject* owner, QWidget* dialogParent)
    : QObject(owner), m_source(interaction), m_parent(dialogParent) {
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

void SshPromptHandler::onHostKey(quint64 id, const HostKeyPrompt& prompt) {
    if (m_source.isNull()) {
        return;
    }
    const bool changed = prompt.status == st::security::HostKeyMatch::Changed;
    QMessageBox box(m_parent);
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
    box.exec();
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
std::optional<st::security::SecureString> askSecret(QWidget* parent, const QString& title, const QString& label, bool echo) {
    QInputDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setLabelText(label);
    dialog.setTextEchoMode(echo ? QLineEdit::Normal : QLineEdit::Password);
    if (dialog.exec() != QDialog::Accepted) {
        return std::nullopt;
    }
    QByteArray bytes = dialog.textValue().toUtf8();
    st::security::SecureString secret{std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size()))};
    st::security::secureZero(bytes.data(), static_cast<std::size_t>(bytes.size()));
    dialog.setTextValue(QString());
    return secret;
}
}  // namespace

void SshPromptHandler::onPassword(quint64 id, const QString& user, const QString& host, bool retry) {
    if (m_source.isNull()) {
        return;
    }
    const QString label = retry ? tr("Wrong password. Password for %1@%2:") : tr("Password for %1@%2:");
    auto secret = askSecret(m_parent, tr("Password"), label.arg(user, host), false);
    if (m_source) {
        m_answerSecret(id, std::move(secret));
    }
}

void SshPromptHandler::onPassphrase(quint64 id, const QString& keyPath) {
    if (m_source.isNull()) {
        return;
    }
    auto secret = askSecret(m_parent, tr("Key passphrase"), tr("Passphrase for the private key\n%1:").arg(keyPath), false);
    if (m_source) {
        m_answerSecret(id, std::move(secret));
    }
}

void SshPromptHandler::onKeyboardInteractive(quint64 id, const QString& name, const QString& instruction, const QStringList& prompts,
                                             const QList<bool>& echo) {
    if (m_source.isNull()) {
        return;
    }
    std::vector<st::security::SecureString> answers;
    bool cancelled = false;
    for (int i = 0; i < prompts.size() && !cancelled; ++i) {
        QString label = prompts[i];
        if (i == 0) {
            const QString head = name.isEmpty() ? instruction : (instruction.isEmpty() ? name : name + QLatin1Char('\n') + instruction);
            if (!head.isEmpty()) {
                label = head + QStringLiteral("\n\n") + label;
            }
        }
        auto answer = askSecret(m_parent, tr("Authentication"), label, i < echo.size() && echo[i]);
        if (!answer) {
            cancelled = true;
        } else {
            answers.push_back(std::move(*answer));
        }
    }
    if (m_source) {
        if (cancelled) {
            m_answerKeyboardInteractive(id, std::nullopt);
        } else {
            m_answerKeyboardInteractive(id, std::move(answers));
        }
    }
}

}  // namespace st::ui

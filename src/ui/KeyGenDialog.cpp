#include "ui/KeyGenDialog.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>
#include <optional>
#include <string>

#include "platform/windows/PrivateFile.h"
#include "security/SecureString.h"
#include "ui/DialogRules.h"
#include "sessions/SessionManager.h"
#include "ssh/KeyGen.h"

namespace st::ui {

using st::ssh::KeyAlgorithm;

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }

QString defaultComment() {
    const QString user = qEnvironmentVariable("USERNAME", QStringLiteral("user"));
    const QString host = qEnvironmentVariable("COMPUTERNAME");
    return host.isEmpty() ? user : user + QLatin1Char('@') + host.toLower();
}

QString sshFolder() { return QDir::home().filePath(QStringLiteral(".ssh")); }
}  // namespace

QString useKeyForSession(st::sessions::SessionManager& manager, const QString& sessionId, const QString& privateKeyPath) {
    auto session = manager.getSession(sessionId.toStdString());
    if (!session.ok()) return q(session.error().message);
    auto s = session.value();
    if (s.protocol != st::sessions::Protocol::Ssh) return QObject::tr("Only SSH sessions use key files.");
    const std::string path = QDir::toNativeSeparators(privateKeyPath).toStdString();
    const bool hadPassphrase = s.credentialRef.has_value() && st::sessions::credentialKindFor(s) == st::sessions::CredentialKind::Passphrase &&
                               s.ssh.privateKeyPath != path;
    s.ssh.auth = st::sessions::SshAuthMethod::PublicKey;
    s.ssh.privateKeyPath = path;
    auto updated = manager.updateSession(s);  // a saved password stops being referenced here (its kind changed)
    if (!updated.ok()) return q(updated.error().message);
    if (hadPassphrase) {
        if (auto cleared = manager.clearSecret(s.id); !cleared.ok()) return q(cleared.error().message);
    }
    return {};
}

/// Everything the worker thread produces. The private key text never leaves the worker: it is written and wiped there.
struct KeyGenDialog::Outcome {
    st::ssh::KeyGenRequest request;
    std::wstring privatePath;
    std::wstring publicPath;
    QString error;
    QString warning;
    QString publicKey;
    QString fingerprint;
    bool encrypted = false;
};

KeyGenDialog::KeyGenDialog(std::vector<std::pair<QString, QString>> sessions, QWidget* parent)
    : QDialog(parent), m_sessions(std::move(sessions)) {
    setWindowTitle(tr("Generate SSH Key"));
    m_hooks.confirmUnencrypted = [this](const QString& text) {
        return QMessageBox::warning(this, tr("Private key without passphrase"), text, QMessageBox::Yes | QMessageBox::No,
                                    QMessageBox::No) == QMessageBox::Yes;
    };
    m_hooks.report = [this](const QString& title, const QString& text) { QMessageBox::warning(this, title, text); };

    m_type = new QComboBox;
    m_type->addItem(tr("Ed25519 (recommended)"), static_cast<int>(KeyAlgorithm::Ed25519));
    m_type->addItem(tr("RSA 3072"), static_cast<int>(KeyAlgorithm::Rsa3072));
    m_type->addItem(tr("RSA 4096"), static_cast<int>(KeyAlgorithm::Rsa4096));
    m_comment = new QLineEdit(defaultComment());
    m_pass = new QLineEdit;
    m_pass->setEchoMode(QLineEdit::Password);
    m_confirm = new QLineEdit;
    m_confirm->setEchoMode(QLineEdit::Password);
    m_noPass = new QCheckBox(tr("Do &not encrypt the private key (not recommended)"));
    m_path = new QLineEdit(QDir::toNativeSeparators(freeKeyPath(sshFolder(), QStringLiteral("id_ed25519"))));
    auto* browseButton = new QPushButton(tr("&Browse..."));
    auto* pathRow = new QHBoxLayout;
    pathRow->addWidget(m_path, 1);
    pathRow->addWidget(browseButton);

    auto* form = new QFormLayout;
    form->addRow(tr("Key &type:"), m_type);
    form->addRow(tr("&Comment:"), m_comment);
    form->addRow(tr("&Passphrase:"), m_pass);
    form->addRow(tr("Con&firm passphrase:"), m_confirm);
    form->addRow(QString(), m_noPass);
    form->addRow(tr("&Save private key as:"), pathRow);
    if (auto* label = qobject_cast<QLabel*>(form->labelForField(pathRow))) label->setBuddy(m_path);

    auto* note = new QLabel(tr("The private key is written in OpenSSH format to a new file that only your Windows account can open; "
                               "the public key goes next to it with \".pub\" added. Existing files are never replaced. "
                               "The passphrase is not stored anywhere."));
    note->setWordWrap(true);
    m_status = new QLabel;
    m_status->setWordWrap(true);

    m_result = new QGroupBox(tr("New key"));
    m_files = new QLabel;
    m_files->setWordWrap(true);
    m_files->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_fingerprintEdit = new QLineEdit;
    m_fingerprintEdit->setReadOnly(true);
    auto* copyFingerprint = new QPushButton(tr("Cop&y Fingerprint"));
    auto* fpRow = new QHBoxLayout;
    fpRow->addWidget(m_fingerprintEdit, 1);
    fpRow->addWidget(copyFingerprint);
    m_publicEdit = new QPlainTextEdit;
    m_publicEdit->setReadOnly(true);
    m_publicEdit->setTabChangesFocus(true);
    m_publicEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_publicEdit->setMaximumHeight(m_publicEdit->fontMetrics().lineSpacing() * 5);
    auto* copyPublic = new QPushButton(tr("Copy Public &Key"));
    auto* pubRow = new QHBoxLayout;
    pubRow->addWidget(m_publicEdit, 1);
    pubRow->addWidget(copyPublic, 0, Qt::AlignTop);
    m_sessionBox = new QComboBox;
    for (const auto& [id, name] : m_sessions) m_sessionBox->addItem(name, id);
    m_install = new QPushButton(tr("&Install on Server..."));
    auto* installRow = new QHBoxLayout;
    installRow->addWidget(m_sessionBox, 1);
    installRow->addWidget(m_install);
    auto* resultForm = new QFormLayout(m_result);
    resultForm->addRow(m_files);
    resultForm->addRow(tr("Fingerprint:"), fpRow);
    resultForm->addRow(tr("Public key:"), pubRow);
    resultForm->addRow(tr("Saved sessi&on:"), installRow);
    if (auto* label = qobject_cast<QLabel*>(resultForm->labelForField(fpRow))) label->setBuddy(m_fingerprintEdit);
    if (auto* label = qobject_cast<QLabel*>(resultForm->labelForField(pubRow))) label->setBuddy(m_publicEdit);
    if (auto* label = qobject_cast<QLabel*>(resultForm->labelForField(installRow))) label->setBuddy(m_sessionBox);
    m_result->setVisible(false);

    m_generate = new QPushButton(tr("&Generate"));
    m_generate->setDefault(true);
    m_close = new QPushButton(tr("Close"));
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(m_status, 1);
    buttons->addWidget(m_generate);
    buttons->addWidget(m_close);

    // The settings and the result scroll on a small screen (Phase 12 dialog checks: with the result shown the dialog
    // needed 431 pixels, a 1366x768 screen at 150 % has 425); the status line and the buttons stay visible.
    auto* area = new QScrollArea(this);
    area->setFrameShape(QFrame::NoFrame);
    area->setFocusPolicy(Qt::NoFocus);
    area->setWidgetResizable(true);
    area->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    auto* content = new QWidget(area);
    auto* contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->addLayout(form);
    contentLayout->addWidget(note);
    contentLayout->addWidget(m_result);
    contentLayout->addStretch();
    area->setWidget(content);
    m_content = content;
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(area, 1);
    layout->addLayout(buttons);

    connect(m_type, &QComboBox::currentIndexChanged, this, &KeyGenDialog::onTypeChanged);
    connect(m_noPass, &QCheckBox::toggled, this, &KeyGenDialog::updateEnabled);
    connect(browseButton, &QPushButton::clicked, this, &KeyGenDialog::browse);
    connect(m_generate, &QPushButton::clicked, this, [this] { generate(); });
    connect(m_close, &QPushButton::clicked, this, &KeyGenDialog::reject);
    connect(copyFingerprint, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(m_fingerprint); });
    connect(copyPublic, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(m_publicKey); });
    connect(m_install, &QPushButton::clicked, this, [this] {
        if (m_sessionBox->currentIndex() < 0 || !hasResult()) return;
        emit installRequested(m_sessionBox->currentData().toString(), m_publicKey, m_writtenPath);
    });
    updateEnabled();
}

KeyGenDialog::~KeyGenDialog() {
    if (m_worker != nullptr) {
        // Only reachable when the parent window is destroyed during generation (Close is refused meanwhile).
        m_worker->wait();
    }
}

QString KeyGenDialog::freeKeyPath(const QString& folder, const QString& baseName) {
    const QDir dir(folder);
    for (int n = 1; n < 1000; ++n) {
        const QString name = n == 1 ? baseName : QStringLiteral("%1_%2").arg(baseName).arg(n);
        const QString path = dir.filePath(name);
        if (!QFileInfo::exists(path) && !QFileInfo::exists(path + QStringLiteral(".pub"))) return path;
    }
    return dir.filePath(baseName);
}

void KeyGenDialog::onTypeChanged() {
    // Follow the type in the default name unless the user typed their own path.
    const QString current = QDir::fromNativeSeparators(m_path->text());
    const QString base = QFileInfo(current).fileName();
    if (base.startsWith(QLatin1String("id_ed25519")) || base.startsWith(QLatin1String("id_rsa"))) {
        const auto algorithm = static_cast<KeyAlgorithm>(m_type->currentData().toInt());
        m_path->setText(QDir::toNativeSeparators(freeKeyPath(QFileInfo(current).path(), QString::fromLatin1(st::ssh::defaultKeyFileName(algorithm)))));
    }
}

void KeyGenDialog::browse() {
    QFileDialog dialog(this, tr("Save private key as"), QFileInfo(QDir::fromNativeSeparators(m_path->text())).path());
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setOption(QFileDialog::DontConfirmOverwrite, true);  // existing files are refused below, never replaced
    dialog.selectFile(QFileInfo(m_path->text()).fileName());
    if (dialog.exec() == QDialog::Accepted && !dialog.selectedFiles().isEmpty()) {
        m_path->setText(QDir::toNativeSeparators(dialog.selectedFiles().constFirst()));
    }
}

void KeyGenDialog::updateEnabled() {
    const bool busy = m_worker != nullptr;
    const bool encrypt = !m_noPass->isChecked();
    m_pass->setEnabled(encrypt && !busy);
    m_confirm->setEnabled(encrypt && !busy);
    m_type->setEnabled(!busy);
    m_comment->setEnabled(!busy);
    m_path->setEnabled(!busy);
    m_noPass->setEnabled(!busy);
    m_generate->setEnabled(!busy);
    m_close->setEnabled(!busy);
    m_install->setEnabled(!busy && hasResult() && m_sessionBox->count() > 0);
    m_sessionBox->setEnabled(m_install->isEnabled());
}

void KeyGenDialog::reject() {
    if (m_worker != nullptr) return;  // generation runs for a few seconds at most; its result must be written or discarded
    QDialog::reject();
}

bool KeyGenDialog::generate() {
    if (m_worker != nullptr) return false;
    const QString path = QDir::fromNativeSeparators(m_path->text().trimmed());
    if (path.isEmpty() || QFileInfo(path).fileName().isEmpty()) {
        m_hooks.report(windowTitle(), tr("Choose where to save the private key."));
        return false;
    }
    const QString pubPath = path + QStringLiteral(".pub");
    for (const QString& p : {path, pubPath}) {
        if (QFileInfo::exists(p)) {
            m_hooks.report(windowTitle(), tr("%1 already exists. Existing keys are never replaced: choose another file name.")
                                              .arg(QDir::toNativeSeparators(p)));
            return false;
        }
    }
    const bool encrypt = !m_noPass->isChecked();
    if (encrypt && m_pass->text().isEmpty()) {
        m_hooks.report(windowTitle(), tr("Enter a passphrase, or choose not to encrypt the private key."));
        return false;
    }
    if (encrypt && m_pass->text() != m_confirm->text()) {
        m_hooks.report(windowTitle(), tr("The passphrases do not match."));
        return false;
    }
    if (!encrypt &&
        !m_hooks.confirmUnencrypted(tr("The private key will be saved without encryption. Anyone who gets a copy of the file "
                                       "(another program running as you, a backup, a synchronised folder) can log in with it.\n\n"
                                       "Save the key without a passphrase?"))) {
        return false;
    }
    const QString folder = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(folder)) {
        m_hooks.report(windowTitle(), tr("The folder %1 could not be created.").arg(QDir::toNativeSeparators(folder)));
        return false;
    }

    auto outcome = std::make_shared<Outcome>();
    outcome->request.algorithm = static_cast<KeyAlgorithm>(m_type->currentData().toInt());
    outcome->request.comment = m_comment->text().toStdString();
    if (encrypt) {
        QByteArray bytes = m_pass->text().toUtf8();
        outcome->request.passphrase = st::security::SecureString(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
        st::security::secureZero(bytes.data(), static_cast<std::size_t>(bytes.size()));
    }
    m_pass->clear();
    m_confirm->clear();
    outcome->privatePath = QDir::toNativeSeparators(path).toStdWString();
    outcome->publicPath = QDir::toNativeSeparators(pubPath).toStdWString();

    m_worker = QThread::create([outcome] {
        auto generated = st::ssh::generateKey(outcome->request);
        outcome->request.passphrase.clear();
        if (std::holds_alternative<std::string>(generated)) {
            outcome->error = q(std::get<std::string>(generated));
            return;
        }
        auto& key = std::get<st::ssh::GeneratedKey>(generated);
        using st::platform::win::NewFileAccess;
        if (auto e = st::platform::win::writeNewFile(outcome->privatePath, key.privateKey.view(), NewFileAccess::UserOnly)) {
            outcome->error = QObject::tr("The private key could not be saved: %1").arg(q(e->describe()));
            return;
        }
        key.privateKey.clear();
        const std::string publicFile = key.publicKey + "\n";
        if (auto e = st::platform::win::writeNewFile(outcome->publicPath, publicFile, NewFileAccess::Inherited)) {
            QFile::remove(QString::fromStdWString(outcome->privatePath));  // created by this call a moment ago
            outcome->error = QObject::tr("The public key could not be saved: %1").arg(q(e->describe()));
            return;
        }
        std::string why;
        if (!st::platform::win::isUserOnlyFile(outcome->privatePath, &why)) {
            outcome->warning = QObject::tr("Check the private key file's permissions: %1.").arg(q(why));
        }
        outcome->publicKey = q(key.publicKey);
        outcome->fingerprint = q(key.fingerprint);
        outcome->encrypted = key.encrypted;
    });
    connect(m_worker, &QThread::finished, this, [this, outcome] {
        m_worker->deleteLater();
        m_worker = nullptr;
        finish(*outcome);
    });
    m_status->setText(tr("Generating %1 key...").arg(QString::fromLatin1(st::ssh::displayName(outcome->request.algorithm))));
    m_result->setVisible(false);
    m_publicKey.clear();
    updateEnabled();
    m_worker->start();
    return true;
}

void KeyGenDialog::finish(Outcome& outcome) {
    if (!outcome.error.isEmpty()) {
        m_status->setText(tr("No key was created."));
        updateEnabled();
        m_hooks.report(windowTitle(), outcome.error);
        emit generationFinished();
        return;
    }
    m_publicKey = outcome.publicKey;
    m_fingerprint = outcome.fingerprint;
    m_writtenPath = QString::fromStdWString(outcome.privatePath);
    m_status->setText(tr("Key created."));
    QString files = tr("Private key: %1 (OpenSSH format, %2; only your account can open it)\nPublic key: %3")
                        .arg(m_writtenPath,
                             outcome.encrypted ? tr("encrypted with your passphrase") : tr("NOT encrypted"),
                             QString::fromStdWString(outcome.publicPath));
    if (outcome.encrypted) {
        // Phase 13: libssh's fixed container is kept; say what it is and how to strengthen it (docs/ssh/keys.md).
        files += tr("\nThe key file is encrypted the way libssh writes it: aes128-cbc with bcrypt, 16 rounds. To make guessing "
                    "the passphrase slower, re-encrypt it with OpenSSH (it then uses aes256-ctr):\nssh-keygen -p -a 100 -f \"%1\"")
                     .arg(m_writtenPath);
    }
    m_files->setText(files);
    m_fingerprintEdit->setText(m_fingerprint);
    m_publicEdit->setPlainText(m_publicKey);
    m_result->setVisible(true);
    // Grow to show the result where the screen allows; a small screen keeps the dialog smaller and the content scrolls.
    if (m_content != nullptr) {
        const int wanted = m_content->sizeHint().height() + m_close->sizeHint().height() + 48;
        if (height() < wanted) resize(std::max(width(), m_content->sizeHint().width() + 40), wanted);
        fitToScreen(this);
    }
    m_path->setText(QDir::toNativeSeparators(freeKeyPath(QFileInfo(QDir::fromNativeSeparators(m_writtenPath)).path(),
                                                         QFileInfo(QDir::fromNativeSeparators(m_writtenPath)).fileName())));
    updateEnabled();
    if (!outcome.warning.isEmpty()) m_hooks.report(windowTitle(), outcome.warning);
    emit generationFinished();
}

}  // namespace st::ui

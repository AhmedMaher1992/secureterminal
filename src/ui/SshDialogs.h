#pragma once

#include <QDialog>

#include "conn/ConnConfig.h"
#include "ui/DialogParent.h"
#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>
#include <optional>
#include <vector>

#include "ssh/SshConfig.h"
#include "ssh/SshInteraction.h"

class QCheckBox;
class QFormLayout;
class QLabel;
class QComboBox;
class QLineEdit;
class QSpinBox;
class QWidget;

namespace st::ssh {
class SshTransport;
class QtInteraction;
}

namespace st::ui {

// "Quick Connect": host, port, user name and authentication method, without a saved session.
class QuickConnectDialog : public QDialog {
    Q_OBJECT
public:
    explicit QuickConnectDialog(QWidget* parent = nullptr);

    // Pre-fills from an ssh:// URI or "user@host[:port]" text; returns false (with a message) when invalid.
    bool setTarget(const QString& text, QString* error = nullptr);

    // The configuration entered, validated. Returns nullopt (and reports it in the dialog) when invalid.
    [[nodiscard]] std::optional<st::ssh::SshSessionConfig> sessionConfig() const;
    // True when the user chose "Save As..." instead of "Connect".
    [[nodiscard]] bool saveRequested() const noexcept { return m_saveRequested; }
    // True when the user chose "Open SFTP" instead of "Connect" (a file browser for this server, no terminal).
    [[nodiscard]] bool sftpRequested() const noexcept { return m_sftpRequested; }
    // Where the connection should open: 0 = new tab, 1 = current pane, 2 = new pane.
    [[nodiscard]] int placement() const;

    // Phase 10: the protocol selector. SSH uses sessionConfig(); the others their own config (validated, nullopt and a
    // message in the dialog when invalid).
    enum class Kind { Ssh, Telnet, RawTcp, Serial };
    [[nodiscard]] Kind kind() const;
    void setKind(Kind kind);
    [[nodiscard]] std::optional<st::conn::TelnetConfig> telnetConfig() const;
    [[nodiscard]] std::optional<st::conn::RawTcpConfig> rawConfig() const;
    [[nodiscard]] std::optional<st::conn::SerialConfig> serialConfig() const;
    QComboBox* kindCombo() const noexcept { return m_kind; }
    QLineEdit* hostEdit() const noexcept { return m_host; }
    QSpinBox* portSpin() const noexcept { return m_port; }
    QComboBox* serialPortCombo() const noexcept { return m_serialPort; }

protected:
    void accept() override;

private:
    void updateRows();
    [[nodiscard]] bool currentValid() const;
    QFormLayout* m_form = nullptr;
    QComboBox* m_kind = nullptr;
    QLabel* m_cleartext = nullptr;
    QComboBox* m_serialPort = nullptr;
    QComboBox* m_serialBaud = nullptr;
    QComboBox* m_serialFrame = nullptr;
    QComboBox* m_serialFlow = nullptr;
    QComboBox* m_newline = nullptr;
    QCheckBox* m_localEcho = nullptr;
    QComboBox* m_placement = nullptr;
    bool m_saveRequested = false;
    bool m_sftpRequested = false;
    QLineEdit* m_host = nullptr;
    QSpinBox* m_port = nullptr;
    QLineEdit* m_user = nullptr;
    QComboBox* m_auth = nullptr;
    QLineEdit* m_keyFile = nullptr;
    QWidget* m_keyRow = nullptr;
    QComboBox* m_hostKeyPolicy = nullptr;
    QLineEdit* m_term = nullptr;
};

// Answers the interactive requests of one SshTransport with modal dialogs (host-key confirmation,
// password, key passphrase, keyboard-interactive prompts). This is the only place that knows both
// the SSH layer and widgets. Secrets are handed to the transport as SecureString and the dialog
// fields are cleared immediately.
class SshPromptHandler : public QObject {
    Q_OBJECT
public:
    /// `held`: a lock kept the question back (docs/security/locking.md). Nothing was answered; the owner ends the attempt and
    /// makes it again after unlocking.
    SshPromptHandler(st::ssh::SshTransport* transport, DialogParent dialogParent, std::function<void()> held);
    // Same dialogs for any other SSH client of the interaction bridge (the SFTP connection); owner controls lifetime.
    SshPromptHandler(st::ssh::QtInteraction* interaction, QObject* owner, DialogParent dialogParent, std::function<void()> held);

    // Text of the host-key warning (exposed for tests).
    [[nodiscard]] static QString hostKeyMessage(const st::ssh::HostKeyPrompt& prompt);

private:
    void onHostKey(quint64 id, const st::ssh::HostKeyPrompt& prompt);
    void onPassword(quint64 id, const QString& user, const QString& host, bool retry);
    void onPassphrase(quint64 id, const QString& keyPath);
    void onKeyboardInteractive(quint64 id, const QString& name, const QString& instruction, const QStringList& prompts,
                               const QList<bool>& echo);

    QPointer<QObject> m_source;
    std::function<void(quint64, st::ssh::HostKeyDecision)> m_answerHostKey;
    std::function<void(quint64, std::optional<st::security::SecureString>)> m_answerSecret;
    std::function<void(quint64, std::optional<std::vector<st::security::SecureString>>)> m_answerKeyboardInteractive;
    DialogParent m_parent;
    std::function<void()> m_held;
    void reportHeld();
    [[nodiscard]] QWidget* parentWidget() const { return m_parent(); }
};

}  // namespace st::ui

#pragma once

#include <QDialog>
#include <QString>
#include <functional>
#include <utility>
#include <vector>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QThread;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Makes `privateKeyPath` the key of saved SSH session `sessionId`: authentication becomes "public key" with that file.
/// A passphrase saved for the session's previous key belongs to that key and is deleted (never offered to the new one);
/// a saved password stays only while the session still uses password authentication. Returns an error sentence, or an
/// empty string on success. (The "use the new key for this session?" step after Install on Server.)
[[nodiscard]] QString useKeyForSession(st::sessions::SessionManager& manager, const QString& sessionId, const QString& privateKeyPath);

/// Tools > Generate SSH Key (Phase 12). Generates an Ed25519 (default) or RSA 3072/4096 key with libssh on a worker
/// thread, writes the private key in OpenSSH format (encrypted with a passphrase unless the user declines after a
/// warning) to a new file only the current user can read, and the public key next to it (.pub). An existing file is
/// never replaced. Afterwards it shows the fingerprint and the public key (with Copy) and can hand the public key to
/// a saved SSH session for installation (installRequested). Passphrases live only in the two fields and in a
/// SecureString while the key is generated; they are never stored, logged or kept after generation.
class KeyGenDialog : public QDialog {
    Q_OBJECT
public:
    struct Hooks {
        /// "The private key will not be encrypted ..." - true continues.
        std::function<bool(const QString& text)> confirmUnencrypted;
        std::function<void(const QString& title, const QString& text)> report;
    };

    /// `sessions`: saved SSH sessions (id, name) the key can be installed on.
    explicit KeyGenDialog(std::vector<std::pair<QString, QString>> sessions, QWidget* parent = nullptr);
    ~KeyGenDialog() override;

    [[nodiscard]] Hooks& hooks() noexcept { return m_hooks; }
    /// The first free "<folder>/id_ed25519", "<folder>/id_ed25519_2", ... (neither the key nor its .pub exists).
    [[nodiscard]] static QString freeKeyPath(const QString& folder, const QString& baseName);

    // For tests and the gallery.
    [[nodiscard]] QComboBox* typeBox() const noexcept { return m_type; }
    [[nodiscard]] QLineEdit* pathEdit() const noexcept { return m_path; }
    [[nodiscard]] QLineEdit* commentEdit() const noexcept { return m_comment; }
    [[nodiscard]] QLineEdit* passphraseEdit() const noexcept { return m_pass; }
    [[nodiscard]] QLineEdit* confirmEdit() const noexcept { return m_confirm; }
    [[nodiscard]] QCheckBox* noPassphraseBox() const noexcept { return m_noPass; }
    [[nodiscard]] bool isGenerating() const noexcept { return m_worker != nullptr; }
    [[nodiscard]] bool hasResult() const noexcept { return !m_publicKey.isEmpty(); }
    [[nodiscard]] const QString& publicKey() const noexcept { return m_publicKey; }
    [[nodiscard]] const QString& fingerprint() const noexcept { return m_fingerprint; }
    [[nodiscard]] const QString& privateKeyPath() const noexcept { return m_writtenPath; }
    /// Starts generation as if Generate was pressed (validation and questions included). False when refused.
    bool generate();

signals:
    /// Generation ended (success or failure); see hasResult().
    void generationFinished();
    /// "Install on server": the user picked a saved session.
    void installRequested(const QString& sessionId, const QString& publicKeyLine, const QString& privateKeyPath);

protected:
    void reject() override;

private:
    struct Outcome;
    void onTypeChanged();
    void browse();
    void finish(Outcome& outcome);
    void updateEnabled();

    Hooks m_hooks;
    std::vector<std::pair<QString, QString>> m_sessions;
    QComboBox* m_type = nullptr;
    QLineEdit* m_path = nullptr;
    QLineEdit* m_comment = nullptr;
    QLineEdit* m_pass = nullptr;
    QLineEdit* m_confirm = nullptr;
    QCheckBox* m_noPass = nullptr;
    QPushButton* m_generate = nullptr;
    QPushButton* m_close = nullptr;
    QLabel* m_status = nullptr;
    QGroupBox* m_result = nullptr;
    QLabel* m_files = nullptr;
    QLineEdit* m_fingerprintEdit = nullptr;
    QPlainTextEdit* m_publicEdit = nullptr;
    QComboBox* m_sessionBox = nullptr;
    QPushButton* m_install = nullptr;
    QThread* m_worker = nullptr;
    QWidget* m_content = nullptr;  // the scrolled settings and result
    QString m_publicKey;
    QString m_fingerprint;
    QString m_writtenPath;
};

}  // namespace st::ui

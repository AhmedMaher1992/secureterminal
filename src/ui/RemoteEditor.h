#pragma once

#include <QByteArray>
#include <QFileSystemWatcher>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "sftp/SftpConnection.h"

namespace st::ui {

/// What to do when the remote file changed since it was downloaded (or last uploaded).
enum class RemoteChangedChoice { Overwrite, KeepRemote };

/// Every outside effect of remote editing goes through these hooks, so tests never start an editor or block on a box.
struct RemoteEditHooks {
    /// Starts the editor on `localFile`; returns an error sentence or an empty string. Default: the program from
    /// Options (or the default text editor) through platform::win::launchEditor (CreateProcessW, no shell).
    std::function<QString(const QString& localFile)> launch;
    /// The remote file is different from the version the local copy started from.
    std::function<RemoteChangedChoice(const QString& remotePath)> remoteChanged;
    std::function<void(const QString& title, const QString& text)> report;
};

/// "Edit" in the SFTP browser (Phase 12): downloads a remote file into a private folder, opens it in a text editor and
/// uploads every saved version back. One instance per SFTP browser; GUI thread only; nothing blocks.
///
/// * The folder is %TEMP%\SecureTerminal-edit-<random> with a user-only protected DACL; every file gets its own
///   numbered subfolder (two remote files with the same name never meet). A lock file held open (no delete sharing,
///   deleted on close) marks the folder as in use; removeStaleFolders() at the next start removes folders whose lock is
///   gone (a crashed run). The folder is removed when the browser closes.
/// * Remote names go through the local name rules (sftp::isSafeLocalFileName): a name Windows cannot hold safely
///   (device names, reserved characters, control characters) is refused, never rewritten.
/// * Saves are noticed with QFileSystemWatcher (the file and its folder, because many editors save by replacing the
///   file) and debounced; an unchanged file (same SHA-256 as the last upload) is not uploaded.
/// * Before every upload the remote file is checked with stat: if its size or modification time differs from the
///   version the local copy is based on, the user decides (remoteChanged). The upload itself is an ordinary SFTP
///   transfer with ConflictPolicy::Overwrite: written to a temporary remote name and renamed over the file (atomically
///   with OpenSSH's posix-rename), keeping the file's permission bits.
/// * A failed upload (lost connection) is kept pending and retried when the browser has a connection again.
class RemoteEditManager : public QObject {
    Q_OBJECT
public:
    explicit RemoteEditManager(QObject* parent = nullptr);
    ~RemoteEditManager() override;

    /// Follows the browser's connection (a reconnect is a new connection object); retries pending uploads when Ready.
    void setConnection(st::sftp::SftpConnection* connection);
    [[nodiscard]] RemoteEditHooks& hooks() noexcept { return m_hooks; }
    /// The program used by the default launch hook (empty: the default text editor).
    void setEditorProgram(const QString& program) { m_editorProgram = program; }
    void setDebounceMs(int ms) { m_debounceMs = ms; }

    /// Starts editing a regular remote file. False (and reported) when its name is not safe locally, the folder cannot
    /// be created or there is no connection. Editing a file that is already open just starts the editor again.
    bool edit(const st::sftp::SftpFileInfo& info, const st::sftp::SftpPath& remote);

    [[nodiscard]] QString folder() const { return m_folder; }
    [[nodiscard]] int count() const noexcept { return static_cast<int>(m_items.size()); }
    /// Local copy of `remote` while it is being edited (empty otherwise).
    [[nodiscard]] QString localPath(const st::sftp::SftpPath& remote) const;
    /// Uploads waiting for a connection or blocked by a failure.
    [[nodiscard]] int pendingUploads() const;
    /// Checks every local copy now (instead of waiting for the watcher and the debounce).
    void checkNow();
    /// Transfers started by this manager (the browser does not resume them on its own: a failed edit upload is
    /// retried here, after the remote-unchanged check).
    [[nodiscard]] bool ownsTransfer(st::sftp::TransferId id) const { return m_ownTransfers.count(id) != 0; }

    /// Removes edit folders left by earlier runs whose lock file is not held by a running instance. Returns how many.
    static int removeStaleFolders();

signals:
    /// Short status lines ("Uploaded notes.txt", "notes.txt was not uploaded: ...").
    void message(const QString& text);
    /// The local copy of `remote` was downloaded and the editor was started.
    void opened(const QString& remotePath, const QString& localPath);
    /// An upload finished: ok, or failed with `error`.
    void uploaded(const QString& remotePath, bool ok, const QString& error);

private:
    enum class Stage { Downloading, StatAfterDownload, Idle, Checking, Uploading, StatAfterUpload, Pending };
    struct Item {
        quint64 id = 0;
        st::sftp::SftpPath remote;
        QString name;
        QString local;
        Stage stage = Stage::Downloading;
        std::uint64_t baseSize = 0;              // the remote version the local copy is based on
        std::optional<std::int64_t> baseModified;
        QByteArray baseHash;                     // SHA-256 of the local copy when it matched the remote version
        QByteArray uploadingHash;                // what the running upload sends
        bool dirtyAgain = false;                 // saved again while checking/uploading
        st::sftp::TransferId transfer = 0;
        st::sftp::RequestId request = 0;
        std::string leftover;                    // remote temporary of an interrupted upload, removed before the retry
        std::unique_ptr<QTimer> debounce;
    };

    bool ensureFolder();
    void bind(st::sftp::SftpConnection* connection);
    void onResult(quint64 request, const st::sftp::SftpOperationResult& result);
    void onTransfer(const st::sftp::TransferProgress& progress);
    void onState(st::sftp::SftpState state);
    void onFileEvent(const QString& path);
    void considerUpload(Item& item);
    void startUpload(Item& item);
    void launch(Item& item);
    void watch(const Item& item);
    Item* byRequest(quint64 request);
    Item* byTransfer(st::sftp::TransferId transfer);
    [[nodiscard]] static QByteArray hashOf(const QString& path);
    void report(const QString& text);

    RemoteEditHooks m_hooks;
    QPointer<st::sftp::SftpConnection> m_connection;
    QMetaObject::Connection m_links[3];
    QString m_folder;
    void* m_lock = nullptr;  // HANDLE of the lock file
    QString m_editorProgram;
    int m_debounceMs = 800;
    quint64 m_next = 0;
    std::map<quint64, Item> m_items;
    std::set<st::sftp::TransferId> m_ownTransfers;
    QFileSystemWatcher m_watcher;
};

}  // namespace st::ui

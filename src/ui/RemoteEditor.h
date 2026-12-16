#pragma once

#include <QByteArray>
#include <QFileSystemWatcher>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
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
    /// The remote file is different from the version the local copy started from. The default shows a modal box; the
    /// caller copes with anything that happens while it is open (Phase 13: the connection ending, the file being
    /// dropped, the browser and this manager being destroyed).
    /// Not asked while the window is locked: the upload waits (docs/security/locking.md).
    std::function<RemoteChangedChoice(const QString& remotePath)> remoteChanged;
    std::function<void(const QString& title, const QString& text)> report;
};

/// A local copy whose content differs from the version last downloaded or uploaded (Phase 13).
struct UnsavedEdit {
    QString server;      // the browser's title (saved session name or user@host)
    QString remotePath;
    QString localPath;
    QString name;
    bool baseKnown = true;  // false: recovered without a manifest, so it is not known whether it was uploaded
};

/// "Edit" in the SFTP browser (Phase 12): downloads a remote file into a private folder, opens it in a text editor and
/// uploads every saved version back. One instance per SFTP browser; GUI thread only; nothing blocks.
///
/// * The folder is %TEMP%\SecureTerminal-edit-<random> with a user-only protected DACL; every file gets its own
///   numbered subfolder (two remote files with the same name never meet). A lock file held open (no delete sharing,
///   deleted on close) marks the folder as in use.
/// * Phase 13: a manifest (edits.json: server label, remote path, local name and SHA-256 of the last version that was
///   downloaded or uploaded; nothing secret) is kept in the folder. A folder is removed only when every copy in it
///   matches that version or the user chose to discard or save the changes. Otherwise it stays, also when the
///   application is closed without asking (shutdown, crash, kill), and the next start offers its files
///   (recoverableEdits()). removeStaleFolders() never follows a junction or link and skips folders of other users.
/// * Remote names go through the local name rules (sftp::isSafeLocalFileName): a name Windows cannot hold safely
///   (device names, reserved characters, control characters) is refused, never rewritten.
/// * Saves are noticed with QFileSystemWatcher (the file and its folder, because many editors save by replacing the
///   file) and debounced; an unchanged file (same SHA-256 as the last upload) is not uploaded.
/// * Before every upload the remote file is checked with stat: if its size or modification time differs from the
///   version the local copy is based on, the user decides (remoteChanged). An answer given while the connection that
///   made the check ended is applied only if a fresh check finds the same remote version; otherwise the user is asked
///   again. The upload itself is an ordinary SFTP transfer with ConflictPolicy::Overwrite: written to a user-only
///   temporary remote name and renamed over the file (atomically with OpenSSH's posix-rename), keeping the file's
///   permission bits.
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
    /// Written into the manifest so recovered files can be told apart (the browser's title; no secrets).
    void setServerLabel(const QString& label);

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

    // ---- Phase 13: changes that were not uploaded
    /// Copies whose content differs from the last downloaded or uploaded version (also while an upload runs).
    [[nodiscard]] QList<UnsavedEdit> unsavedEdits();
    /// True while a check, an upload or a question is under way.
    [[nodiscard]] bool isBusy() const;
    /// Starts an upload of every unsaved copy (the remote-changed question still applies). busyChanged() follows.
    void uploadUnsaved();
    /// Copies every unsaved copy into `folder` (never replacing a file there: "name (2).txt", ...). The copies that were
    /// saved stop being edited. Returns the names that could not be saved (empty: all saved).
    QStringList saveUnsavedCopies(const QString& folder);
    /// Stops editing `remote`: no more uploads; its local copy is deleted. With `discardChanges` false a copy with
    /// unsaved changes is kept (false is returned and nothing changes).
    bool stopEditing(const st::sftp::SftpPath& remote, bool discardChanges);
    /// Stops editing every file, deleting changes that were not uploaded (the user chose "Discard").
    void discardAll();

    /// Removes edit folders left by earlier runs whose lock file is not held by a running instance and which hold no
    /// unsaved changes. Never follows a junction or symbolic link; skips folders the current user does not own.
    /// Returns how many were removed.
    static int removeStaleFolders();
    /// Files in folders of earlier runs (lock not held) that differ from the version they were downloaded or uploaded as
    /// (or, without a manifest, every file). Call after removeStaleFolders().
    [[nodiscard]] static QList<UnsavedEdit> recoverableEdits();
    /// Saves recovered files into `folder` (unique names) and removes their folders when nothing else is left in them.
    /// Returns the names that could not be saved.
    static QStringList saveRecoveredCopies(const QList<UnsavedEdit>& edits, const QString& folder);
    /// Deletes the folders of the given recovered files.
    static void discardRecovered(const QList<UnsavedEdit>& edits);

signals:
    /// Short status lines ("Uploaded notes.txt", "notes.txt was not uploaded: ...").
    void message(const QString& text);
    /// The local copy of `remote` was downloaded and the editor was started.
    void opened(const QString& remotePath, const QString& localPath);
    /// An upload finished: ok, or failed with `error`.
    void uploaded(const QString& remotePath, bool ok, const QString& error);
    /// isBusy() may have changed.
    void busyChanged();

private:
    enum class Stage { Downloading, StatAfterDownload, Idle, Checking, Uploading, StatAfterUpload, Pending };
    struct Answer {  // the user's answer about one remote version, kept across a connection change
        RemoteChangedChoice choice = RemoteChangedChoice::KeepRemote;
        std::uint64_t size = 0;
        std::optional<std::int64_t> modified;
    };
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
        bool asking = false;                     // the remote-changed question is open
        std::optional<Answer> answer;            // given while the connection that made the check ended
        st::sftp::TransferId transfer = 0;
        st::sftp::RequestId request = 0;
        std::string leftover;                    // remote temporary of an interrupted upload, removed before the retry
        std::unique_ptr<QTimer> debounce;
        // Hash cache for unsavedEdits(): the local file's size and time when `cachedHash` was computed.
        qint64 cachedSize = -1;
        qint64 cachedTime = 0;
        QByteArray cachedHash;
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
    void unwatch(const Item& item);
    void removeItem(quint64 id);
    [[nodiscard]] bool hasUnsavedChanges(Item& item);
    void writeManifest();
    Item* byRequest(quint64 request);
    Item* byTransfer(st::sftp::TransferId transfer);
    [[nodiscard]] static QByteArray hashOf(const QString& path);
    void report(const QString& text);

    RemoteEditHooks m_hooks;
    QPointer<st::sftp::SftpConnection> m_connection;
    bool m_waitsForUnlock = false;  // an upload waits because its question could not be asked
    quint64 m_generation = 0;  // counts connection changes (an answer from an older generation is not acted on)
    QMetaObject::Connection m_links[3];
    QString m_folder;
    QString m_serverLabel;
    void* m_lock = nullptr;  // HANDLE of the lock file
    QString m_editorProgram;
    int m_debounceMs = 800;
    quint64 m_next = 0;
    std::map<quint64, Item> m_items;
    std::set<st::sftp::TransferId> m_ownTransfers;
    QFileSystemWatcher m_watcher;
};

}  // namespace st::ui

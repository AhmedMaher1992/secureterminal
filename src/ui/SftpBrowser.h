#pragma once

#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "sftp/SftpConnection.h"
#include "sftp/SftpDirectoryModel.h"
#include "sftp/SftpTransferModel.h"
#include "ui/RemoteEditor.h"

class QLabel;
class QMenu;
class QLineEdit;
class QPushButton;
class QTableView;
class QToolButton;
class QSplitter;

class QMimeData;
struct IDataObject;
namespace st::platform::win {
class VirtualFileData;
}
class QUrl;

namespace st::ui {

/// Every question the browser asks the user goes through one of these hooks, so tests (and future automation) never block on
/// a modal box. The defaults show the usual Qt dialogs.
struct SftpBrowserDialogs {
    std::function<bool(const QString& title, const QString& text, bool destructive)> confirm;
    std::function<std::optional<QString>(const QString& title, const QString& label, const QString& initial)> prompt;
    std::function<void(const QString& title, const QString& text)> report;
    /// A result that is not a problem (a key was installed).
    std::function<void(const QString& title, const QString& text)> inform;
    /// "Install Public Key...": a .pub file; empty cancels.
    std::function<QString()> pickPublicKeyFile;
    std::function<QStringList()> pickUploadFiles;
    std::function<QString()> pickUploadFolder;
    std::function<QString(const QString& title)> pickDownloadFolder;
    /// Called once for a whole batch when some destinations already exist. nullopt cancels the batch.
    std::function<std::optional<st::sftp::ConflictPolicy>(const QStringList& names, bool upload)> resolveConflicts;
};

/// The SFTP browser: path bar, directory table (SftpDirectoryModel), toolbar, transfer table (SftpTransferModel).
/// It owns no connection (the controller does) and knows nothing about SSH or libssh: it asks its SftpConnection to
/// do things and renders what comes back. Everything here runs on the GUI thread and nothing blocks.
class ReconnectBar;
class ReconnectScheduler;

class SftpBrowser : public QWidget {
    Q_OBJECT
public:
    explicit SftpBrowser(QWidget* parent = nullptr);
    ~SftpBrowser() override;

    /// Non-owning. Replaces any previous connection (reconnect) and starts following the new one.
    void setConnection(st::sftp::SftpConnection* connection);
    [[nodiscard]] st::sftp::SftpConnection* connection() const noexcept { return m_connection; }
    /// Directory shown first (absolute remote path); empty = the login directory.
    void setStartPath(const QString& path) { m_startPath = path; }
    /// Automatic reconnect countdown shown above the listing (nullptr hides it).
    void setReconnectScheduler(ReconnectScheduler* scheduler);
    [[nodiscard]] ReconnectBar* reconnectBar() const noexcept { return m_reconnectBar; }
    void setTitle(const QString& title) {
        m_title = title;
        m_editor->setServerLabel(title);  // Phase 13: named in the manifest of edited files
    }
    [[nodiscard]] const QString& title() const noexcept { return m_title; }

    [[nodiscard]] SftpBrowserDialogs& dialogs() noexcept { return m_dialogs; }
    [[nodiscard]] static SftpBrowserDialogs defaultDialogs(QWidget* parent);

    [[nodiscard]] st::sftp::SftpDirectoryModel* directoryModel() const noexcept { return m_dir; }
    [[nodiscard]] st::sftp::SftpTransferModel* transferModel() const noexcept { return m_transfers; }
    [[nodiscard]] QTableView* directoryView() const noexcept { return m_view; }
    [[nodiscard]] QTableView* transferView() const noexcept { return m_transferView; }
    [[nodiscard]] QLineEdit* pathEdit() const noexcept { return m_path; }
    [[nodiscard]] QString overlayText() const;
    [[nodiscard]] QString statusText() const;
    // ---- drag and drop (Phase 9)
    /// Local files and folders dropped from Explorer: uploaded into the current directory (conflicts asked once).
    void dropLocalPaths(const QStringList& paths);
    /// The data a drag of the selection to Explorer offers: "text/uri-list" that downloads the items into a private
    /// temporary folder only when the drop target asks for it, then lists the local copies.
    [[nodiscard]] QMimeData* createDragData();
    /// Windows (Phase 10): a drag of plain files offers Explorer virtual files (descriptors plus streams) so the drop
    /// completes at once and Explorer copies in the background; each file is downloaded into the private temporary
    /// folder when Explorer first asks for its contents. Returns an IDataObject* (reference held by the caller), or
    /// nullptr when the selection holds anything but regular files with safe names (folders use createDragData()).
    [[nodiscard]] IDataObject* createVirtualFileData();
    /// Interrupted transfers waiting for the next connection (resume, Phase 9).
    [[nodiscard]] int pendingResumes() const noexcept { return static_cast<int>(m_pendingResume.size()); }
    [[nodiscard]] bool isReady() const;
    [[nodiscard]] const st::sftp::SftpPath& currentPath() const noexcept { return m_current; }

    // ---- actions (also bound to buttons, context menu and keys)
    void navigate(const st::sftp::SftpPath& path);
    void navigateText(const QString& text);
    void goUp();
    void goHome();
    void refresh();
    void openItem(const QModelIndex& index);
    void uploadFiles(const QStringList& files);
    void uploadFolder(const QString& folder);
    void downloadSelected(const QString& destinationFolder = {});
    void createFolder();
    void renameSelected();
    void deleteSelected();
    void editPermissions();
    void cancelSelectedTransfers();
    void cancelAllTransfers();
    void clearFinishedTransfers();
    /// Phase 12: downloads the selected regular file into a private folder, opens it in the editor and uploads every save
    /// (see RemoteEditManager). False when nothing suitable is selected or it was refused (and reported).
    bool editSelected();
    [[nodiscard]] RemoteEditManager* remoteEditor() const noexcept { return m_editor; }
    /// Phase 12: authorizes `publicKeyLine` for this login (appends it to ~/.ssh/authorized_keys over this connection;
    /// see SftpService::installPublicKey). `done` receives the result; without it the result is shown to the user.
    /// Returns false (and reports why) when the browser is not connected or the line is not a public key.
    bool installPublicKey(const QString& publicKeyLine, std::function<void(const st::sftp::SftpOperationResult&)> done = {});
    /// Asks for a .pub file (dialogs().pickPublicKeyFile) and installs the key in it.
    void installPublicKeyFromFile();
    /// The user-facing sentence for an InstallPublicKey result.
    [[nodiscard]] static QString describeKeyInstall(const st::sftp::SftpOperationResult& result);
    /// The texts of the right-click menu (without shortcut hints), for the user-guide check.
    [[nodiscard]] QStringList contextMenuTexts();

signals:
    void reconnectRequested();
    void statusMessage(const QString& text);

private:
    struct PendingOp {
        QString verb;   // "delete", "rename", ... for messages
        QString name;
    };
    void buildUi();
    void bind(st::sftp::SftpConnection* c);
    void onState(st::sftp::SftpState state);
    void onFinished(const st::sftp::SftpError& error);
    void onChunk(quint64 request, const st::sftp::SftpPath& path, const std::vector<st::sftp::SftpFileInfo>& entries, bool last,
                 const st::sftp::SftpError& error);
    void onResult(quint64 request, const st::sftp::SftpOperationResult& result);
    void onTransfer(const st::sftp::TransferProgress& p);
    void updateEnabled();
    void updateOverlay();
    void updateStatusLine();
    void scheduleRefresh();
    void showContextMenu(const QPoint& pos);
    void fillContextMenu(QMenu& menu, const QModelIndex& index);
    void report(const QString& title, const QString& text);
    [[nodiscard]] std::vector<std::pair<st::sftp::SftpFileInfo, st::sftp::SftpPath>> selection() const;
    [[nodiscard]] std::optional<st::sftp::ConflictPolicy> askConflicts(const QStringList& names, bool upload);
    bool eventFilter(QObject* watched, QEvent* event) override;

    QPointer<st::sftp::SftpConnection> m_connection;
    st::sftp::SftpDirectoryModel* m_dir = nullptr;
    st::sftp::SftpTransferModel* m_transfers = nullptr;
    SftpBrowserDialogs m_dialogs;
    RemoteEditManager* m_editor = nullptr;  // child: its folder is removed with the browser
    QString m_title;
    QString m_startPath;
    st::sftp::SftpPath m_current;       // the directory being shown / loaded
    st::sftp::SftpPath m_good;          // the last directory that listed successfully
    bool m_haveGood = false;
    quint64 m_homeRequest = 0;
    std::map<quint64, PendingOp> m_ops;  // outstanding one-shot requests of user actions
    std::map<quint64, std::function<void(const st::sftp::SftpOperationResult&)>> m_keyInstalls;
    st::sftp::SftpState m_state = st::sftp::SftpState::Created;
    st::sftp::SftpError m_failure;
    QString m_sshProgress;
    bool m_enteredReady = false;
    QTimer m_refreshTimer;

    QLineEdit* m_path = nullptr;
    QToolButton* m_up = nullptr;
    QToolButton* m_refreshButton = nullptr;
    QToolButton* m_home = nullptr;
    QPushButton* m_upload = nullptr;
    QPushButton* m_uploadFolder = nullptr;
    QPushButton* m_download = nullptr;
    QPushButton* m_newFolder = nullptr;
    QPushButton* m_rename = nullptr;
    QPushButton* m_delete = nullptr;
    QPushButton* m_permissions = nullptr;
    QPushButton* m_reconnect = nullptr;
    QPushButton* m_cancelTransfer = nullptr;
    QPushButton* m_cancelAll = nullptr;
    QPushButton* m_clearFinished = nullptr;
    QLabel* m_status = nullptr;
    ReconnectBar* m_reconnectBar = nullptr;
    std::vector<st::sftp::TransferRequest> m_pendingResume;
    QStringList m_dragFolders;  // private temporary folders of drags to Explorer; removed with the browser
    // Virtual-file drags: downloads that feed an Explorer stream, by transfer id.
    struct DragDownload {
        std::shared_ptr<st::platform::win::VirtualFileData> data;
        QString localPath;
    };
    std::map<st::sftp::TransferId, DragDownload> m_dragDownloads;
    void startDragDownload(const st::sftp::SftpFileInfo& info, const st::sftp::SftpPath& remote, const QString& folder,
                           std::shared_ptr<st::platform::win::VirtualFileData> state);
    QString makeDragFolder();
    QList<QUrl> downloadForDrag(const std::vector<std::pair<st::sftp::SftpFileInfo, st::sftp::SftpPath>>& items);  // interrupted transfers, resubmitted on the next Ready
    QLabel* m_overlay = nullptr;
    QTableView* m_view = nullptr;
    QTableView* m_transferView = nullptr;
    QSplitter* m_splitter = nullptr;
};

}  // namespace st::ui

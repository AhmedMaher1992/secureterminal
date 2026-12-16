#include "ui/SftpBrowser.h"

#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QMimeData>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QUrl>
#include <set>

#include <utility>
#include "platform/windows/VirtualFileDrag.h"
#include "ui/Question.h"
#include "ui/ReconnectScheduler.h"

#include <objidl.h>

#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSplitter>
#include <QStyleOptionProgressBar>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QToolButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <algorithm>

#include "common/Logger.h"
#include "ssh/AuthorizedKeys.h"
#include "ui/TransferProgressDelegate.h"

namespace st::ui {

using namespace st::sftp;

namespace {

QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
std::string u8(const QString& s) { return s.toStdString(); }


}  // namespace

SftpBrowserDialogs SftpBrowser::defaultDialogs(QWidget* parent) {
    SftpBrowserDialogs d;
    d.confirm = [parent](const QString& title, const QString& text, bool destructive) {
        QMessageBox box(destructive ? QMessageBox::Warning : QMessageBox::Question, title, text, QMessageBox::NoButton, parent);
        QPushButton* yes = box.addButton(destructive ? QObject::tr("Delete") : QObject::tr("Yes"), QMessageBox::AcceptRole);
        QPushButton* no = box.addButton(QObject::tr("Cancel"), QMessageBox::RejectRole);
        box.setDefaultButton(no);  // the dangerous answer is never the default
        box.setEscapeButton(no);
        box.exec();
        return box.clickedButton() == yes;
    };
    d.prompt = [parent](const QString& title, const QString& label, const QString& initial) -> std::optional<QString> {
        bool ok = false;
        const QString text = QInputDialog::getText(parent, title, label, QLineEdit::Normal, initial, &ok);
        return ok ? std::optional<QString>(text) : std::nullopt;
    };
    d.report = [parent](const QString& title, const QString& text) { QMessageBox::warning(parent, title, text); };
    d.inform = [parent](const QString& title, const QString& text) { QMessageBox::information(parent, title, text); };
    d.pickPublicKeyFile = [parent] {
        return QFileDialog::getOpenFileName(parent, QObject::tr("Install Public Key"), QDir::home().filePath(QStringLiteral(".ssh")),
                                            QObject::tr("Public keys (*.pub);;All files (*)"));
    };
    d.pickUploadFiles = [parent] { return QFileDialog::getOpenFileNames(parent, QObject::tr("Upload files")); };
    d.pickUploadFolder = [parent] { return QFileDialog::getExistingDirectory(parent, QObject::tr("Upload folder")); };
    d.pickDownloadFolder = [parent](const QString& title) { return QFileDialog::getExistingDirectory(parent, title); };
    d.resolveConflicts = [parent](const QStringList& names, bool upload) -> std::optional<ConflictPolicy> {
        QMessageBox box(QMessageBox::Question, QObject::tr("Name conflict"),
                        QObject::tr("%n item(s) already exist at the destination:\n\n%1\n\nWhat should happen to all of them?", nullptr, names.size())
                            .arg(names.mid(0, 8).join(QLatin1Char('\n')) + (names.size() > 8 ? QStringLiteral("\n...") : QString())),
                        QMessageBox::NoButton, parent);
        QPushButton* overwrite = box.addButton(QObject::tr("Overwrite"), QMessageBox::DestructiveRole);
        QPushButton* skip = box.addButton(QObject::tr("Skip"), QMessageBox::ActionRole);
        QPushButton* rename = box.addButton(QObject::tr("Keep both (rename)"), QMessageBox::ActionRole);
        QPushButton* cancel = box.addButton(QObject::tr("Cancel"), QMessageBox::RejectRole);
        box.setDefaultButton(skip);
        box.setEscapeButton(cancel);
        box.exec();
        (void)upload;
        if (box.clickedButton() == overwrite) return ConflictPolicy::Overwrite;
        if (box.clickedButton() == skip) return ConflictPolicy::Skip;
        if (box.clickedButton() == rename) return ConflictPolicy::Rename;
        return std::nullopt;
    };
    return d;
}

SftpBrowser::SftpBrowser(QWidget* parent) : QWidget(parent), m_dir(new SftpDirectoryModel(this)), m_transfers(new SftpTransferModel(this)) {
    m_dialogs = defaultDialogs(this);
    m_editor = new RemoteEditManager(this);
    connect(m_editor, &RemoteEditManager::message, this, &SftpBrowser::statusMessage);
    m_refreshTimer.setSingleShot(true);
    m_refreshTimer.setInterval(300);
    connect(&m_refreshTimer, &QTimer::timeout, this, &SftpBrowser::refresh);
    buildUi();
    updateEnabled();
    updateOverlay();
    updateStatusLine();
}

SftpBrowser::~SftpBrowser() {
    for (auto& [id, drag] : m_dragDownloads) {
        drag.data->setFailed(L"The SFTP browser was closed.");  // Explorer's waiting reads end with a read error
    }
    for (const QString& folder : m_dragFolders) {
        QDir(folder).removeRecursively();  // copies made for drags to Explorer
    }
}

namespace {

// The directory listing: a drag started on selected rows is handed to the browser (startDrag is the hook
// QAbstractItemView calls once the drag distance is exceeded).
class DragTableView final : public QTableView {
public:
    using QTableView::QTableView;
    std::function<void()> onStartDrag;

protected:
    void startDrag(Qt::DropActions) override {
        if (onStartDrag) onStartDrag();
    }
};

// "text/uri-list" produced only when a drop target asks for it: Explorer asks at drop time, so files are downloaded
// then, not when the drag starts.
class LazyFileMimeData final : public QMimeData {
public:
    explicit LazyFileMimeData(std::function<QList<QUrl>()> producer) : m_producer(std::move(producer)) {}
    QStringList formats() const override { return {QStringLiteral("text/uri-list")}; }
    bool hasFormat(const QString& mime) const override { return mime == QLatin1String("text/uri-list"); }

protected:
    QVariant retrieveData(const QString& mime, QMetaType) const override {
        if (mime != QLatin1String("text/uri-list")) return {};
        if (!m_done) {
            m_done = true;
            if (m_producer) m_urls = m_producer();
        }
        QVariantList list;
        for (const QUrl& u : m_urls) list << u;
        return list;
    }

private:
    std::function<QList<QUrl>()> m_producer;
    mutable bool m_done = false;
    mutable QList<QUrl> m_urls;
};

}  // namespace

void SftpBrowser::dropLocalPaths(const QStringList& paths) {
    QStringList files;
    QStringList folders;
    for (const QString& p : paths) {
        const QFileInfo info(p);
        if (info.isSymLink()) continue;  // links are not followed on upload either
        if (info.isDir()) folders << info.absoluteFilePath();
        else if (info.isFile()) files << info.absoluteFilePath();
    }
    if (!files.isEmpty()) uploadFiles(files);
    for (const QString& f : folders) uploadFolder(f);
}

QMimeData* SftpBrowser::createDragData() {
    std::vector<std::pair<SftpFileInfo, SftpPath>> items;
    for (const auto& item : selection()) {
        const bool kind = item.first.type == SftpFileType::Regular || item.first.type == SftpFileType::Directory;
        if (kind && isSafeLocalFileName(item.first.name)) items.push_back(item);
    }
    QPointer<SftpBrowser> self(this);
    return new LazyFileMimeData([self, items]() -> QList<QUrl> { return self ? self->downloadForDrag(items) : QList<QUrl>{}; });
}

QString SftpBrowser::makeDragFolder() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    const QString folder = QDir(base).filePath(QStringLiteral("SecureTerminal-drag-%1").arg(QRandomGenerator::global()->generate64(), 16, 16, QLatin1Char('0')));
    if (!QDir().mkpath(folder)) return {};
    m_dragFolders << folder;
    return folder;
}

IDataObject* SftpBrowser::createVirtualFileData() {
    std::vector<std::pair<SftpFileInfo, SftpPath>> items;
    for (const auto& item : selection()) {
        if (item.first.type != SftpFileType::Regular || !isSafeLocalFileName(item.first.name)) return nullptr;
        items.push_back(item);
    }
    if (items.empty() || !m_connection || !isReady()) return nullptr;
    const QString folder = makeDragFolder();
    if (folder.isEmpty()) return nullptr;
    std::vector<st::platform::win::VirtualFile> files;
    for (const auto& [info, remote] : items) {
        st::platform::win::VirtualFile f;
        f.name = q(info.name).toStdWString();
        f.size = info.hasSize ? info.size : 0;
        f.modifiedUnix = info.modified.value_or(0);
        files.push_back(std::move(f));
    }
    st::platform::win::VirtualFileCallbacks callbacks;
    QPointer<SftpBrowser> self(this);
    std::vector<std::shared_ptr<st::platform::win::VirtualFileData>> states;
    for (const auto& f : files) states.push_back(f.data);
    callbacks.requestFile = [self, items, states, folder](std::size_t index) {
        if (!self) {
            states[index]->setFailed(L"The SFTP browser was closed.");
            return;
        }
        self->startDragDownload(items[index].first, items[index].second, folder, states[index]);
    };
    callbacks.operationEnded = [self](bool ok) {
        if (self) emit self->statusMessage(ok ? tr("Explorer finished copying the dragged files.") : tr("Explorer did not complete the copy."));
    };
    return st::platform::win::createVirtualFileDataObject(std::move(files), std::move(callbacks));
}

void SftpBrowser::startDragDownload(const SftpFileInfo& info, const SftpPath& remote, const QString& folder,
                                    std::shared_ptr<st::platform::win::VirtualFileData> state) {
    if (!m_connection) {
        state->setFailed(L"Not connected.");
        return;
    }
    const QString local = QDir(folder).filePath(q(info.name));
    const TransferId id = m_connection->download(remote, local, false, ConflictPolicy::Overwrite);
    if (id == 0) {
        state->setFailed(L"The download could not be started.");
        return;
    }
    m_dragDownloads[id] = DragDownload{std::move(state), local};
    emit statusMessage(tr("Downloading %1 for Explorer ...").arg(q(info.name)));
}

QList<QUrl> SftpBrowser::downloadForDrag(const std::vector<std::pair<SftpFileInfo, SftpPath>>& items) {
    QList<QUrl> out;
    if (!m_connection || !isReady() || items.empty()) return out;
    const QString folder = makeDragFolder();
    if (folder.isEmpty()) return out;
    std::map<TransferId, QString> pending;
    for (const auto& [info, remote] : items) {
        const QString local = QDir(folder).filePath(q(info.name));
        const TransferId id = m_connection->download(remote, local, info.type == SftpFileType::Directory, ConflictPolicy::Fail);
        if (id != 0) pending.emplace(id, local);
    }
    std::set<TransferId> open;
    for (const auto& [id, path] : pending) open.insert(id);
    QEventLoop loop;
    QStringList ready;
    auto c1 = connect(m_connection, &SftpConnection::transferChanged, &loop, [&](const TransferProgress& p) {
        if (!open.count(p.id) || (p.state != TransferState::Completed && p.state != TransferState::Failed && p.state != TransferState::Cancelled)) {
            return;
        }
        if (p.state == TransferState::Completed) ready << pending[p.id];
        open.erase(p.id);
        if (open.empty()) loop.quit();
    });
    auto c2 = connect(m_connection, &SftpConnection::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(std::chrono::minutes(30), &loop, &QEventLoop::quit);
    emit statusMessage(tr("Preparing %n item(s) for the drop ...", nullptr, static_cast<int>(pending.size())));
    if (!open.empty()) loop.exec();
    disconnect(c1);
    disconnect(c2);
    for (const QString& p : ready) out << QUrl::fromLocalFile(p);
    return out;
}

// ------------------------------------------------------------------------------------------------- UI

void SftpBrowser::setReconnectScheduler(ReconnectScheduler* scheduler) { m_reconnectBar->setScheduler(scheduler); }

void SftpBrowser::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    m_reconnectBar = new ReconnectBar(this);
    root->addWidget(m_reconnectBar);

    auto* top = new QHBoxLayout;
    m_up = new QToolButton(this);
    m_up->setText(tr("Up"));
    m_up->setToolTip(tr("Parent directory (Backspace)"));
    m_home = new QToolButton(this);
    m_home->setText(tr("Home"));
    m_home->setToolTip(tr("Start directory"));
    m_refreshButton = new QToolButton(this);
    m_refreshButton->setText(tr("Refresh"));
    m_refreshButton->setToolTip(tr("Reload the directory (F5)"));
    m_path = new QLineEdit(this);
    m_path->setPlaceholderText(tr("Remote path"));
    m_path->setAccessibleName(tr("Remote path"));  // Phase 13: UI Automation
    m_reconnect = new QPushButton(tr("Reconnect"), this);
    top->addWidget(m_up);
    top->addWidget(m_home);
    top->addWidget(m_refreshButton);
    top->addWidget(new QLabel(tr("Remote path:"), this));
    top->addWidget(m_path, 1);
    top->addWidget(m_reconnect);
    root->addLayout(top);

    auto* actions = new QHBoxLayout;
    m_upload = new QPushButton(tr("Upload files..."), this);
    m_uploadFolder = new QPushButton(tr("Upload folder..."), this);
    m_download = new QPushButton(tr("Download..."), this);
    m_newFolder = new QPushButton(tr("New folder..."), this);
    m_rename = new QPushButton(tr("Rename..."), this);
    m_delete = new QPushButton(tr("Delete..."), this);
    m_permissions = new QPushButton(tr("Permissions..."), this);
    for (QPushButton* b : {m_upload, m_uploadFolder, m_download, m_newFolder, m_rename, m_delete, m_permissions}) {
        actions->addWidget(b);
    }
    actions->addStretch(1);
    root->addLayout(actions);

    m_splitter = new QSplitter(Qt::Vertical, this);
    auto* dragView = new DragTableView(m_splitter);
    dragView->onStartDrag = [this] {
        if (!isReady() || selection().empty()) return;
        if (IDataObject* data = createVirtualFileData()) {  // plain files: Explorer copies them in the background
            st::platform::win::runVirtualFileDrag(data);
            data->Release();
            return;
        }
        auto* drag = new QDrag(m_view);
        drag->setMimeData(createDragData());
        drag->exec(Qt::CopyAction, Qt::CopyAction);
    };
    m_view = dragView;
    m_view->setDragEnabled(true);
    m_view->setDragDropMode(QAbstractItemView::DragDrop);
    m_view->setDefaultDropAction(Qt::CopyAction);
    m_view->viewport()->setAcceptDrops(true);
    m_view->setModel(m_dir);
    m_view->setAccessibleName(tr("Remote files"));  // Phase 13: UI Automation
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_view->setSortingEnabled(true);
    m_view->sortByColumn(SftpDirectoryModel::Name, Qt::AscendingOrder);
    m_view->setShowGrid(false);
    m_view->setAlternatingRowColors(true);
    m_view->verticalHeader()->hide();
    m_view->verticalHeader()->setDefaultSectionSize(22);
    m_view->horizontalHeader()->setStretchLastSection(true);
    m_view->setColumnWidth(SftpDirectoryModel::Name, 280);
    m_view->setColumnWidth(SftpDirectoryModel::Type, 120);
    m_view->setColumnWidth(SftpDirectoryModel::Size, 80);
    m_view->setColumnWidth(SftpDirectoryModel::Modified, 140);
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->installEventFilter(this);
    m_overlay = new QLabel(m_view->viewport());
    m_overlay->setAlignment(Qt::AlignCenter);
    m_overlay->setWordWrap(true);
    m_overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_view->viewport()->installEventFilter(this);

    m_transferView = new QTableView(m_splitter);
    m_transferView->setAccessibleName(tr("Transfers"));  // Phase 13: UI Automation
    m_transferView->setModel(m_transfers);
    m_transferView->setItemDelegate(new TransferProgressDelegate(m_transferView));
    m_transferView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_transferView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_transferView->verticalHeader()->hide();
    m_transferView->horizontalHeader()->setStretchLastSection(true);
    m_transferView->setColumnWidth(SftpTransferModel::Name, 240);
    m_transferView->setColumnWidth(SftpTransferModel::Progress, 150);
    m_transferView->setColumnWidth(SftpTransferModel::Size, 160);
    m_transferView->setColumnWidth(SftpTransferModel::Speed, 90);
    m_transferView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_splitter->addWidget(m_view);
    m_splitter->addWidget(m_transferView);
    m_splitter->setStretchFactor(0, 4);
    m_splitter->setStretchFactor(1, 1);
    root->addWidget(m_splitter, 1);

    auto* bottom = new QHBoxLayout;
    m_status = new QLabel(this);
    m_cancelTransfer = new QPushButton(tr("Cancel transfer"), this);
    m_cancelAll = new QPushButton(tr("Cancel all"), this);
    m_clearFinished = new QPushButton(tr("Clear finished"), this);
    bottom->addWidget(m_status, 1);
    bottom->addWidget(m_cancelTransfer);
    bottom->addWidget(m_cancelAll);
    bottom->addWidget(m_clearFinished);
    root->addLayout(bottom);

    connect(m_up, &QToolButton::clicked, this, &SftpBrowser::goUp);
    connect(m_home, &QToolButton::clicked, this, &SftpBrowser::goHome);
    connect(m_refreshButton, &QToolButton::clicked, this, &SftpBrowser::refresh);
    connect(m_path, &QLineEdit::returnPressed, this, [this] { navigateText(m_path->text()); });
    connect(m_reconnect, &QPushButton::clicked, this, &SftpBrowser::reconnectRequested);
    connect(m_upload, &QPushButton::clicked, this, [this] {
        const QStringList files = m_dialogs.pickUploadFiles ? m_dialogs.pickUploadFiles() : QStringList();
        if (!files.isEmpty()) uploadFiles(files);
    });
    connect(m_uploadFolder, &QPushButton::clicked, this, [this] {
        const QString dir = m_dialogs.pickUploadFolder ? m_dialogs.pickUploadFolder() : QString();
        if (!dir.isEmpty()) uploadFolder(dir);
    });
    connect(m_download, &QPushButton::clicked, this, [this] { downloadSelected(); });
    connect(m_newFolder, &QPushButton::clicked, this, &SftpBrowser::createFolder);
    connect(m_rename, &QPushButton::clicked, this, &SftpBrowser::renameSelected);
    connect(m_delete, &QPushButton::clicked, this, &SftpBrowser::deleteSelected);
    connect(m_permissions, &QPushButton::clicked, this, &SftpBrowser::editPermissions);
    connect(m_cancelTransfer, &QPushButton::clicked, this, &SftpBrowser::cancelSelectedTransfers);
    connect(m_cancelAll, &QPushButton::clicked, this, &SftpBrowser::cancelAllTransfers);
    connect(m_clearFinished, &QPushButton::clicked, this, &SftpBrowser::clearFinishedTransfers);
    connect(m_view, &QTableView::doubleClicked, this, &SftpBrowser::openItem);
    connect(m_view, &QWidget::customContextMenuRequested, this, &SftpBrowser::showContextMenu);
    connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { updateEnabled(); });
    connect(m_transferView->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { updateEnabled(); });
    connect(m_dir, &SftpDirectoryModel::loadingChanged, this, [this] {
        updateOverlay();
        updateEnabled();
        updateStatusLine();
    });
    connect(m_dir, &SftpDirectoryModel::rowsInserted, this, [this] { updateStatusLine(); });
    connect(m_transfers, &SftpTransferModel::rowsInserted, this, [this] { updateEnabled(); updateStatusLine(); });
    connect(m_transfers, &SftpTransferModel::dataChanged, this, [this] { updateEnabled(); updateStatusLine(); });
}

bool SftpBrowser::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_view->viewport() &&
        (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove || event->type() == QEvent::Drop)) {
        auto* e = static_cast<QDropEvent*>(event);
        // Only local files from outside the application (a drag of our own rows is never dropped onto itself).
        const QMimeData* mime = e->mimeData();
        bool local = e->source() == nullptr && mime != nullptr && mime->hasUrls() && isReady();
        QStringList paths;
        if (local) {
            for (const QUrl& u : mime->urls()) {
                if (!u.isLocalFile()) {
                    local = false;
                    break;
                }
                paths << u.toLocalFile();
            }
        }
        if (!local || paths.isEmpty()) {
            e->ignore();
            return true;
        }
        e->setDropAction(Qt::CopyAction);
        e->accept();
        if (event->type() == QEvent::Drop) dropLocalPaths(paths);
        return true;
    }
    if (watched == m_view->viewport() && event->type() == QEvent::Resize) {
        m_overlay->setGeometry(m_view->viewport()->rect().adjusted(20, 40, -20, -20));
    }
    if (watched == m_view && event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        switch (key->key()) {
            case Qt::Key_Backspace: goUp(); return true;
            case Qt::Key_F5: refresh(); return true;
            case Qt::Key_F2: renameSelected(); return true;
            case Qt::Key_Delete: deleteSelected(); return true;
            case Qt::Key_Return:
            case Qt::Key_Enter: openItem(m_view->currentIndex()); return true;
            default: break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

// --------------------------------------------------------------------------------------- connection

void SftpBrowser::setConnection(SftpConnection* c) {
    if (m_connection) {
        disconnect(m_connection, nullptr, this, nullptr);
    }
    m_connection = c;
    m_state = SftpState::Created;
    m_failure = {};
    m_enteredReady = false;
    m_haveGood = false;
    m_ops.clear();
    m_homeRequest = 0;
    m_sshProgress.clear();
    m_dir->clear();
    m_transfers->clear();
    m_editor->setConnection(c);  // edited files follow reconnects; pending uploads resume on Ready
    if (c != nullptr) {
        bind(c);
        m_state = c->state();
    }
    updateEnabled();
    updateOverlay();
    updateStatusLine();
}

void SftpBrowser::bind(SftpConnection* c) {
    connect(c, &SftpConnection::stateChanged, this, &SftpBrowser::onState);
    connect(c, &SftpConnection::finished, this, &SftpBrowser::onFinished);
    connect(c, &SftpConnection::directoryChunk, this, &SftpBrowser::onChunk);
    connect(c, &SftpConnection::operationFinished, this, &SftpBrowser::onResult);
    connect(c, &SftpConnection::transferChanged, this, &SftpBrowser::onTransfer);
    connect(c, &SftpConnection::sshStateChanged, this, [this](st::ssh::SshState s) {
        switch (s) {
            case st::ssh::SshState::Connecting: m_sshProgress = tr("Connecting..."); break;
            case st::ssh::SshState::KeyExchange: m_sshProgress = tr("Negotiating encryption..."); break;
            case st::ssh::SshState::HostKeyVerification: m_sshProgress = tr("Verifying the server's host key..."); break;
            case st::ssh::SshState::Authenticating: m_sshProgress = tr("Authenticating..."); break;
            default: break;
        }
        updateOverlay();
        updateStatusLine();
    });
    connect(c, &SftpConnection::operationRefused, this, [this](const SftpError& e) {
        emit statusMessage(q(e.message));
        updateStatusLine();
    });
    connect(c, &SftpConnection::notice, this, [this](const QString& n) { emit statusMessage(n); });
}

bool SftpBrowser::isReady() const { return acceptsRequests(m_state); }

void SftpBrowser::onState(SftpState state) {
    m_state = state;
    if (state == SftpState::Ready && !m_enteredReady) {
        m_enteredReady = true;
        // Resolve the start directory on the server (the login directory unless one is configured).
        m_homeRequest = m_connection ? m_connection->canonicalize(m_startPath.isEmpty() ? QStringLiteral(".") : m_startPath) : 0;
        if (m_connection && !m_pendingResume.empty()) {
            emit statusMessage(tr("Resuming %n interrupted transfer(s)", nullptr, static_cast<int>(m_pendingResume.size())));
            for (const auto& r : std::exchange(m_pendingResume, {})) {
                (void)m_connection->submit(r);
            }
        }
    }
    updateEnabled();
    updateOverlay();
    updateStatusLine();
}

void SftpBrowser::onFinished(const SftpError& error) {
    m_failure = error;
    m_state = error ? SftpState::Failed : SftpState::Closed;
    m_ops.clear();
    updateEnabled();
    updateOverlay();
    updateStatusLine();
}

// ------------------------------------------------------------------------------------------ navigation

void SftpBrowser::navigate(const SftpPath& path) {
    if (!m_connection || !isReady()) {
        return;
    }
    if (m_dir->loading() && m_dir->requestId() != 0) {
        m_connection->cancelRequest(m_dir->requestId());  // the user moved on; stop the old listing
    }
    const quint64 id = m_connection->list(path);
    if (id == 0) {
        return;
    }
    // The newest navigation wins: a start-directory lookup still in flight must not pull the user back.
    m_homeRequest = 0;
    m_current = path;
    m_dir->beginLoad(path, id);
    m_path->setText(q(path.str()));
    m_view->clearSelection();
    updateOverlay();
    updateEnabled();
}

void SftpBrowser::navigateText(const QString& text) {
    const auto p = SftpPath::parse(u8(text.trimmed()), m_current);
    if (!p) {
        report(tr("Remote path"), tr("\"%1\" is not a valid remote path.").arg(text));
        return;
    }
    navigate(*p);
}

void SftpBrowser::goUp() {
    if (!m_current.isRoot()) {
        navigate(m_current.parent());
    }
}

void SftpBrowser::goHome() {
    if (m_connection && isReady()) {
        m_homeRequest = m_connection->canonicalize(m_startPath.isEmpty() ? QStringLiteral(".") : m_startPath);
    }
}

void SftpBrowser::refresh() {
    if (isReady() && m_haveGood) {
        navigate(m_current);
    }
}

void SftpBrowser::scheduleRefresh() { m_refreshTimer.start(); }

void SftpBrowser::openItem(const QModelIndex& index) {
    if (!index.isValid()) {
        return;
    }
    if (m_dir->isParentRow(index)) {
        goUp();
        return;
    }
    const SftpFileInfo* e = m_dir->entryAt(index);
    if (e == nullptr) {
        return;
    }
    if (e->isNavigable()) {
        if (const auto child = m_current.child(e->name)) {
            navigate(*child);
        }
        return;
    }
    // A file: never opened or executed. Offer to download it.
    if (m_dialogs.confirm && m_dialogs.confirm(tr("Download"), tr("Download \"%1\"?\n\nRemote files are not opened automatically.").arg(q(e->name)), false)) {
        downloadSelected();
    }
}

// ------------------------------------------------------------------------------------------ listing

void SftpBrowser::onChunk(quint64 request, const SftpPath& path, const std::vector<SftpFileInfo>& entries, bool last, const SftpError& error) {
    if (request != m_dir->requestId()) {
        return;  // a listing the user already navigated away from
    }
    m_dir->appendChunk(request, entries, last, error);
    if (last) {
        if (!error) {
            m_good = path;
            m_haveGood = true;
        } else if (error.kind != SftpErrorKind::Cancelled) {
            emit statusMessage(q(error.message));
        }
        updateOverlay();
        updateEnabled();
        updateStatusLine();
    }
}

void SftpBrowser::onResult(quint64 request, const SftpOperationResult& result) {
    if (const auto key = m_keyInstalls.find(request); key != m_keyInstalls.end()) {
        const auto done = std::move(key->second);
        m_keyInstalls.erase(key);
        if (done) {
            done(result);
        } else if (result.error) {
            report(tr("Install Public Key"), describeKeyInstall(result));
        } else if (m_dialogs.inform) {
            whenUnlocked(this, windowOf(this), [this, text = describeKeyInstall(result)] { m_dialogs.inform(tr("Install Public Key"), text); });
        }
        return;
    }
    if (request == m_homeRequest) {
        m_homeRequest = 0;
        if (result.error) {
            report(tr("SFTP"), tr("The start directory could not be opened: %1").arg(q(result.error.message)));
            navigate(SftpPath::root());
        } else if (const auto p = SftpPath::parse(result.text)) {
            navigate(*p);
        }
        return;
    }
    const auto it = m_ops.find(request);
    if (it == m_ops.end()) {
        return;
    }
    const PendingOp op = it->second;
    m_ops.erase(it);
    if (result.error) {
        report(tr("SFTP"), tr("Could not %1 \"%2\": %3").arg(op.verb, op.name, q(result.error.message)));
    }
    if (m_ops.empty() || !result.error) {
        scheduleRefresh();
    }
}

// ----------------------------------------------------------------------------------------- remote editing (Phase 12)

bool SftpBrowser::editSelected() {
    const auto items = selection();
    if (items.size() != 1) return false;
    return m_editor->edit(items.front().first, items.front().second);
}

// ----------------------------------------------------------------------------------------- public keys (Phase 12)

bool SftpBrowser::installPublicKey(const QString& publicKeyLine, std::function<void(const SftpOperationResult&)> done) {
    const auto fail = [&](const QString& text) {
        if (done) {
            SftpOperationResult r;
            r.kind = SftpOperationResult::Kind::InstallPublicKey;
            r.error = SftpError{SftpErrorKind::NotConnected, text.toStdString(), {}};
            done(r);
        } else {
            report(tr("Install Public Key"), text);
        }
        return false;
    };
    if (!m_connection || !isReady()) return fail(tr("The SFTP connection is not ready."));
    if (!st::ssh::parsePublicKeyLine(publicKeyLine.toStdString())) return fail(tr("This is not a valid OpenSSH public key."));
    const quint64 id = m_connection->installPublicKey(publicKeyLine);
    if (id == 0) return fail(tr("The request could not be queued."));
    m_keyInstalls[id] = std::move(done);
    return true;
}

void SftpBrowser::installPublicKeyFromFile() {
    if (!m_dialogs.pickPublicKeyFile) return;
    const QString file = m_dialogs.pickPublicKeyFile();
    if (file.isEmpty()) return;
    QFile f(file);
    if (f.size() > static_cast<qint64>(st::ssh::kMaxPublicKeyLine) || !f.open(QIODevice::ReadOnly)) {
        report(tr("Install Public Key"), tr("\"%1\" could not be read or is too large for a public key.").arg(QDir::toNativeSeparators(file)));
        return;
    }
    const QByteArray bytes = f.read(static_cast<qint64>(st::ssh::kMaxPublicKeyLine) + 1);
    if (!st::ssh::parsePublicKeyLine(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())))) {
        report(tr("Install Public Key"),
               tr("\"%1\" is not an OpenSSH public key file (one line: type, key, comment). Choose the .pub file, not the "
                  "private key.").arg(QDir::toNativeSeparators(file)));
        return;
    }
    installPublicKey(QString::fromUtf8(bytes).trimmed());
}

QString SftpBrowser::describeKeyInstall(const SftpOperationResult& result) {
    const QString file = q(result.path.str());
    if (result.error) return tr("The key was not installed: %1").arg(q(result.error.message));
    QString text;
    if (result.alreadyPresent) {
        text = tr("The key is already authorized in %1. Nothing was changed.").arg(file);
    } else if (result.createdFile) {
        text = result.createdDirectory ? tr("Created %1 (folder 700, file 600) with the key.").arg(file)
                                       : tr("Created %1 (600) with the key.").arg(file);
    } else {
        text = tr("The key was added at the end of %1. The existing entries were not changed.").arg(file);
    }
    if (!result.text.empty()) text += QStringLiteral("\n\n") + q(result.text);
    return text;
}

// ----------------------------------------------------------------------------------------- selection

std::vector<std::pair<SftpFileInfo, SftpPath>> SftpBrowser::selection() const {
    std::vector<std::pair<SftpFileInfo, SftpPath>> out;
    for (const QModelIndex& index : m_view->selectionModel()->selectedRows()) {
        const SftpFileInfo* e = m_dir->entryAt(index);
        if (e == nullptr) {
            continue;
        }
        if (const auto child = m_current.child(e->name)) {
            out.emplace_back(*e, *child);
        }
    }
    return out;
}

// ----------------------------------------------------------------------------------------- transfers

std::optional<ConflictPolicy> SftpBrowser::askConflicts(const QStringList& names, bool upload) {
    if (names.isEmpty()) {
        return ConflictPolicy::Fail;
    }
    return m_dialogs.resolveConflicts ? m_dialogs.resolveConflicts(names, upload) : std::nullopt;
}

void SftpBrowser::uploadFiles(const QStringList& files) {
    if (!m_connection || !isReady()) {
        return;
    }
    QStringList conflicts;
    std::vector<std::pair<QString, SftpPath>> jobs;
    for (const QString& file : files) {
        const QFileInfo info(file);
        const auto remote = m_current.child(u8(info.fileName()));
        if (!remote) {
            report(tr("Upload"), tr("\"%1\" cannot be used as a remote file name.").arg(info.fileName()));
            continue;
        }
        if (m_dir->contains(u8(info.fileName()))) {
            conflicts << info.fileName();
        }
        jobs.emplace_back(file, *remote);
    }
    std::optional<ConflictPolicy> policy = askConflicts(conflicts, true);
    if (!policy) {
        return;  // cancelled
    }
    for (const auto& [local, remote] : jobs) {
        const bool exists = m_dir->contains(std::string(remote.name()));
        m_connection->upload(local, remote, false, exists ? *policy : ConflictPolicy::Fail);
    }
}

void SftpBrowser::uploadFolder(const QString& folder) {
    if (!m_connection || !isReady()) {
        return;
    }
    const QFileInfo info(folder);
    const auto remote = m_current.child(u8(info.fileName()));
    if (!remote) {
        report(tr("Upload"), tr("\"%1\" cannot be used as a remote folder name.").arg(info.fileName()));
        return;
    }
    ConflictPolicy policy = ConflictPolicy::Fail;
    if (m_dir->contains(u8(info.fileName()))) {
        const auto answer = askConflicts({info.fileName()}, true);  // merges into the existing folder; the answer applies per file
        if (!answer) {
            return;
        }
        policy = *answer;
    }
    m_connection->upload(folder, *remote, true, policy);
}

void SftpBrowser::downloadSelected(const QString& destinationFolder) {
    if (!m_connection || !isReady()) {
        return;
    }
    const auto items = selection();
    if (items.empty()) {
        return;
    }
    int links = 0, unsafe = 0;
    std::vector<std::pair<SftpFileInfo, SftpPath>> jobs;
    for (const auto& item : items) {
        if (item.first.type == SftpFileType::Symlink) {
            ++links;  // links are never followed or downloaded
        } else if (item.first.type != SftpFileType::Regular && item.first.type != SftpFileType::Directory) {
            ++links;
        } else if (!isSafeLocalFileName(item.first.name)) {
            ++unsafe;
        } else {
            jobs.push_back(item);
        }
    }
    if (links > 0 || unsafe > 0) {
        QStringList notes;
        if (links > 0) notes << tr("%n symbolic link(s) or special file(s) were not downloaded.", nullptr, links);
        if (unsafe > 0) notes << tr("%n item(s) have names that cannot be saved on Windows and were skipped.", nullptr, unsafe);
        report(tr("Download"), notes.join(QLatin1Char('\n')));
    }
    if (jobs.empty()) {
        return;
    }
    QString folder = destinationFolder;
    if (folder.isEmpty()) {
        folder = m_dialogs.pickDownloadFolder ? m_dialogs.pickDownloadFolder(tr("Download to")) : QString();
    }
    if (folder.isEmpty()) {
        return;
    }
    QStringList conflicts;
    for (const auto& [info, remote] : jobs) {
        if (QFileInfo::exists(QDir(folder).filePath(q(info.name)))) {
            conflicts << q(info.name);
        }
    }
    const auto policy = askConflicts(conflicts, false);
    if (!policy) {
        return;
    }
    for (const auto& [info, remote] : jobs) {
        const QString local = QDir(folder).filePath(q(info.name));
        const bool exists = QFileInfo::exists(local);
        m_connection->download(remote, local, info.type == SftpFileType::Directory, exists ? *policy : ConflictPolicy::Fail);
    }
}

void SftpBrowser::onTransfer(const TransferProgress& p) {
    m_transfers->update(p);
    if (const auto drag = m_dragDownloads.find(p.id); drag != m_dragDownloads.end() && isFinal(p.state)) {
        if (p.state == TransferState::Completed) drag->second.data->setReady(drag->second.localPath.toStdWString());
        else drag->second.data->setFailed(QString::fromStdString(p.error.message).toStdWString());
        m_dragDownloads.erase(drag);
    }
    if (p.state == TransferState::Completed && p.direction == TransferDirection::Upload) {
        scheduleRefresh();  // the new file shows up
    }
    if (p.state == TransferState::Failed) {
        emit statusMessage(tr("Transfer failed: %1").arg(SftpTransferModel::describe(p)));
        if (p.resume && !m_editor->ownsTransfer(p.id)) {
            // Continued from the verified offset when the next connection is ready (reconnect). Edit uploads are
            // retried by the RemoteEditManager instead, after it checked the remote file (Phase 12).
            // A directory continues with its own completed-file list and partial (Phase 10); its roots are the folders.
            st::sftp::TransferRequest r;
            r.direction = p.direction;
            r.isDirectory = p.resume->directory;
            r.conflict = p.resume->directory ? p.resume->conflict : ConflictPolicy::Overwrite;
            r.resume = p.resume;
            const std::string& source = p.resume->directory ? p.resume->rootSource : p.resume->sourcePath;
            const std::string& target = p.resume->directory ? p.resume->rootTarget : p.resume->targetPath;
            if (p.direction == TransferDirection::Download) {
                const auto remote = SftpPath::parse(source);
                if (!remote) return;
                r.remotePath = *remote;
                r.localPath = target;
            } else {
                const auto remote = SftpPath::parse(target);
                if (!remote) return;
                r.remotePath = *remote;
                r.localPath = source;
            }
            m_pendingResume.push_back(std::move(r));
        }
    }
}

void SftpBrowser::cancelSelectedTransfers() {
    if (!m_connection) {
        return;
    }
    for (const QModelIndex& index : m_transferView->selectionModel()->selectedRows()) {
        m_connection->cancelTransfer(m_transfers->idAt(index.row()));
    }
}

void SftpBrowser::cancelAllTransfers() {
    if (m_connection) {
        m_connection->cancelAllTransfers();
    }
}

void SftpBrowser::clearFinishedTransfers() { m_transfers->clearFinished(); }

// -------------------------------------------------------------------------------------- file operations

void SftpBrowser::createFolder() {
    if (!m_connection || !isReady() || !m_dialogs.prompt) {
        return;
    }
    const auto name = m_dialogs.prompt(tr("New folder"), tr("Folder name:"), QString());
    if (!name) {
        return;
    }
    const QString trimmed = name->trimmed();
    if (!SftpPath::isValidName(u8(trimmed))) {
        report(tr("New folder"), tr("\"%1\" is not a valid folder name (it must not be empty, \".\" or \"..\", or contain \"/\").").arg(trimmed));
        return;
    }
    if (m_dir->contains(u8(trimmed))) {
        report(tr("New folder"), tr("\"%1\" already exists here.").arg(trimmed));
        return;
    }
    if (const auto id = m_connection->makeDirectory(*m_current.child(u8(trimmed)))) {
        m_ops[id] = {tr("create the folder"), trimmed};
    }
}

void SftpBrowser::renameSelected() {
    if (!m_connection || !isReady() || !m_dialogs.prompt) {
        return;
    }
    const auto items = selection();
    if (items.size() != 1) {
        if (!items.empty()) report(tr("Rename"), tr("Select a single item to rename."));
        return;
    }
    const QString old = q(items[0].first.name);
    const auto name = m_dialogs.prompt(tr("Rename"), tr("New name for \"%1\":").arg(old), old);
    if (!name) {
        return;
    }
    const QString trimmed = name->trimmed();
    if (trimmed == old) {
        return;
    }
    if (!SftpPath::isValidName(u8(trimmed))) {
        report(tr("Rename"), tr("\"%1\" is not a valid name.").arg(trimmed));
        return;
    }
    if (m_dir->contains(u8(trimmed))) {
        report(tr("Rename"), tr("\"%1\" already exists here.").arg(trimmed));
        return;
    }
    if (const auto id = m_connection->rename(items[0].second, *m_current.child(u8(trimmed)))) {
        m_ops[id] = {tr("rename"), old};
    }
}

void SftpBrowser::deleteSelected() {
    if (!m_connection || !isReady() || !m_dialogs.confirm) {
        return;
    }
    const auto items = selection();
    if (items.empty()) {
        return;
    }
    QStringList names;
    int directories = 0;
    for (const auto& [info, path] : items) {
        names << q(info.name);
        directories += info.type == SftpFileType::Directory ? 1 : 0;
    }
    const QString list = names.mid(0, 10).join(QLatin1Char('\n')) + (names.size() > 10 ? tr("\n... and %1 more").arg(names.size() - 10) : QString());
    if (!m_dialogs.confirm(tr("Delete"), tr("Delete %n item(s) from the server?\n\n%1\n\nThis cannot be undone.", nullptr, static_cast<int>(items.size())).arg(list), true)) {
        return;
    }
    if (directories > 0 &&
        !m_dialogs.confirm(tr("Delete folders"),
                           tr("%n folder(s) will be deleted TOGETHER WITH EVERYTHING INSIDE THEM (recursive delete).\n\nSymbolic links inside are removed as links; their targets are never followed.\n\nDelete anyway?",
                              nullptr, directories),
                           true)) {
        return;
    }
    for (const auto& [info, path] : items) {
        // Only real directories are removed recursively; a symlink (even to a directory) is just unlinked.
        if (const auto id = m_connection->remove(path, info.type == SftpFileType::Directory)) {
            m_ops[id] = {tr("delete"), q(info.name)};
        }
    }
}

void SftpBrowser::editPermissions() {
    if (!m_connection || !isReady() || !m_dialogs.prompt) {
        return;
    }
    const auto items = selection();
    if (items.size() != 1) {
        if (!items.empty()) report(tr("Permissions"), tr("Select a single item."));
        return;
    }
    const auto& [info, path] = items[0];
    const auto text = m_dialogs.prompt(tr("Permissions"), tr("Mode for \"%1\" (octal, e.g. 644 or 755):").arg(q(info.name)),
                                       q(info.permissions.octal()));
    if (!text) {
        return;
    }
    const auto mode = SftpPermissions::parseOctal(u8(text->trimmed()));
    if (!mode) {
        report(tr("Permissions"), tr("\"%1\" is not a valid octal mode.").arg(*text));
        return;
    }
    if (const auto id = m_connection->setPermissions(path, *mode)) {
        m_ops[id] = {tr("change the permissions of"), q(info.name)};
    }
}

void SftpBrowser::showContextMenu(const QPoint& pos) {
    const QModelIndex index = m_view->indexAt(pos);
    if (index.isValid() && !m_view->selectionModel()->isSelected(index) && !m_dir->isParentRow(index)) {
        m_view->setCurrentIndex(index);
    }
    QMenu menu(this);
    fillContextMenu(menu, index);
    menu.exec(m_view->viewport()->mapToGlobal(pos));
}

QStringList SftpBrowser::contextMenuTexts() {
    QMenu menu(this);
    fillContextMenu(menu, QModelIndex());
    QStringList out;
    for (const QAction* a : menu.actions()) {
        if (!a->isSeparator()) out << a->text().section(QLatin1Char('\t'), 0, 0);
    }
    return out;
}

void SftpBrowser::fillContextMenu(QMenu& menu, const QModelIndex& index) {
    const bool ready = isReady();
    const bool any = !selection().empty();
    menu.addAction(tr("Open"), this, [this, index] { openItem(index); })->setEnabled(index.isValid());
    const auto chosen = selection();
    menu.addAction(tr("Edit"), this, &SftpBrowser::editSelected)
        ->setEnabled(ready && chosen.size() == 1 && chosen.front().first.type == SftpFileType::Regular);
    menu.addAction(tr("Download..."), this, [this] { downloadSelected(); })->setEnabled(ready && any);
    menu.addSeparator();
    menu.addAction(tr("Upload files..."), this, [this] { m_upload->click(); })->setEnabled(ready);
    menu.addAction(tr("Upload folder..."), this, [this] { m_uploadFolder->click(); })->setEnabled(ready);
    menu.addAction(tr("New folder..."), this, &SftpBrowser::createFolder)->setEnabled(ready);
    menu.addAction(tr("Install public key..."), this, &SftpBrowser::installPublicKeyFromFile)->setEnabled(ready);
    menu.addSeparator();
    menu.addAction(tr("Rename...\tF2"), this, &SftpBrowser::renameSelected)->setEnabled(ready && selection().size() == 1);
    menu.addAction(tr("Permissions..."), this, &SftpBrowser::editPermissions)->setEnabled(ready && selection().size() == 1);
    menu.addAction(tr("Delete...\tDel"), this, &SftpBrowser::deleteSelected)->setEnabled(ready && any);
    menu.addSeparator();
    menu.addAction(tr("Refresh\tF5"), this, &SftpBrowser::refresh)->setEnabled(ready);
}

void SftpBrowser::report(const QString& title, const QString& text) {
    emit statusMessage(text);
    // Answers of the server come at any time, also while the window is locked.
    if (m_dialogs.report) whenUnlocked(this, windowOf(this), [this, title, text] { m_dialogs.report(title, text); });
}

// ------------------------------------------------------------------------------------------ appearance

void SftpBrowser::updateEnabled() {
    const bool ready = isReady();
    const bool idle = !m_dir->loading();
    const bool any = ready && !selection().empty();
    const bool single = ready && selection().size() == 1;
    m_up->setEnabled(ready && !m_current.isRoot());
    m_home->setEnabled(ready);
    m_refreshButton->setEnabled(ready && m_haveGood);
    m_path->setEnabled(ready);
    m_upload->setEnabled(ready && idle);
    m_uploadFolder->setEnabled(ready && idle);
    m_download->setEnabled(any);
    m_newFolder->setEnabled(ready && idle);
    m_rename->setEnabled(single);
    m_delete->setEnabled(any);
    m_permissions->setEnabled(single);
    const bool ended = m_state == SftpState::Failed || m_state == SftpState::Closed;
    m_reconnect->setVisible(ended);
    int selectedActive = 0;
    for (const QModelIndex& i : m_transferView->selectionModel()->selectedRows()) {
        const TransferProgress* p = m_transfers->find(m_transfers->idAt(i.row()));
        selectedActive += (p != nullptr && !isFinal(p->state)) ? 1 : 0;
    }
    m_cancelTransfer->setEnabled(selectedActive > 0);
    m_cancelAll->setEnabled(m_transfers->activeCount() > 0);
    m_clearFinished->setEnabled(m_transfers->hasFinished());
    m_view->setEnabled(ready || m_dir->entryCount() > 0);
}

QString SftpBrowser::overlayText() const { return m_overlay->isVisible() ? m_overlay->text() : QString(); }

void SftpBrowser::updateOverlay() {
    QString text;
    switch (m_state) {
        case SftpState::Created:
        case SftpState::Connecting:
        case SftpState::StartingSubsystem:
            text = m_sshProgress.isEmpty() ? tr("Connecting...") : m_sshProgress;
            if (m_state == SftpState::StartingSubsystem) text = tr("Starting the SFTP subsystem...");
            break;
        case SftpState::Failed: text = tr("Connection failed: %1").arg(q(m_failure.message)); break;
        case SftpState::Closed: text = tr("Disconnected."); break;
        case SftpState::Closing: text = tr("Closing..."); break;
        default:
            if (m_dir->loading()) {
                text = tr("Loading...");
            } else if (m_dir->error()) {
                text = tr("%1").arg(q(m_dir->error().message));
            } else if (m_dir->entryCount() == 0 && m_haveGood) {
                text = tr("This folder is empty.");
            }
            break;
    }
    if (m_state == SftpState::Failed || m_state == SftpState::Closed) {
        if (m_dir->entryCount() > 0) {
            text.clear();  // keep showing the last listing, the status line explains the state
        }
    }
    m_overlay->setText(text);
    m_overlay->setVisible(!text.isEmpty());
}

QString SftpBrowser::statusText() const { return m_status->text(); }

void SftpBrowser::updateStatusLine() {
    QString text;
    switch (m_state) {
        case SftpState::Created:
        case SftpState::Connecting:
        case SftpState::StartingSubsystem: text = m_sshProgress.isEmpty() ? tr("Connecting...") : m_sshProgress; break;
        case SftpState::Failed: text = tr("Disconnected: %1").arg(q(m_failure.message)); break;
        case SftpState::Closed: text = tr("Disconnected"); break;
        case SftpState::Closing: text = tr("Closing..."); break;
        default: text = m_dir->loading() ? tr("Loading...") : tr("%n item(s)", nullptr, m_dir->entryCount()); break;
    }
    const int active = m_transfers->activeCount();
    if (active > 0) {
        text += tr("   |   %n transfer(s) in progress", nullptr, active);
    }
    m_status->setText(text);
}

}  // namespace st::ui

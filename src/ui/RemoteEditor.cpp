#include "ui/RemoteEditor.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QWidget>

#include "platform/windows/EditorLauncher.h"
#include "platform/windows/PrivateFile.h"

namespace st::ui {

using namespace st::sftp;

namespace {

constexpr auto kFolderPrefix = "SecureTerminal-edit-";
constexpr auto kLockName = "in-use.lock";

QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }

QWidget* widgetParent(QObject* o) {
    for (; o != nullptr; o = o->parent()) {
        if (auto* w = qobject_cast<QWidget*>(o)) return w;
    }
    return nullptr;
}

}  // namespace

RemoteEditManager::RemoteEditManager(QObject* parent) : QObject(parent) {
    m_hooks.launch = [this](const QString& localFile) -> QString {
        std::wstring program = QDir::toNativeSeparators(m_editorProgram).toStdWString();
        if (program.empty()) {
            const auto editor = st::platform::win::defaultTextEditor();
            if (!editor) return tr("No text editor was found. Choose one in Tools > Options.");
            program = *editor;
        }
        const auto r = st::platform::win::launchEditor(program, QDir::toNativeSeparators(localFile).toStdWString());
        return r.error ? tr("The editor could not be started: %1").arg(q(r.error->describe())) : QString();
    };
    m_hooks.remoteChanged = [this](const QString& remotePath) {
        QMessageBox box(QMessageBox::Warning, tr("Remote file changed"),
                        tr("%1 was changed on the server after you opened it.\n\nUploading your version replaces those "
                           "changes. Keep the server's version to upload nothing now (your local copy stays open).")
                            .arg(remotePath),
                        QMessageBox::NoButton, widgetParent(this));
        auto* overwrite = box.addButton(tr("&Overwrite the Server's Version"), QMessageBox::DestructiveRole);
        auto* keep = box.addButton(tr("&Keep the Server's Version"), QMessageBox::RejectRole);
        box.setDefaultButton(keep);
        box.exec();
        return box.clickedButton() == overwrite ? RemoteChangedChoice::Overwrite : RemoteChangedChoice::KeepRemote;
    };
    m_hooks.report = [this](const QString& title, const QString& text) { QMessageBox::warning(widgetParent(this), title, text); };
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &RemoteEditManager::onFileEvent);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &RemoteEditManager::onFileEvent);
}

RemoteEditManager::~RemoteEditManager() {
    for (auto& l : m_links) QObject::disconnect(l);
    m_items.clear();
    const QStringList watched = m_watcher.files() + m_watcher.directories();
    if (!watched.isEmpty()) m_watcher.removePaths(watched);
    if (m_lock != nullptr) CloseHandle(static_cast<HANDLE>(m_lock));  // FILE_FLAG_DELETE_ON_CLOSE removes the lock file
    if (!m_folder.isEmpty()) QDir(m_folder).removeRecursively();      // what an editor still holds open goes at next start
}

int RemoteEditManager::removeStaleFolders() {
    const QDir temp(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
    int removed = 0;
    for (const QFileInfo& entry : temp.entryInfoList({QString::fromLatin1(kFolderPrefix) + QLatin1Char('*')}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (entry.isSymLink()) continue;
        const std::wstring lock = QDir::toNativeSeparators(QDir(entry.filePath()).filePath(QString::fromLatin1(kLockName))).toStdWString();
        if (!DeleteFileW(lock.c_str())) {
            const DWORD e = GetLastError();
            if (e != ERROR_FILE_NOT_FOUND) continue;  // held open by a running instance (or not ours to delete)
        }
        if (QDir(entry.filePath()).removeRecursively()) ++removed;
    }
    return removed;
}

bool RemoteEditManager::ensureFolder() {
    if (!m_folder.isEmpty()) return true;
    const QString base = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    const QString folder = QDir(base).filePath(QString::fromLatin1(kFolderPrefix) +
                                               QStringLiteral("%1").arg(QRandomGenerator::global()->generate64(), 16, 16, QLatin1Char('0')));
    if (auto e = st::platform::win::createPrivateDirectory(QDir::toNativeSeparators(folder).toStdWString())) {
        report(tr("The private folder for edited files could not be created: %1").arg(q(e->describe())));
        return false;
    }
    const std::wstring lock = QDir::toNativeSeparators(QDir(folder).filePath(QString::fromLatin1(kLockName))).toStdWString();
    HANDLE h = CreateFileW(lock.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        QDir(folder).removeRecursively();
        report(tr("The private folder for edited files could not be prepared."));
        return false;
    }
    m_lock = h;
    m_folder = folder;
    return true;
}

void RemoteEditManager::setConnection(SftpConnection* connection) {
    if (connection == m_connection) return;
    for (auto& l : m_links) QObject::disconnect(l);
    m_connection = connection;
    // Work that was in flight on the previous connection will never be answered there.
    for (auto it = m_items.begin(); it != m_items.end();) {
        Item& item = it->second;
        item.request = 0;
        item.transfer = 0;
        if (item.stage == Stage::Downloading) {
            report(tr("%1 was not opened: the connection ended during the download.").arg(item.name));
            QDir(QFileInfo(item.local).path()).removeRecursively();
            it = m_items.erase(it);
            continue;
        }
        if (item.stage != Stage::Idle) item.stage = Stage::Pending;
        ++it;
    }
    if (connection != nullptr) bind(connection);
}

void RemoteEditManager::bind(SftpConnection* c) {
    m_links[0] = connect(c, &SftpConnection::operationFinished, this, &RemoteEditManager::onResult);
    m_links[1] = connect(c, &SftpConnection::transferChanged, this, &RemoteEditManager::onTransfer);
    m_links[2] = connect(c, &SftpConnection::stateChanged, this, &RemoteEditManager::onState);
    if (acceptsRequests(c->state())) onState(c->state());
}

bool RemoteEditManager::edit(const SftpFileInfo& info, const SftpPath& remote) {
    const QString name = q(info.name);
    for (auto& [id, item] : m_items) {
        if (item.remote.str() == remote.str()) {
            if (item.stage != Stage::Downloading && item.stage != Stage::StatAfterDownload) launch(item);
            return true;
        }
    }
    if (info.type != SftpFileType::Regular) {
        report(tr("Only regular files can be edited; \"%1\" is not one.").arg(name));
        return false;
    }
    if (!isSafeLocalFileName(info.name)) {
        report(tr("\"%1\" cannot be edited here: its name is not a safe file name on Windows (reserved device name, "
                  "reserved or control characters). Rename it on the server first.").arg(name.toHtmlEscaped()));
        return false;
    }
    if (!m_connection || !acceptsRequests(m_connection->state())) {
        report(tr("The SFTP connection is not ready."));
        return false;
    }
    if (!ensureFolder()) return false;
    Item item;
    item.id = ++m_next;
    item.remote = remote;
    item.name = name;
    const QString sub = QDir(m_folder).filePath(QString::number(item.id));
    if (!QDir().mkdir(sub)) {
        report(tr("The local folder for \"%1\" could not be created.").arg(name));
        return false;
    }
    item.local = QDir(sub).filePath(name);
    item.transfer = m_connection->download(remote, item.local, false, ConflictPolicy::Fail);
    m_ownTransfers.insert(item.transfer);
    if (item.transfer == 0) {
        QDir(sub).removeRecursively();
        report(tr("\"%1\" could not be downloaded: %2").arg(name, q(m_connection->lastError().message)));
        return false;
    }
    item.stage = Stage::Downloading;
    item.debounce = std::make_unique<QTimer>();
    item.debounce->setSingleShot(true);
    const quint64 id = item.id;
    connect(item.debounce.get(), &QTimer::timeout, this, [this, id] {
        if (auto it = m_items.find(id); it != m_items.end()) considerUpload(it->second);
    });
    m_items.emplace(id, std::move(item));
    emit message(tr("Downloading %1 for editing...").arg(name));
    return true;
}

QString RemoteEditManager::localPath(const SftpPath& remote) const {
    for (const auto& [id, item] : m_items) {
        if (item.remote.str() == remote.str()) return item.local;
    }
    return {};
}

int RemoteEditManager::pendingUploads() const {
    int n = 0;
    for (const auto& [id, item] : m_items) n += item.stage == Stage::Pending ? 1 : 0;
    return n;
}

void RemoteEditManager::checkNow() {
    for (auto& [id, item] : m_items) considerUpload(item);
}

RemoteEditManager::Item* RemoteEditManager::byRequest(quint64 request) {
    for (auto& [id, item] : m_items) {
        if (request != 0 && item.request == request) return &item;
    }
    return nullptr;
}

RemoteEditManager::Item* RemoteEditManager::byTransfer(TransferId transfer) {
    for (auto& [id, item] : m_items) {
        if (transfer != 0 && item.transfer == transfer) return &item;
    }
    return nullptr;
}

QByteArray RemoteEditManager::hashOf(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) return {};
    return h.result();
}

void RemoteEditManager::report(const QString& text) {
    emit message(text);
    if (m_hooks.report) m_hooks.report(tr("Edit Remote File"), text);
}

void RemoteEditManager::onTransfer(const TransferProgress& p) {
    Item* item = byTransfer(p.id);
    if (item == nullptr || !isFinal(p.state)) return;
    item->transfer = 0;
    const bool ok = p.state == TransferState::Completed;
    if (item->stage == Stage::Downloading) {
        if (!ok) {
            const quint64 id = item->id;
            report(tr("\"%1\" could not be downloaded: %2").arg(item->name, q(p.error.message)));
            QDir(QFileInfo(item->local).path()).removeRecursively();
            m_items.erase(id);
            return;
        }
        item->baseHash = hashOf(item->local);
        item->baseSize = static_cast<std::uint64_t>(QFileInfo(item->local).size());
        item->stage = Stage::StatAfterDownload;
        item->request = m_connection ? m_connection->stat(item->remote, true) : 0;
        if (item->request == 0) {  // no stat: compare sizes only
            item->stage = Stage::Idle;
            watch(*item);
            launch(*item);
        }
        return;
    }
    if (item->stage == Stage::Uploading) {
        if (!ok) {
            item->stage = Stage::Pending;
            if (p.resume && !p.resume->partialPath.empty()) item->leftover = p.resume->partialPath;
            else if (!p.keptPartial.empty()) item->leftover = p.keptPartial;
            const bool lost = p.error.kind == SftpErrorKind::ConnectionLost || p.error.kind == SftpErrorKind::NotConnected;
            emit uploaded(q(item->remote.str()), false, q(p.error.message));
            emit message(lost ? tr("%1 was not uploaded (the connection was lost); it will be uploaded when the connection is back.").arg(item->name)
                              : tr("%1 was not uploaded: %2. Save it again to retry.").arg(item->name, q(p.error.message)));
            return;
        }
        item->baseHash = item->uploadingHash;
        item->stage = Stage::StatAfterUpload;
        item->request = m_connection ? m_connection->stat(item->remote, true) : 0;
        emit uploaded(q(item->remote.str()), true, {});
        emit message(tr("Uploaded %1.").arg(item->name));
        if (item->request == 0) item->stage = Stage::Pending;  // the new base is unknown: check again at the next chance
    }
}

void RemoteEditManager::onResult(quint64 request, const SftpOperationResult& result) {
    Item* item = byRequest(request);
    if (item == nullptr) return;
    item->request = 0;
    if (item->stage == Stage::StatAfterDownload || item->stage == Stage::StatAfterUpload) {
        const bool afterDownload = item->stage == Stage::StatAfterDownload;
        if (!result.error && result.info) {
            item->baseSize = result.info->size;
            item->baseModified = result.info->modified;
        }
        item->stage = Stage::Idle;
        if (afterDownload) {
            watch(*item);
            launch(*item);
            emit opened(q(item->remote.str()), item->local);
        }
        if (item->dirtyAgain) {
            item->dirtyAgain = false;
            considerUpload(*item);
        }
        return;
    }
    if (item->stage != Stage::Checking) return;
    if (result.error && result.error.kind != SftpErrorKind::NotFound) {
        item->stage = Stage::Pending;
        emit message(tr("%1 was not uploaded: %2").arg(item->name, q(result.error.message)));
        return;
    }
    const bool gone = result.error.kind == SftpErrorKind::NotFound || !result.info;
    const bool changed = gone || result.info->size != item->baseSize ||
                         (result.info->modified && item->baseModified && *result.info->modified != *item->baseModified);
    if (changed) {
        const RemoteChangedChoice choice = m_hooks.remoteChanged ? m_hooks.remoteChanged(q(item->remote.str())) : RemoteChangedChoice::KeepRemote;
        if (choice == RemoteChangedChoice::KeepRemote) {
            item->stage = Stage::Idle;
            emit message(tr("%1 was not uploaded: the file on the server changed since you opened it.").arg(item->name));
            return;
        }
    }
    startUpload(*item);
}

void RemoteEditManager::onState(SftpState state) {
    if (state != SftpState::Ready) return;
    for (auto& [id, item] : m_items) {
        if (item.stage == Stage::Pending) {
            item.stage = Stage::Idle;
            considerUpload(item);
        }
    }
}

void RemoteEditManager::onFileEvent(const QString& path) {
    for (auto& [id, item] : m_items) {
        if (item.stage == Stage::Downloading) continue;
        const QFileInfo local(item.local);
        if (path != item.local && QDir::cleanPath(path) != QDir::cleanPath(local.path())) continue;
        // Editors that save by writing a new file and renaming it end the watch on the old one.
        if (local.exists() && !m_watcher.files().contains(item.local)) m_watcher.addPath(item.local);
        item.debounce->start(m_debounceMs);
    }
}

void RemoteEditManager::considerUpload(Item& item) {
    if (item.stage != Stage::Idle && item.stage != Stage::Pending) {
        item.dirtyAgain = true;
        return;
    }
    const QByteArray hash = hashOf(item.local);
    if (hash.isEmpty()) return;  // in the middle of an editor's save; the watcher fires again
    if (hash == item.baseHash) {
        if (item.stage == Stage::Pending) item.stage = Stage::Idle;
        return;
    }
    if (!m_connection || !acceptsRequests(m_connection->state())) {
        item.stage = Stage::Pending;
        return;
    }
    item.request = m_connection->stat(item.remote, true);
    item.stage = item.request != 0 ? Stage::Checking : Stage::Pending;
}

void RemoteEditManager::startUpload(Item& item) {
    if (!item.leftover.empty() && m_connection) {
        // The temporary of the interrupted attempt (a hidden name next to the file); the new upload uses a fresh one.
        if (const auto partial = SftpPath::parse(item.leftover); partial && partial->parent().str() == item.remote.parent().str()) {
            (void)m_connection->remove(*partial, false);
        }
        item.leftover.clear();
    }
    item.uploadingHash = hashOf(item.local);
    item.transfer = m_connection ? m_connection->upload(item.local, item.remote, false, ConflictPolicy::Overwrite) : 0;
    m_ownTransfers.insert(item.transfer);
    if (item.transfer == 0) {
        item.stage = Stage::Pending;
        emit message(tr("%1 was not uploaded: the upload could not be started.").arg(item.name));
        return;
    }
    item.stage = Stage::Uploading;
    emit message(tr("Uploading %1...").arg(item.name));
}

void RemoteEditManager::launch(Item& item) {
    if (!m_hooks.launch) return;
    const QString error = m_hooks.launch(item.local);
    if (!error.isEmpty()) report(error);
}

void RemoteEditManager::watch(const Item& item) {
    m_watcher.addPath(item.local);
    m_watcher.addPath(QFileInfo(item.local).path());
}

}  // namespace st::ui

#include "ui/RemoteEditor.h"
#include "ui/Question.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QWidget>

#include "platform/windows/EditorLauncher.h"
#include "platform/windows/PrivateFile.h"

namespace st::ui {

using namespace st::sftp;

namespace {

constexpr auto kFolderPrefix = "SecureTerminal-edit-";
constexpr auto kLockName = "in-use.lock";
constexpr auto kManifestName = "edits.json";  // Phase 13
constexpr int kManifestFormat = 1;

QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
std::wstring native(const QString& path) { return QDir::toNativeSeparators(path).toStdWString(); }

QWidget* widgetParent(QObject* o) {
    for (; o != nullptr; o = o->parent()) {
        if (auto* w = qobject_cast<QWidget*>(o)) return w;
    }
    return nullptr;
}

QString tempRoot() { return QStandardPaths::writableLocation(QStandardPaths::TempLocation); }

/// An edit folder of any run: the name pattern, a real folder (no junction or link) owned by the current user.
bool isOwnEditFolder(const QString& path) {
    const QFileInfo info(path);
    if (!info.fileName().startsWith(QString::fromLatin1(kFolderPrefix))) return false;
    if (QDir::cleanPath(info.absolutePath()).compare(QDir::cleanPath(tempRoot()), Qt::CaseInsensitive) != 0) return false;
    const std::wstring p = native(info.absoluteFilePath());
    const DWORD a = GetFileAttributesW(p.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY) == 0 || (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
    return st::platform::win::isOwnedByCurrentUser(p);
}

QStringList editFolders() {
    QStringList out;
    const QDir temp(tempRoot());
    for (const QFileInfo& entry : temp.entryInfoList({QString::fromLatin1(kFolderPrefix) + QLatin1Char('*')}, QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        if (isOwnEditFolder(entry.absoluteFilePath())) out << entry.absoluteFilePath();
    }
    return out;
}

/// True when a running instance holds the folder's lock. Deleting the lock file is the test: it succeeds (or the file
/// is missing) only when no process holds it open.
bool lockHeld(const QString& folder) {
    const std::wstring lock = native(QDir(folder).filePath(QString::fromLatin1(kLockName)));
    if (st::platform::win::isReparsePoint(lock)) return true;  // not ours: leave the folder alone
    if (DeleteFileW(lock.c_str())) return false;
    return GetLastError() != ERROR_FILE_NOT_FOUND;
}

QByteArray sha256Of(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) return {};
    return h.result();
}

bool isNumber(const QString& s) {
    if (s.isEmpty() || s.size() > 18) return false;
    for (const QChar c : s) {
        if (c < QLatin1Char('0') || c > QLatin1Char('9')) return false;
    }
    return true;
}

/// Files in a folder of an earlier run that differ from the version they were downloaded or uploaded as. Without a
/// manifest (a folder of a run before rc3) nothing is known, so every edited file is listed.
QList<UnsavedEdit> unsavedIn(const QString& folder) {
    QList<UnsavedEdit> out;
    const QDir dir(folder);
    QFile manifest(dir.filePath(QString::fromLatin1(kManifestName)));
    if (manifest.open(QIODevice::ReadOnly) && manifest.size() < (1 << 20)) {
        const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
        const QString server = root.value(QStringLiteral("server")).toString();
        for (const QJsonValue& v : root.value(QStringLiteral("files")).toArray()) {
            const QJsonObject f = v.toObject();
            const QString sub = f.value(QStringLiteral("folder")).toString();
            const QString name = f.value(QStringLiteral("name")).toString();
            const QByteArray base = QByteArray::fromHex(f.value(QStringLiteral("base")).toString().toLatin1());
            if (!isNumber(sub) || !st::sftp::isSafeLocalFileName(name.toStdString()) || base.isEmpty()) continue;
            const QString local = QDir(dir.filePath(sub)).filePath(name);
            if (!QFileInfo(local).isFile() || st::platform::win::isReparsePoint(native(local))) continue;
            if (sha256Of(local) == base) continue;
            out.push_back({server, f.value(QStringLiteral("remote")).toString(), local, name, true});
        }
        return out;
    }
    for (const QFileInfo& sub : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!isNumber(sub.fileName()) || st::platform::win::isReparsePoint(native(sub.absoluteFilePath()))) continue;
        for (const QFileInfo& f : QDir(sub.absoluteFilePath()).entryInfoList(QDir::Files | QDir::Hidden)) {
            if (f.fileName().startsWith(QLatin1Char('.')) || f.fileName().endsWith(QStringLiteral(".stpart"))) continue;  // a download
            if (st::platform::win::isReparsePoint(native(f.absoluteFilePath()))) continue;
            out.push_back({QString(), QString(), f.absoluteFilePath(), f.fileName(), false});
        }
    }
    return out;
}

/// `folder/name`, or "name (2).ext", "name (3).ext", ... when taken.
QString uniqueTarget(const QString& folder, const QString& name) {
    const QDir dir(folder);
    QString candidate = dir.filePath(name);
    const QFileInfo info(name);
    const QString stem = info.completeBaseName();
    const QString suffix = info.suffix().isEmpty() ? QString() : QLatin1Char('.') + info.suffix();
    for (int n = 2; QFileInfo::exists(candidate) && n < 10000; ++n) {
        candidate = dir.filePath(QStringLiteral("%1 (%2)%3").arg(stem).arg(n).arg(suffix));
    }
    return QFileInfo::exists(candidate) ? QString() : candidate;
}

/// The SecureTerminal-edit-* folder a recovered file lives in (<edit folder>/<n>/<name>), or empty.
QString editFolderOf(const QString& local) {
    const QString folder = QFileInfo(QFileInfo(local).absolutePath()).absolutePath();
    return isOwnEditFolder(folder) ? folder : QString();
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
        // Phase 13: on the heap and watched. Whatever owns the parent can be destroyed while the box is open (the box
        // goes with it); a box on the stack would then be deleted twice.
        QPointer<QMessageBox> box = new QMessageBox(QMessageBox::Warning, tr("Remote file changed"),
                                                    tr("%1 was changed on the server after you opened it.\n\nUploading your version replaces those "
                                                       "changes. Keep the server's version to upload nothing now (your local copy stays open).")
                                                        .arg(remotePath),
                                                    QMessageBox::NoButton, widgetParent(this));
        QPointer<QAbstractButton> overwrite = box->addButton(tr("&Overwrite the Server's Version"), QMessageBox::DestructiveRole);
        auto* keep = box->addButton(tr("&Keep the Server's Version"), QMessageBox::RejectRole);
        box->setDefaultButton(keep);
        const bool answered = askUnlessLocked(*box, windowOf(widgetParent(this)));
        if (!box) return RemoteChangedChoice::KeepRemote;
        if (!answered) {
            delete box.data();
            return RemoteChangedChoice::KeepRemote;  // the caller sees that it was held
        }
        const bool overwritten = overwrite && box->clickedButton() == overwrite.data();
        delete box.data();
        return overwritten ? RemoteChangedChoice::Overwrite : RemoteChangedChoice::KeepRemote;
    };
    m_hooks.report = [this](const QString& title, const QString& text) { QMessageBox::warning(widgetParent(this), title, text); };
    connect(&LockWatch::instance(), &LockWatch::changed, this, [this] {
        if (!m_waitsForUnlock || LockWatch::instance().covers(widgetParent(this))) return;
        m_waitsForUnlock = false;
        QTimer::singleShot(0, this, [this] {
            if (m_connection) onState(m_connection->state());  // checks every waiting upload again, and asks again
        });
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &RemoteEditManager::onFileEvent);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &RemoteEditManager::onFileEvent);
}

RemoteEditManager::~RemoteEditManager() {
    for (auto& l : m_links) QObject::disconnect(l);
    // Phase 13: changes that were not uploaded are never deleted silently. Without a decision by the user (Upload, Save
    // Copies, Discard), the folder stays with its manifest and the next start offers the files.
    bool keep = false;
    for (auto& [id, item] : m_items) keep = hasUnsavedChanges(item) || keep;
    if (keep) writeManifest();
    m_items.clear();
    const QStringList watched = m_watcher.files() + m_watcher.directories();
    if (!watched.isEmpty()) m_watcher.removePaths(watched);
    if (m_lock != nullptr) CloseHandle(static_cast<HANDLE>(m_lock));  // FILE_FLAG_DELETE_ON_CLOSE removes the lock file
    if (!m_folder.isEmpty() && !keep) {
        (void)st::platform::win::removeTreeNoFollow(native(m_folder));  // what an editor still holds open goes at next start
    }
}

int RemoteEditManager::removeStaleFolders() {
    int removed = 0;
    for (const QString& folder : editFolders()) {
        if (lockHeld(folder)) continue;            // a running instance
        if (!unsavedIn(folder).isEmpty()) continue;  // offered by recoverableEdits()
        if (st::platform::win::removeTreeNoFollow(native(folder))) ++removed;
    }
    return removed;
}

QList<UnsavedEdit> RemoteEditManager::recoverableEdits() {
    QList<UnsavedEdit> out;
    for (const QString& folder : editFolders()) {
        if (lockHeld(folder)) continue;
        out += unsavedIn(folder);
    }
    return out;
}

QStringList RemoteEditManager::saveRecoveredCopies(const QList<UnsavedEdit>& edits, const QString& folder) {
    QStringList failed;
    std::set<QString> done, broken;
    for (const UnsavedEdit& e : edits) {
        const QString owner = editFolderOf(e.localPath);
        const QString target = uniqueTarget(folder, e.name);
        if (owner.isEmpty() || target.isEmpty() || !QFile::copy(e.localPath, target)) {
            failed << e.name;
            broken.insert(owner);
            continue;
        }
        done.insert(owner);
    }
    for (const QString& owner : done) {
        if (broken.count(owner) == 0 && !lockHeld(owner)) (void)st::platform::win::removeTreeNoFollow(native(owner));
    }
    return failed;
}

void RemoteEditManager::discardRecovered(const QList<UnsavedEdit>& edits) {
    std::set<QString> owners;
    for (const UnsavedEdit& e : edits) {
        if (const QString owner = editFolderOf(e.localPath); !owner.isEmpty()) owners.insert(owner);
    }
    for (const QString& owner : owners) {
        if (!lockHeld(owner)) (void)st::platform::win::removeTreeNoFollow(native(owner));
    }
}

bool RemoteEditManager::ensureFolder() {
    if (!m_folder.isEmpty()) return true;
    const QString folder = QDir(tempRoot()).filePath(QString::fromLatin1(kFolderPrefix) +
                                                     QStringLiteral("%1").arg(QRandomGenerator::global()->generate64(), 16, 16, QLatin1Char('0')));
    if (auto e = st::platform::win::createPrivateDirectory(native(folder))) {
        report(tr("The private folder for edited files could not be created: %1").arg(q(e->describe())));
        return false;
    }
    const std::wstring lock = native(QDir(folder).filePath(QString::fromLatin1(kLockName)));
    HANDLE h = CreateFileW(lock.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        (void)st::platform::win::removeTreeNoFollow(native(folder));
        report(tr("The private folder for edited files could not be prepared."));
        return false;
    }
    m_lock = h;
    m_folder = folder;
    return true;
}

void RemoteEditManager::setServerLabel(const QString& label) {
    m_serverLabel = label;
    if (!m_items.empty()) writeManifest();
}

void RemoteEditManager::writeManifest() {
    if (m_folder.isEmpty()) return;
    QJsonArray files;
    for (const auto& [id, item] : m_items) {
        QJsonObject f;
        f.insert(QStringLiteral("folder"), QString::number(item.id));
        f.insert(QStringLiteral("name"), item.name);
        f.insert(QStringLiteral("remote"), q(item.remote.str()));
        f.insert(QStringLiteral("base"), QString::fromLatin1(item.baseHash.toHex()));  // empty until downloaded
        files.append(f);
    }
    QJsonObject root;
    root.insert(QStringLiteral("format"), kManifestFormat);
    root.insert(QStringLiteral("server"), m_serverLabel);
    root.insert(QStringLiteral("files"), files);
    QSaveFile out(QDir(m_folder).filePath(QString::fromLatin1(kManifestName)));  // written whole, then renamed into place
    if (out.open(QIODevice::WriteOnly)) {
        out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        (void)out.commit();
    }
}

void RemoteEditManager::setConnection(SftpConnection* connection) {
    if (connection == m_connection) return;
    for (auto& l : m_links) QObject::disconnect(l);
    m_connection = connection;
    ++m_generation;
    // Work that was in flight on the previous connection will never be answered there.
    std::vector<quint64> failedDownloads;
    for (auto& [id, item] : m_items) {
        item.request = 0;
        item.transfer = 0;
        if (item.stage == Stage::Downloading) {
            failedDownloads.push_back(id);
            continue;
        }
        if (item.stage != Stage::Idle) item.stage = Stage::Pending;
    }
    QStringList texts;
    for (const quint64 id : failedDownloads) {
        texts << tr("%1 was not opened: the connection ended during the download.").arg(m_items.at(id).name);
        removeItem(id);
    }
    if (connection != nullptr) bind(connection);
    emit busyChanged();
    QPointer<RemoteEditManager> self(this);
    for (const QString& text : texts) {
        if (!self) return;  // the report box runs an event loop
        report(text);
    }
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
        (void)st::platform::win::removeTreeNoFollow(native(sub));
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
    writeManifest();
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

bool RemoteEditManager::hasUnsavedChanges(Item& item) {
    if (item.stage == Stage::Downloading || item.stage == Stage::StatAfterDownload || item.baseHash.isEmpty()) return false;
    const QFileInfo info(item.local);
    if (!info.isFile()) return false;  // in the middle of an editor's save by rename
    const qint64 time = info.lastModified().toMSecsSinceEpoch();
    if (info.size() != item.cachedSize || time != item.cachedTime || item.cachedHash.isEmpty()) {
        item.cachedHash = hashOf(item.local);
        item.cachedSize = info.size();
        item.cachedTime = time;
    }
    return !item.cachedHash.isEmpty() && item.cachedHash != item.baseHash;
}

QList<UnsavedEdit> RemoteEditManager::unsavedEdits() {
    QList<UnsavedEdit> out;
    for (auto& [id, item] : m_items) {
        if (hasUnsavedChanges(item)) out.push_back({m_serverLabel, q(item.remote.str()), item.local, item.name, true});
    }
    return out;
}

bool RemoteEditManager::isBusy() const {
    for (const auto& [id, item] : m_items) {
        if (item.asking || item.stage == Stage::Checking || item.stage == Stage::Uploading || item.stage == Stage::StatAfterUpload) return true;
    }
    return false;
}

void RemoteEditManager::uploadUnsaved() {
    std::vector<quint64> ids;
    for (auto& [id, item] : m_items) {
        if (hasUnsavedChanges(item) && (item.stage == Stage::Idle || item.stage == Stage::Pending)) ids.push_back(id);
    }
    for (const quint64 id : ids) {  // considerUpload can ask a question, during which anything may change
        if (auto it = m_items.find(id); it != m_items.end()) {
            it->second.stage = Stage::Idle;
            considerUpload(it->second);
        }
    }
    emit busyChanged();
}

QStringList RemoteEditManager::saveUnsavedCopies(const QString& folder) {
    QStringList failed;
    std::vector<quint64> saved;
    for (auto& [id, item] : m_items) {
        if (!hasUnsavedChanges(item)) continue;
        const QString target = uniqueTarget(folder, item.name);
        if (target.isEmpty() || !QFile::copy(item.local, target)) {
            failed << item.name;
            continue;
        }
        saved.push_back(id);
    }
    for (const quint64 id : saved) removeItem(id);
    return failed;
}

bool RemoteEditManager::stopEditing(const SftpPath& remote, bool discardChanges) {
    for (auto& [id, item] : m_items) {
        if (item.remote.str() != remote.str()) continue;
        if (!discardChanges && hasUnsavedChanges(item)) return false;
        if (item.transfer != 0 && m_connection) m_connection->cancelTransfer(item.transfer);
        removeItem(id);
        return true;
    }
    return false;
}

void RemoteEditManager::discardAll() {
    std::vector<SftpPath> all;
    for (const auto& [id, item] : m_items) all.push_back(item.remote);
    for (const SftpPath& p : all) (void)stopEditing(p, true);
}

void RemoteEditManager::removeItem(quint64 id) {
    const auto it = m_items.find(id);
    if (it == m_items.end()) return;
    unwatch(it->second);
    const QString sub = QFileInfo(it->second.local).path();
    m_items.erase(it);
    (void)st::platform::win::removeTreeNoFollow(native(sub));
    writeManifest();
    emit busyChanged();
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

QByteArray RemoteEditManager::hashOf(const QString& path) { return sha256Of(path); }

void RemoteEditManager::report(const QString& text) {
    emit message(text);
    if (!m_hooks.report) return;
    whenUnlocked(this, windowOf(widgetParent(this)), [this, text] {
        if (const auto hook = m_hooks.report) hook(tr("Edit Remote File"), text);
    });
}

void RemoteEditManager::onTransfer(const TransferProgress& p) {
    Item* item = byTransfer(p.id);
    if (item == nullptr || !isFinal(p.state)) return;
    item->transfer = 0;
    const bool ok = p.state == TransferState::Completed;
    if (item->stage == Stage::Downloading) {
        if (!ok) {
            const quint64 id = item->id;
            const QString text = tr("\"%1\" could not be downloaded: %2").arg(item->name, q(p.error.message));
            removeItem(id);
            report(text);
            return;
        }
        item->baseHash = hashOf(item->local);
        item->baseSize = static_cast<std::uint64_t>(QFileInfo(item->local).size());
        item->stage = Stage::StatAfterDownload;
        writeManifest();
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
            const QString remote = q(item->remote.str());
            const QString text = lost ? tr("%1 was not uploaded (the connection was lost); it will be uploaded when the connection is back.").arg(item->name)
                                      : tr("%1 was not uploaded: %2. Save it again to retry.").arg(item->name, q(p.error.message));
            emit busyChanged();
            emit uploaded(remote, false, q(p.error.message));
            emit message(text);
            return;
        }
        item->baseHash = item->uploadingHash;
        item->stage = Stage::StatAfterUpload;
        writeManifest();
        item->request = m_connection ? m_connection->stat(item->remote, true) : 0;
        if (item->request == 0) item->stage = Stage::Pending;  // the new base is unknown: check again at the next chance
        const QString remote = q(item->remote.str());
        const QString text = p.permissionsLost == 0
                                 ? tr("Uploaded %1.").arg(item->name)
                                 : tr("Uploaded %1, but the server refused to restore its old permissions: only your account can open it now.").arg(item->name);
        emit uploaded(remote, true, {});
        emit message(text);
        emit busyChanged();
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
        emit busyChanged();
        return;
    }
    if (item->stage != Stage::Checking) return;
    if (result.error && result.error.kind != SftpErrorKind::NotFound) {
        item->stage = Stage::Pending;
        emit message(tr("%1 was not uploaded: %2").arg(item->name, q(result.error.message)));
        emit busyChanged();
        return;
    }
    const bool gone = result.error.kind == SftpErrorKind::NotFound || !result.info;
    const bool changed = gone || result.info->size != item->baseSize ||
                         (result.info->modified && item->baseModified && *result.info->modified != *item->baseModified);
    if (changed) {
        const std::uint64_t seenSize = gone ? 0 : result.info->size;
        const std::optional<std::int64_t> seenModified = gone ? std::nullopt : result.info->modified;
        RemoteChangedChoice choice = RemoteChangedChoice::KeepRemote;
        if (item->answer && !gone && item->answer->size == seenSize && item->answer->modified == seenModified) {
            // Answered while the connection that made the earlier check ended; the server still has that version.
            choice = item->answer->choice;
            item->answer.reset();
        } else {
            item->answer.reset();
            const auto wait = [this](Item& i) {
                i.stage = Stage::Pending;
                i.dirtyAgain = false;
                m_waitsForUnlock = true;
                emit message(tr("%1 was not uploaded yet: the file on the server changed, and the window is locked.").arg(i.name));
                emit busyChanged();
            };
            if (LockWatch::instance().covers(widgetParent(this))) {
                wait(*item);
                return;
            }
            const quint64 heldBefore = LockWatch::instance().held();
            // Phase 13: the question may run a nested event loop. Meanwhile the connection can end (and be replaced),
            // the file can be dropped and this manager can be destroyed; nothing below uses `item` or `this` before
            // checking. The hook is copied because it is a member of what may be destroyed.
            const quint64 id = item->id;
            const quint64 generation = m_generation;
            const auto hook = m_hooks.remoteChanged;
            const QString path = q(item->remote.str());
            QPointer<RemoteEditManager> self(this);
            item->asking = true;
            emit busyChanged();
            choice = hook ? hook(path) : RemoteChangedChoice::KeepRemote;
            if (!self) return;
            const auto it = m_items.find(id);
            if (it == m_items.end()) {
                emit busyChanged();
                return;
            }
            item = &it->second;
            item->asking = false;
            if (LockWatch::instance().held() != heldBefore && item->stage == Stage::Checking) {
                wait(*item);  // a lock started while it was open: no answer
                return;
            }
            if (generation != m_generation || item->stage != Stage::Checking) {
                // The check belongs to a connection that has ended. Keep the answer for the version the user was asked
                // about and check again on the current connection: the answer is applied only to that same version.
                if (!gone) item->answer = Answer{choice, seenSize, seenModified};
                item->dirtyAgain = false;
                if (item->stage == Stage::Idle || item->stage == Stage::Pending) {
                    item->stage = Stage::Idle;
                    considerUpload(*item);
                }
                emit busyChanged();
                return;
            }
        }
        if (choice == RemoteChangedChoice::KeepRemote) {
            item->stage = Stage::Idle;
            item->dirtyAgain = false;
            emit message(tr("%1 was not uploaded: the file on the server changed since you opened it.").arg(item->name));
            emit busyChanged();
            return;
        }
    }
    startUpload(*item);
}

void RemoteEditManager::onState(SftpState state) {
    if (state != SftpState::Ready) return;
    std::vector<quint64> pending;
    for (auto& [id, item] : m_items) {
        if (item.stage == Stage::Pending) pending.push_back(id);
    }
    for (const quint64 id : pending) {  // considerUpload can ask a question, during which anything may change
        if (auto it = m_items.find(id); it != m_items.end() && it->second.stage == Stage::Pending) {
            it->second.stage = Stage::Idle;
            considerUpload(it->second);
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
    if (item.asking || (item.stage != Stage::Idle && item.stage != Stage::Pending)) {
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
    emit busyChanged();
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
        emit busyChanged();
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

void RemoteEditManager::unwatch(const Item& item) {
    const QStringList paths = {item.local, QFileInfo(item.local).path()};
    for (const QString& p : paths) {
        if (m_watcher.files().contains(p) || m_watcher.directories().contains(p)) m_watcher.removePath(p);
    }
}

}  // namespace st::ui

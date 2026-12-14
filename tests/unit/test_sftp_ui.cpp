// Offscreen tests of the SFTP Qt layer: directory/transfer models, the browser widget, the controller (saved sessions, stored
// credentials, local-shell refusal), reconnect, MainWindow integration and SFTP running next to a live SSH terminal.
#include <QApplication>
#include <QDockWidget>
#include <QPushButton>
#include <QTreeView>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTableView>

#include "app/Settings.h"
#include "common/Logger.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "sftp/SftpConnection.h"
#include "sftp/SftpDirectoryModel.h"
#include "sftp/SftpTransferModel.h"
#include "drop_target.h"
#include "sftp_fixture.h"
#include "ui/ActiveTerminal.h"
#include "ui/MainWindow.h"
#include "ui/WindowManager.h"
#include "ui/SessionBrowser.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"

using namespace st::sftp;
using namespace st::ui;
using sshtest::PyServer;

namespace {
constexpr const char* kPassword = "ZXQ-SFTPUI-PW-91c4e7-Correct";

SftpFileInfo file(const char* name, std::uint64_t size = 1, std::int64_t mtime = 1700000000, SftpFileType t = SftpFileType::Regular) {
    SftpFileInfo i;
    i.name = name;
    i.type = t;
    i.size = size;
    i.hasSize = true;
    i.modified = mtime;
    i.permissions.mode = (t == SftpFileType::Directory ? 040755 : 0100644);
    i.permissions.known = true;
    return i;
}
SftpFileInfo dir(const char* name) { return file(name, 0, 1700000000, SftpFileType::Directory); }
SftpPath rp(const QString& s) { return *SftpPath::parse(s.toStdString()); }
}  // namespace

class SftpUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    QString m_root, m_work;
    PyServer m_server;
    std::shared_ptr<st::security::HostKeyStore> m_store = std::make_shared<st::security::InMemoryHostKeyStore>();
    int m_counter = 0;

    struct Answers {
        bool confirmDelete = true;
        int confirmCalls = 0;
        std::optional<QString> prompt;
        QStringList reports;
        QStringList uploadFiles;
        QString uploadFolder;
        QString downloadFolder;
        std::optional<ConflictPolicy> conflict = ConflictPolicy::Skip;
        int conflictCalls = 0;
        QStringList conflictNames;
    };
    std::shared_ptr<Answers> m_answers = std::make_shared<Answers>();

    void wireDialogs(SftpBrowser& b) {
        auto a = m_answers;
        b.dialogs().confirm = [a](const QString&, const QString&, bool) { ++a->confirmCalls; return a->confirmDelete; };
        b.dialogs().prompt = [a](const QString&, const QString&, const QString&) { return a->prompt; };
        b.dialogs().report = [a](const QString&, const QString& t) { a->reports << t; };
        b.dialogs().pickUploadFiles = [a] { return a->uploadFiles; };
        b.dialogs().pickUploadFolder = [a] { return a->uploadFolder; };
        b.dialogs().pickDownloadFolder = [a](const QString&) { return a->downloadFolder; };
        b.dialogs().resolveConflicts = [a](const QStringList& names, bool) {
            ++a->conflictCalls;
            a->conflictNames = names;
            return a->conflict;
        };
    }

    QString fresh() {
        const QString name = QStringLiteral("u%1").arg(++m_counter);
        QDir().mkpath(m_root + "/" + name);
        return name;
    }

    // A connection + browser pair wired like the application does it, pointing at the test server.
    struct Pair {
        std::unique_ptr<SftpConnection> connection;
        std::unique_ptr<SftpBrowser> browser;
    };
    Pair open(const QString& startPath = QString(), int port = 0) {
        Pair p;
        auto cfg = sftptest::passwordConfig(static_cast<quint16>(port ? port : m_server.port()));
        p.connection = std::make_unique<SftpConnection>(cfg, m_store);
        p.connection->setCredentials(st::security::SecureString(kPassword), {});
        p.browser = std::make_unique<SftpBrowser>();
        wireDialogs(*p.browser);
        p.browser->setStartPath(startPath);
        p.browser->resize(900, 600);
        p.browser->show();
        p.browser->setConnection(p.connection.get());
        p.connection->open();
        return p;
    }
    static bool listed(SftpBrowser& b, const QString& path) {
        return b.isReady() && !b.directoryModel()->loading() && b.currentPath().str() == path.toStdString() && b.directoryModel()->requestId() != 0;
    }
    static QModelIndex rowOf(SftpBrowser& b, const char* name) {
        const int r = b.directoryModel()->rowOf(name);
        return r >= 0 ? b.directoryModel()->index(r, 0) : QModelIndex();
    }
    static void select(SftpBrowser& b, std::initializer_list<const char*> names) {
        b.directoryView()->clearSelection();
        for (const char* n : names) {
            const QModelIndex i = rowOf(b, n);
            b.directoryView()->selectionModel()->select(i, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
    }
    static QString localText(const QString& p) { QFile f(p); return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString(); }

private slots:
    void initTestCase() {
        qunsetenv("SSH_AUTH_SOCK");
        if (sshtest::pythonWithAsyncssh().isEmpty()) {
            QSKIP("needs python with asyncssh (see docs/ssh/testing.md)");
        }
        m_root = m_dir.filePath("root");
        m_work = m_dir.filePath("work");
        QDir().mkpath(m_root);
        QDir().mkpath(m_work);
        QVERIFY(m_server.start({"--host-key", m_dir.filePath("hostkey"), "--password", kPassword, "--sftp-root", m_root}));
    }
    void cleanupTestCase() { m_server.stop(); }
    void init() { *m_answers = Answers(); }

    // ------------------------------------------------------------------------------ directory model

    void modelSortsDirectoriesFirstAndLocally() {
        SftpDirectoryModel m;
        m.beginLoad(rp("/x"), 7);
        m.appendChunk(7, {file("b.txt", 300, 100), dir("zdir"), file("a.txt", 100, 300), file("C.txt", 200, 200), dir("Adir")}, true, {});
        QCOMPARE(m.rowCount(), 6);  // five entries + ".."
        QVERIFY(m.isParentRow(m.index(0, 0)));
        const auto names = [&] {
            QStringList out;
            for (int r = 1; r < m.rowCount(); ++r) out << m.data(m.index(r, 0)).toString();
            return out;
        };
        m.sort(SftpDirectoryModel::Name, Qt::AscendingOrder);
        QCOMPARE(names(), (QStringList{"Adir", "zdir", "a.txt", "b.txt", "C.txt"}));  // directories first, case-insensitive
        m.sort(SftpDirectoryModel::Name, Qt::DescendingOrder);
        QCOMPARE(names(), (QStringList{"zdir", "Adir", "C.txt", "b.txt", "a.txt"}));  // directories still first
        m.sort(SftpDirectoryModel::Size, Qt::AscendingOrder);
        QCOMPARE(names().mid(2), (QStringList{"a.txt", "C.txt", "b.txt"}));
        m.sort(SftpDirectoryModel::Modified, Qt::DescendingOrder);
        QCOMPARE(names().mid(2), (QStringList{"a.txt", "C.txt", "b.txt"}));
        m.sort(SftpDirectoryModel::Type, Qt::AscendingOrder);
        QVERIFY(m.isParentRow(m.index(0, 0)));  // ".." never moves
    }

    void sortingKeepsTheSelectedEntrySelected() {
        SftpDirectoryModel m;
        m.beginLoad(rp("/x"), 1);
        m.appendChunk(1, {file("a", 3), file("b", 1), file("c", 2)}, true, {});
        QPersistentModelIndex pi(m.index(m.rowOf("b"), 0));
        m.sort(SftpDirectoryModel::Size, Qt::AscendingOrder);
        QCOMPARE(m.data(pi).toString(), QStringLiteral("b"));
        m.sort(SftpDirectoryModel::Size, Qt::DescendingOrder);
        QCOMPARE(m.data(pi).toString(), QStringLiteral("b"));
    }

    void modelIgnoresStaleChunksAndReportsErrors() {
        SftpDirectoryModel m;
        m.beginLoad(rp("/a"), 1);
        m.beginLoad(rp("/b"), 2);  // the user navigated on
        m.appendChunk(1, {file("old")}, true, {});
        QCOMPARE(m.entryCount(), 0);
        QVERIFY(m.loading());
        QSignalSpy finished(&m, &SftpDirectoryModel::loadFinished);
        m.appendChunk(2, {}, true, SftpError{SftpErrorKind::PermissionDenied, "nope", {}});
        QVERIFY(!m.loading());
        QCOMPARE(m.error().kind, SftpErrorKind::PermissionDenied);
        QCOMPARE(finished.count(), 1);
        m.appendChunk(2, {file("late")}, true, {});  // after the end: ignored
        QCOMPARE(m.entryCount(), 0);
    }

    void rootHasNoParentRowAndSymlinksAreDistinct() {
        SftpDirectoryModel m;
        m.beginLoad(SftpPath::root(), 1);
        SftpFileInfo link = file("lnk", 1);
        link.type = SftpFileType::Symlink;
        link.linkTarget = "somewhere";
        link.linkTargetIsDirectory = true;
        m.appendChunk(1, {link, file("f")}, true, {});
        QCOMPARE(m.rowCount(), 2);  // no ".." at the root
        const QModelIndex li = m.index(m.rowOf("lnk"), SftpDirectoryModel::Type);
        QVERIFY(m.data(li).toString().contains("Symbolic link"));
        QVERIFY(m.data(li, SftpDirectoryModel::IsNavigableRole).toBool());
        QVERIFY(m.data(li, Qt::ToolTipRole).toString().contains("somewhere"));
        QVERIFY(m.entryAt(li)->type != SftpFileType::Directory);
    }

    void twentyThousandEntriesLoadInBoundedChunksQuickly() {
        SftpDirectoryModel m;
        m.beginLoad(rp("/big"), 1);
        QElapsedTimer t;
        t.start();
        std::vector<SftpFileInfo> chunk;
        int rowsInserted = 0;
        connect(&m, &QAbstractItemModel::rowsInserted, this, [&] { ++rowsInserted; });
        for (int i = 0; i < 20000; ++i) {
            chunk.push_back(file(("file" + std::to_string(i)).c_str(), static_cast<std::uint64_t>(i)));
            if (chunk.size() == 500) {
                m.appendChunk(1, chunk, false, {});
                chunk.clear();
            }
        }
        m.appendChunk(1, chunk, true, {});
        const qint64 load = t.elapsed();
        t.restart();
        m.sort(SftpDirectoryModel::Size, Qt::DescendingOrder);
        const qint64 sort = t.elapsed();
        qInfo() << "20,000 entries: load" << load << "ms in" << rowsInserted << "inserts, sort" << sort << "ms";
        QCOMPARE(m.entryCount(), 20000);
        QCOMPARE(rowsInserted, 40);  // 40 chunks, not 20,000 single-row updates
#if !defined(__SANITIZE_ADDRESS__)  // sanitizer builds are far slower; the timing bound is for normal builds
        QVERIFY2(load < 2000 && sort < 2000, "model operations must stay fast");
#endif
        QCOMPARE(m.data(m.index(1, 0)).toString(), QStringLiteral("file19999"));
    }

    void sizeFormatting() {
        QCOMPARE(SftpDirectoryModel::formatSize(0), QStringLiteral("0 B"));
        QCOMPARE(SftpDirectoryModel::formatSize(1536), QStringLiteral("1.5 KB"));
        QCOMPARE(SftpDirectoryModel::formatSize(12ull << 20), QStringLiteral("12 MB"));
    }

    // ----------------------------------------------------------------------------- transfer model

    void transferModelTracksProgressAndClearsFinished() {
        SftpTransferModel m;
        TransferProgress p;
        p.id = 1;
        p.name = "a.bin";
        p.direction = TransferDirection::Upload;
        p.state = TransferState::Running;
        p.bytesTotal = 1000;
        p.bytesDone = 250;
        p.bytesPerSecond = 2.4 * 1024 * 1024;
        m.update(p);
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(m.data(m.index(0, SftpTransferModel::Progress), SftpTransferModel::PercentRole).toInt(), 25);
        QVERIFY(m.data(m.index(0, SftpTransferModel::Speed)).toString().contains("MB/s"));
        p.id = 2;
        p.bytesTotal = 0;  // unknown size
        p.bytesDone = 5000;
        m.update(p);
        QCOMPARE(m.data(m.index(1, SftpTransferModel::Progress), SftpTransferModel::PercentRole).toInt(), -1);
        QVERIFY(m.data(m.index(1, SftpTransferModel::Size)).toString().contains("transferred"));
        p.id = 1;
        p.state = TransferState::Completed;
        p.bytesDone = 1000;
        p.bytesTotal = 1000;
        m.update(p);
        QCOMPARE(m.activeCount(), 1);
        QVERIFY(m.hasFinished());
        m.clearFinished();
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(m.idAt(0), TransferId(2));
    }

    // ------------------------------------------------------------------------------------- browser

    void browserShowsLoadingThenTheHomeDirectoryAndNavigates() {
        const QString d = fresh();
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/sub/inner.txt", "inner"));
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/top.txt", "top"));
        auto p = open("/" + d);
        QVERIFY(p.browser->overlayText().contains("Connect") || p.browser->overlayText().contains("Negotiat") || p.browser->overlayText().contains("Authent") || p.browser->overlayText().contains("Loading") || p.browser->overlayText().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        QCOMPARE(p.browser->pathEdit()->text(), "/" + d);
        QVERIFY(p.browser->directoryModel()->contains("sub") && p.browser->directoryModel()->contains("top.txt"));
        QVERIFY(p.browser->overlayText().isEmpty());
        // enter a sub directory through the table, then go back with ".."
        p.browser->openItem(rowOf(*p.browser, "sub"));
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d + "/sub"), 20000);
        QVERIFY(p.browser->directoryModel()->contains("inner.txt"));
        p.browser->openItem(p.browser->directoryModel()->index(0, 0));  // ".."
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 20000);
        // typed paths, relative paths, up and refresh
        p.browser->navigateText("sub");
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d + "/sub"), 20000);
        p.browser->goUp();
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 20000);
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/new.txt", "n"));
        QVERIFY(!p.browser->directoryModel()->contains("new.txt"));
        p.browser->refresh();
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->directoryModel()->contains("new.txt"), 20000);  // refreshed from the server
        p.browser->navigateText("/");
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/"), 20000);
        QVERIFY(p.browser->directoryModel()->rowCount() >= 1);
        QVERIFY(!p.browser->pathEdit()->text().isEmpty());
    }

    void browserStartsInTheHomeDirectoryWhenNoStartPathIsGiven() {
        auto p = open();
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/"), 30000);  // the test server's home is its root
    }

    void emptyMissingAndForbiddenDirectoriesAreExplained() {
        const QString d = fresh();
        QDir().mkpath(m_root + "/" + d + "/empty");
        QDir().mkpath(m_root + "/" + d + "/denied_here");
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        p.browser->navigateText("empty");
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d + "/empty"), 20000);
        QCOMPARE(p.browser->overlayText(), QStringLiteral("This folder is empty."));
        p.browser->navigateText("denied_here");
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->overlayText().contains("denied", Qt::CaseInsensitive), 20000);
        p.browser->navigateText("/" + d + "/nope");
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->overlayText().contains("No such", Qt::CaseInsensitive), 20000);
        // the session is fine and ".." takes us back
        QVERIFY(p.browser->isReady());
        p.browser->goUp();
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 20000);
    }

    void createFolderRenameAndDelete() {
        const QString d = fresh();
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/victim.txt", "v"));
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        // invalid names are refused without touching the server
        m_answers->prompt = QStringLiteral("a/b");
        p.browser->createFolder();
        QCOMPARE(m_answers->reports.size(), 1);
        QVERIFY(!QFileInfo::exists(m_root + "/" + d + "/a"));
        m_answers->prompt = QStringLiteral("..");
        p.browser->createFolder();
        QCOMPARE(m_answers->reports.size(), 2);
        m_answers->prompt = QStringLiteral("made");
        p.browser->createFolder();
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->directoryModel()->contains("made"), 20000);
        QVERIFY(QFileInfo(m_root + "/" + d + "/made").isDir());
        // rename
        select(*p.browser, {"victim.txt"});
        m_answers->prompt = QStringLiteral("renamed 日本.txt");
        p.browser->renameSelected();
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->directoryModel()->contains("renamed 日本.txt"), 20000);
        QVERIFY(!p.browser->directoryModel()->contains("victim.txt"));
        QVERIFY(QFileInfo::exists(m_root + "/" + d + "/renamed 日本.txt"));
        // renaming onto an existing name is refused locally
        select(*p.browser, {"renamed 日本.txt"});
        m_answers->prompt = QStringLiteral("made");
        const int before = m_answers->reports.size();
        p.browser->renameSelected();
        QCOMPARE(m_answers->reports.size(), before + 1);
        // delete: declined first, then confirmed
        select(*p.browser, {"renamed 日本.txt"});
        m_answers->confirmDelete = false;
        p.browser->deleteSelected();
        QCOMPARE(m_answers->confirmCalls, 1);
        QVERIFY(QFileInfo::exists(m_root + "/" + d + "/renamed 日本.txt"));
        m_answers->confirmDelete = true;
        p.browser->deleteSelected();
        QTRY_VERIFY_WITH_TIMEOUT(!p.browser->directoryModel()->contains("renamed 日本.txt"), 20000);
        QVERIFY(!QFileInfo::exists(m_root + "/" + d + "/renamed 日本.txt"));
    }

    void deletingAFolderNeedsAnExtraExplicitConfirmationAndNeverFollowsLinks() {
        const QString d = fresh();
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/tree/a/b.txt", "b"));
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        select(*p.browser, {"tree"});
        m_answers->confirmCalls = 0;
        m_answers->confirmDelete = true;
        p.browser->deleteSelected();
        QCOMPARE(m_answers->confirmCalls, 2);  // the delete confirmation AND the separate recursive-delete confirmation
        QTRY_VERIFY_WITH_TIMEOUT(!p.browser->directoryModel()->contains("tree"), 20000);
        QVERIFY(!QFileInfo::exists(m_root + "/" + d + "/tree"));
    }

    void uploadAndDownloadThroughTheBrowserWithConflictHandling() {
        const QString d = fresh();
        QVERIFY(sftptest::writeFile(m_work + "/up1.txt", "ONE"));
        QVERIFY(sftptest::writeFile(m_work + "/up2.txt", "TWO"));
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/up2.txt", "REMOTE-OLD"));
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        m_answers->conflict = ConflictPolicy::Skip;
        p.browser->uploadFiles({m_work + "/up1.txt", m_work + "/up2.txt"});
        QCOMPARE(m_answers->conflictCalls, 1);  // ONE question for the whole batch
        QCOMPARE(m_answers->conflictNames, QStringList{"up2.txt"});
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->rowCount() == 2 && p.browser->transferModel()->activeCount() == 0, 30000);
        QCOMPARE(localText(m_root + "/" + d + "/up1.txt"), QStringLiteral("ONE"));
        QCOMPARE(localText(m_root + "/" + d + "/up2.txt"), QStringLiteral("REMOTE-OLD"));  // skipped, not overwritten
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->directoryModel()->contains("up1.txt"), 20000);  // the listing refreshed itself
        // a cancelled conflict dialog cancels the whole batch
        m_answers->conflict = std::nullopt;
        const int rows = p.browser->transferModel()->rowCount();
        p.browser->uploadFiles({m_work + "/up2.txt"});
        QCOMPARE(p.browser->transferModel()->rowCount(), rows);
        // download two files, one of which exists locally; Rename keeps both
        QDir().mkpath(m_work + "/dl_" + d);
        QVERIFY(sftptest::writeFile(m_work + "/dl_" + d + "/up1.txt", "LOCALOLD"));
        select(*p.browser, {"up1.txt", "up2.txt"});
        m_answers->conflict = ConflictPolicy::Rename;
        p.browser->downloadSelected(m_work + "/dl_" + d);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_work + "/dl_" + d + "/up2.txt") && QFileInfo::exists(m_work + "/dl_" + d + "/up1 (1).txt"), 30000);
        QCOMPARE(localText(m_work + "/dl_" + d + "/up1.txt"), QStringLiteral("LOCALOLD"));
        QCOMPARE(localText(m_work + "/dl_" + d + "/up1 (1).txt"), QStringLiteral("ONE"));
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->activeCount() == 0, 20000);
        QVERIFY(p.browser->transferModel()->hasFinished());
        p.browser->clearFinishedTransfers();
        QTRY_COMPARE_WITH_TIMEOUT(p.browser->transferModel()->rowCount(), 0, 5000);
    }

    // Phase 9: files and folders dropped from Explorer are uploaded into the current directory; other drops are refused.
    void droppingLocalFilesAndFoldersUploadsThem() {
        const QString d = fresh();
        QVERIFY(sftptest::writeFile(m_work + "/drop1.txt", "DROPPED"));
        QDir().mkpath(m_work + "/dropdir_" + d + "/inner");
        QVERIFY(sftptest::writeFile(m_work + "/dropdir_" + d + "/inner/deep.txt", "DEEP"));
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        QWidget* viewport = p.browser->directoryView()->viewport();
        auto drop = [&](const QList<QUrl>& urls) {
            QMimeData mime;
            mime.setUrls(urls);
            const QPointF at(50, 50);
            QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &enter);
            if (!enter.isAccepted()) return false;
            QDropEvent dropEvent(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &dropEvent);
            return dropEvent.isAccepted();
        };
        QVERIFY(!drop({QUrl("https://example.com/x.txt")}));  // only local files
        QVERIFY(drop({QUrl::fromLocalFile(m_work + "/drop1.txt"), QUrl::fromLocalFile(m_work + "/dropdir_" + d)}));
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->rowCount() == 2 && p.browser->transferModel()->activeCount() == 0, 30000);
        QCOMPARE(localText(m_root + "/" + d + "/drop1.txt"), QStringLiteral("DROPPED"));
        QCOMPARE(localText(m_root + "/" + d + "/dropdir_" + d + "/inner/deep.txt"), QStringLiteral("DEEP"));
    }

    // Phase 9: a drag of remote rows to Explorer downloads only when the drop target asks for the file list.
    void draggingToExplorerDownloadsWhenTheDataIsRequested() {
        const QString d = fresh();
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/a.txt", "AAA"));
        QDir().mkpath(m_root + "/" + d + "/folder");
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/folder/b.txt", "BBB"));
        QString tempFolder;
        {
            auto p = open("/" + d);
            QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d) && p.browser->directoryModel()->contains("folder"), 30000);
            select(*p.browser, {"a.txt", "folder"});
            std::unique_ptr<QMimeData> mime(p.browser->createDragData());
            QVERIFY(mime->hasFormat("text/uri-list"));
            QCOMPARE(p.browser->transferModel()->rowCount(), 0);  // nothing happens until the target asks
            const QList<QUrl> urls = mime->urls();
            QCOMPARE(urls.size(), 2);
            QCOMPARE(p.browser->transferModel()->rowCount(), 2);
            for (const QUrl& u : urls) QVERIFY(u.isLocalFile());
            const QString a = urls[0].toLocalFile().endsWith("a.txt") ? urls[0].toLocalFile() : urls[1].toLocalFile();
            const QString folder = urls[0].toLocalFile().endsWith("folder") ? urls[0].toLocalFile() : urls[1].toLocalFile();
            QCOMPARE(localText(a), QStringLiteral("AAA"));
            QCOMPARE(localText(folder + "/b.txt"), QStringLiteral("BBB"));
            QCOMPARE(mime->urls(), urls);  // asked again: the same copies, no second download
            QCOMPARE(p.browser->transferModel()->rowCount(), 2);
            tempFolder = QFileInfo(a).absolutePath();
            QVERIFY(QFileInfo(tempFolder).fileName().startsWith("SecureTerminal-drag-"));
        }
        QVERIFY(!QFileInfo::exists(tempFolder));  // removed with the browser
    }

    // Phase 10: a drag of plain files offers Explorer virtual files. Nothing is downloaded when the drag starts; the
    // download begins when the drop target asks for the contents, the stream is handed out at once, and the target's
    // reads wait for the data without running on (or stalling) the GUI thread.
    void draggingFilesToExplorerUsesVirtualFiles() {
        (void)OleInitialize(nullptr);
        const QString d = fresh();
        const QByteArray payload = sftptest::pseudoRandom(24 * 1024 * 1024, 77);
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/big.bin", payload));
        QDir().mkpath(m_root + "/" + d + "/folder");
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d) && p.browser->directoryModel()->contains("big.bin") &&
                                     p.browser->directoryModel()->contains("folder"), 30000);
        select(*p.browser, {"big.bin", "folder"});
        QVERIFY(p.browser->createVirtualFileData() == nullptr);  // folders keep the Phase 9 file-list drag
        select(*p.browser, {"big.bin"});
        IDataObject* data = p.browser->createVirtualFileData();
        QVERIFY(data != nullptr);
        QCOMPARE(p.browser->transferModel()->rowCount(), 0);  // nothing happens until the target asks
        droptest::TargetThread target(data);
        QVERIFY(target.ok());
        std::atomic<qint64> streamMs{-1};
        QElapsedTimer clock;
        clock.start();
        auto result = target.run([&](IDataObject* remote) -> QByteArray {
            FORMATETC fmt{droptest::cf(CFSTR_FILECONTENTS), nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM};
            STGMEDIUM medium{};
            if (FAILED(remote->GetData(&fmt, &medium))) return "GETDATA FAILED";
            streamMs = clock.elapsed();
            QByteArray bytes = droptest::readAll(medium.pstm);
            ReleaseStgMedium(&medium);
            return bytes;
        });
        // The GUI thread keeps running its event loop while the target reads; record the longest gap between turns.
        qint64 worstGap = 0;
        QElapsedTimer turn;
        turn.start();
        while (result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready && clock.elapsed() < 120000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            worstGap = std::max(worstGap, turn.restart());
        }
        QCOMPARE(result.wait_for(std::chrono::milliseconds(0)), std::future_status::ready);
        const qint64 totalMs = clock.elapsed();
        const QByteArray got = result.get();
        QCOMPARE(got.size(), payload.size());
        QVERIFY(got == payload);
        QCOMPARE(p.browser->transferModel()->rowCount(), 1);
        qInfo() << "virtual-file drag: stream handed out after" << streamMs.load() << "ms, 24 MiB read after" << totalMs
                << "ms, worst GUI gap" << worstGap << "ms";
        QVERIFY2(streamMs.load() >= 0 && streamMs.load() < totalMs, "the stream must be handed out before the data is there");
        QVERIFY2(worstGap < 250, qPrintable(QString::number(worstGap)));
        target.finish();
        data->Release();
    }

    void downloadSkipsSymlinksAndUnsafeNamesInsteadOfFollowingOrCreatingThem() {
        const QString d = fresh();
        QDir().mkpath(m_root + "/" + d + "/linkhost");
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/linkhost/real.txt", "real"));
        auto p = open("/" + d + "/linkhost");
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d + "/linkhost"), 30000);
        QVERIFY(p.browser->directoryModel()->contains("linkdir"));
        select(*p.browser, {"linkdir", "real.txt", "CON", "stream:ads"});
        QDir().mkpath(m_work + "/safe_" + d);
        m_answers->conflict = ConflictPolicy::Fail;
        p.browser->downloadSelected(m_work + "/safe_" + d);
        QVERIFY2(!m_answers->reports.isEmpty(), "the user is told about what was not downloaded");
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_work + "/safe_" + d + "/real.txt"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->activeCount() == 0, 20000);
        QCOMPARE(QDir(m_work + "/safe_" + d).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size(), 1);
    }

    void doubleClickingAFileOffersADownloadAndNeverOpensIt() {
        const QString d = fresh();
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/readme.txt", "hello"));
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        m_answers->confirmDelete = false;  // answer "No" to the download offer
        p.browser->openItem(rowOf(*p.browser, "readme.txt"));
        QCOMPARE(m_answers->confirmCalls, 1);
        QCOMPARE(p.browser->transferModel()->rowCount(), 0);  // nothing was transferred, nothing was opened
    }

    void permissionsDialogValidatesInput() {
        const QString d = fresh();
        QVERIFY(sftptest::writeFile(m_root + "/" + d + "/p.txt", "p"));
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        select(*p.browser, {"p.txt"});
        m_answers->prompt = QStringLiteral("9zz");
        p.browser->editPermissions();
        QCOMPARE(m_answers->reports.size(), 1);
        m_answers->prompt = QStringLiteral("444");
        p.browser->editPermissions();
        QTRY_VERIFY_WITH_TIMEOUT((QFile::permissions(m_root + "/" + d + "/p.txt") & QFileDevice::WriteOwner) == 0, 20000);
    }

    void transferCancellationFromTheBrowser() {
        const QString d = fresh();
        sftptest::writeLargeFile(m_work + "/big_ui.bin", 60ll << 20);
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        p.browser->uploadFiles({m_work + "/big_ui.bin"});
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->rowCount() == 1 && p.browser->transferModel()->find(p.browser->transferModel()->idAt(0)) &&
                                     p.browser->transferModel()->find(p.browser->transferModel()->idAt(0))->bytesDone > 0, 30000);
        p.browser->transferView()->selectRow(0);
        QVERIFY(p.browser->transferView()->selectionModel()->hasSelection());
        p.browser->cancelSelectedTransfers();
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->find(p.browser->transferModel()->idAt(0))->state == TransferState::Cancelled, 20000);
        QVERIFY(!QFileInfo::exists(m_root + "/" + d + "/big_ui.bin"));
        QVERIFY(p.browser->isReady());
        QFile::remove(m_work + "/big_ui.bin");
    }

    void theEventLoopStaysResponsiveDuringALargeTransfer() {
        const QString d = fresh();
        sftptest::writeLargeFile(m_work + "/resp.bin", 80ll << 20);
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        p.browser->uploadFiles({m_work + "/resp.bin"});
        qint64 worst = 0, ticks = 0;
        QElapsedTimer total, tick;
        total.start();
        tick.start();
        QTimer probe;
        probe.setInterval(10);
        connect(&probe, &QTimer::timeout, this, [&] {
            worst = std::max(worst, tick.restart());
            ++ticks;
        });
        probe.start();
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->rowCount() == 1 && p.browser->transferModel()->activeCount() == 0, 120000);
        probe.stop();
        qInfo() << "GUI event-loop latency during an 80 MB upload: worst gap" << worst << "ms over" << ticks << "ticks in" << total.elapsed() << "ms";
        QVERIFY2(worst < 400, qPrintable(QStringLiteral("the GUI thread stalled for %1 ms").arg(worst)));
        QFile::remove(m_work + "/resp.bin");
    }

    void connectionLossShowsDisconnectedStateAndOffersReconnect() {
        PyServer victim;
        QVERIFY(victim.start({"--host-key", m_dir.filePath("victimkey"), "--password", kPassword, "--sftp-root", m_root}));
        const QString d = fresh();
        auto p = open("/" + d, victim.port());
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        victim.stop();
        QTRY_VERIFY_WITH_TIMEOUT(!p.browser->isReady(), 20000);
        QVERIFY(p.browser->statusText().contains("Disconnected"));
        QVERIFY(p.connection->isFinished() || p.connection->state() == SftpState::Failed || p.connection->state() == SftpState::Closed);
        QVERIFY(p.connection->lastError().kind == SftpErrorKind::ConnectionLost);
        // operations are refused politely, nothing crashes
        p.browser->refresh();
        QVERIFY(!p.browser->isReady());
    }

    // -------------------------------------------------------------------------------- controller

    void controllerOpensSavedSessionsUsingTheStoredPassword() {
        auto credentials = std::make_shared<st::security::InMemoryCredentialStore>();
        const auto db = std::filesystem::path(m_dir.path().toStdWString()) / L"sessions.db";
        auto opened = st::sessions::SessionManager::open(db, credentials);
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        st::sessions::SavedSession s;
        s.name = "Test server";
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_server.port();
        s.ssh.username = "tester";
        s.ssh.auth = st::sessions::SshAuthMethod::Password;
        s.ssh.hostKeyPolicy = st::sessions::KnownHostPolicy::AcceptNew;
        const QString d = fresh();
        s.ssh.sftpStartPath = "/" + d.toStdString();
        const auto saved = manager->createSession(s);
        QVERIFY(saved.ok());
        QVERIFY(manager->setSecret(saved.value().id, st::security::SecureString(kPassword)).ok());
        st::sessions::SavedSession local;
        local.name = "Local";
        local.protocol = st::sessions::Protocol::LocalShell;
        const auto localSaved = manager->createSession(local);
        QVERIFY(localSaved.ok());

        SftpController c;
        c.setSessionManager(manager.get());
        c.setHostKeyProvider([this] { return m_store; });
        c.setDialogsFactory([this](SftpBrowser& b) { wireDialogs(b); });
        QSignalSpy openedSpy(&c, &SftpController::opened);
        QSignalSpy errors(&c, &SftpController::errorOccurred);
        // local shells never get SFTP
        QVERIFY(!c.openForSaved(QString::fromStdString(localSaved.value().id)));
        QCOMPARE(errors.count(), 1);
        QVERIFY(errors.takeFirst().first().toString().contains("SSH"));
        // a missing session is reported, never replaced by another
        QVERIFY(!c.openForSaved("00000000-0000-4000-8000-0000000000aa"));
        QCOMPARE(errors.count(), 1);
        // a saved SSH session opens; the stored password is used without any prompt (the interaction would block otherwise)
        const auto id = c.openForSaved(QString::fromStdString(saved.value().id));
        QVERIFY(id);
        QCOMPARE(openedSpy.count(), 1);
        SftpBrowser* browser = c.browser(*id);
        QVERIFY(browser != nullptr);
        QCOMPARE(browser->title(), QStringLiteral("Test server"));
        browser->resize(800, 500);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*browser, "/" + d), 30000);  // the session's SFTP start directory was honoured
        // the saved session was marked as used; the credential never became part of the controller's state
        QVERIFY(manager->getSession(saved.value().id).value().lastUsedAt.has_value());
        // two browsers for the same saved session are two independent connections
        const auto id2 = c.openForSaved(QString::fromStdString(saved.value().id));
        QVERIFY(id2 && *id2 != *id);
        QVERIFY(c.connection(*id) != c.connection(*id2));
        QSignalSpy closedSpy(&c, &SftpController::closed);
        c.close(*id);
        QCOMPARE(closedSpy.count(), 1);
        QVERIFY(c.browser(*id) == nullptr);
        QVERIFY(c.browser(*id2) != nullptr);  // closing one leaves the other alone
        QTRY_VERIFY_WITH_TIMEOUT(listed(*c.browser(*id2), "/" + d), 30000);
        c.shutdown();
        QCOMPARE(c.count(), 0);
    }

    void controllerReconnectCreatesAFreshConnectionInTheSameBrowser() {
        SftpController c;
        c.setHostKeyProvider([this] { return m_store; });
        c.setDialogsFactory([this](SftpBrowser& b) { wireDialogs(b); });
        auto cfg = sftptest::passwordConfig(m_server.port());
        // no stored secret for an unsaved connection: the first password attempt would prompt, so use a key-less server
        // with password auth and answer through the preset path of the controller's connection
        const auto id = c.openForConfig(cfg, "Quick", "/");
        QVERIFY(id);
        SftpConnection* first = c.connection(*id);
        first->setCredentials(st::security::SecureString(kPassword), {});  // consumed by the first attempt only
        SftpBrowser* browser = c.browser(*id);
        browser->resize(700, 400);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*browser, "/"), 30000);
        first->abort();
        QTRY_VERIFY_WITH_TIMEOUT(!browser->isReady(), 20000);
        // manual reconnect: a new connection object, the same browser widget
        c.connection(*id)->setCredentials({}, {});
        QVERIFY(c.reconnect(*id));
        SftpConnection* second = c.connection(*id);
        QVERIFY(second != nullptr);  // not compared with `first`: that object is freed and its address may be reused
        QCOMPARE(c.browser(*id), browser);
        second->setCredentials(st::security::SecureString(kPassword), {});
        QTRY_VERIFY_WITH_TIMEOUT(listed(*browser, "/"), 30000);
        c.shutdown();
    }

    // -------------------------------------------------------------------------- main window

    void mainWindowHostsSftpBrowsersAndOffersSftpOnlyForSshSessions() {
        auto credentials = std::make_shared<st::security::InMemoryCredentialStore>();
        const auto db = std::filesystem::path(m_dir.path().toStdWString()) / L"mw.db";
        auto opened = st::sessions::SessionManager::open(db, credentials);
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        st::sessions::SavedSession s;
        s.name = "SSH one";
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_server.port();
        s.ssh.username = "tester";
        s.ssh.auth = st::sessions::SshAuthMethod::Password;
        s.ssh.hostKeyPolicy = st::sessions::KnownHostPolicy::AcceptNew;
        const auto saved = manager->createSession(s);
        QVERIFY(manager->setSecret(saved.value().id, st::security::SecureString(kPassword)).ok());
        st::sessions::SavedSession l;
        l.name = "Local one";
        l.protocol = st::sessions::Protocol::LocalShell;
        const auto localSaved = manager->createSession(l);

        st::app::Settings settings(m_dir.filePath("ui-settings.ini"));
        MainWindow w(settings);
        w.controller().setDataDirectory(m_dir.path());
        w.setSessionManager(manager.get());
        w.sftp().setDialogsFactory([this](SftpBrowser& b) { wireDialogs(b); });
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QVERIFY(w.sftpDock()->isHidden());
        // the Sessions dock offers SFTP for SSH sessions only
        auto* sessions = w.findChild<SessionBrowser*>();
        QVERIFY(sessions != nullptr);
        sessions->view()->setCurrentIndex(sessions->model()->indexOf(localSaved.value().id));
        QVERIFY(!sessions->selectedIsSsh());
        QSignalSpy requested(sessions, &SessionBrowser::sftpRequested);
        sessions->openSftpForSelected();
        QCOMPARE(requested.count(), 0);
        sessions->view()->setCurrentIndex(sessions->model()->indexOf(saved.value().id));
        QVERIFY(sessions->selectedIsSsh());
        sessions->openSftpForSelected();
        QCOMPARE(requested.count(), 1);
        QCOMPARE(w.sftpTabs()->count(), 1);
        QVERIFY(w.sftpDock()->isVisible());
        QCOMPARE(w.tabCount(), 0);  // SFTP never created a terminal tab
        auto* browser = qobject_cast<SftpBrowser*>(w.sftpTabs()->widget(0));
        QVERIFY(browser != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(browser->isReady(), 30000);
        // closing the tab closes the browser
        w.sftpTabs()->tabCloseRequested(0);
        QCOMPARE(w.sftpTabs()->count(), 0);
        QVERIFY(w.sftpDock()->isHidden());
        QCOMPARE(w.sftp().count(), 0);
        // a window closing with a live browser must not hang
        QVERIFY(w.sftp().openForSaved(QString::fromStdString(saved.value().id)));
        QElapsedTimer t;
        t.start();
        QVERIFY(w.close());
        QVERIFY2(t.elapsed() < 5000, qPrintable(QString::number(t.elapsed())));
        QCOMPARE(w.sftp().count(), 0);
    }

    // Phase 15: an SFTP browser opens in the window it was asked for in. When that window closes while another is open,
    // the browser moves there and its transfer goes on; the same for a port forwarding.
    void sftpBrowserAndForwardingMoveWhenTheirWindowCloses() {
        auto credentials = std::make_shared<st::security::InMemoryCredentialStore>();
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / L"handover.db", credentials);
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        const QString dir = fresh();
        st::sessions::SavedSession s;
        s.name = "SSH move";
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_server.port();
        s.ssh.username = "tester";
        s.ssh.auth = st::sessions::SshAuthMethod::Password;
        s.ssh.hostKeyPolicy = st::sessions::KnownHostPolicy::AcceptNew;
        s.ssh.sftpStartPath = ("/" + dir).toStdString();
        const auto saved = manager->createSession(s);
        QVERIFY(manager->setSecret(saved.value().id, st::security::SecureString(kPassword)).ok());
        const QString id = QString::fromStdString(saved.value().id);

        st::app::Settings settings(m_dir.filePath("handover.ini"));
        MainWindow first(settings);
        first.setDataDirectory(m_dir.path());
        first.setSessionManager(manager.get());
        first.sftp().setDialogsFactory([this](SftpBrowser& b) { wireDialogs(b); });
        first.show();
        MainWindow* second = first.app().newWindow();
        auto* sessions = second->sessionBrowser();
        QVERIFY(sessions != nullptr);
        sessions->view()->setCurrentIndex(sessions->model()->indexOf(saved.value().id));
        sessions->openSftpForSelected();
        sessions->openForwardingForSelected();
        QCOMPARE(second->sftpTabs()->count(), 1);
        QCOMPARE(first.sftpTabs()->count(), 0);
        QCOMPARE(second->forwardingTabs()->count(), 1);
        auto* browser = qobject_cast<SftpBrowser*>(second->sftpTabs()->widget(0));
        QTRY_VERIFY_WITH_TIMEOUT(browser->isReady() && listed(*browser, "/" + dir), 30000);
        sftptest::writeLargeFile(m_work + "/handover.bin", 48ll << 20);
        browser->uploadFiles({m_work + "/handover.bin"});
        QTRY_VERIFY_WITH_TIMEOUT(browser->transferModel()->activeCount() == 1, 30000);
        auto* connection = first.sftp().connection(first.sftp().ids().front());

        second->close();
        QCOMPARE(first.app().windows().size(), size_t(1));
        QCOMPARE(first.sftpTabs()->count(), 1);
        QCOMPARE(first.sftpTabs()->widget(0), static_cast<QWidget*>(browser));
        QCOMPARE(first.sftpTabs()->tabText(0), QStringLiteral("SSH move"));
        QVERIFY(first.sftpDock()->isVisible());
        QCOMPARE(first.forwardingTabs()->count(), 1);
        QCOMPARE(first.sftp().connection(first.sftp().ids().front()), connection);  // not reconnected
        QVERIFY(browser->isReady());
        QTRY_VERIFY_WITH_TIMEOUT(browser->transferModel()->activeCount() == 0, 120000);
        QCOMPARE(QFileInfo(m_root + "/" + dir + "/handover.bin").size(), 48ll << 20);
        QVERIFY(first.app().quit());
        QFile::remove(m_work + "/handover.bin");
    }

    // Phase 15: a cloned Quick Connect pane asks for the password again: what was typed for the first connection is
    // nowhere to be copied from. A saved session with a saved password does not ask (the usual rule).
    void aCloneNeverUsesTheTypedPassword() {
        st::app::Settings settings(m_dir.filePath("clone.ini"));
        MainWindow w(settings);
        w.setDataDirectory(m_dir.path());
        w.show();
        int asked = 0;
        QTimer answer;
        answer.setInterval(30);
        connect(&answer, &QTimer::timeout, this, [&] {
            auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
            if (dialog == nullptr) return;
            ++asked;
            dialog->setTextValue(QString::fromUtf8(kPassword));
            dialog->accept();
        });
        answer.start();
        auto config = sftptest::passwordConfig(m_server.port());
        config.hostKeyPolicy = st::ssh::HostKeyPolicy::AcceptNew;
        config.recordOutputPath = m_dir.filePath("record.bin").toStdString();
        const auto original = w.controller().openSsh(config);
        QVERIFY(original);
        QTRY_VERIFY_WITH_TIMEOUT(w.controller().terminal(*original)->status() == st::workspace::PaneStatus::Running, 30000);
        QCOMPARE(asked, 1);
        const auto clone = w.controller().clone(*original, WorkspaceController::CloneTo::Split);
        QVERIFY(clone);
        // The configuration it starts from holds no secret, and the diagnostic recording stays with the first one.
        const auto copied = w.controller().unsavedSshConfig(*clone);
        QVERIFY(copied && copied->recordOutputPath.empty());
        QTRY_VERIFY_WITH_TIMEOUT(w.controller().terminal(*clone)->status() == st::workspace::PaneStatus::Running, 30000);
        QCOMPARE(asked, 2);  // asked again
        QVERIFY(w.controller().terminal(*original)->status() == st::workspace::PaneStatus::Running);
        answer.stop();
        QVERIFY(w.app().quit());
    }

    // -------------------------------------------------------------------------------- coexistence

    void sftpRunsNextToALiveTerminalWithoutDisturbingIt() {
        // A real SSH terminal (own connection, own worker) and an SFTP browser (another connection) on the same server.
        auto cfg = sftptest::passwordConfig(m_server.port());
        sshtest::SshRig terminal(cfg, m_store, 100, 30, 100000);
        terminal.answers.password = kPassword;
        terminal.answers.hostKey = st::ssh::HostKeyDecision::AcceptOnce;
        terminal.transport.open();
        QTRY_VERIFY_WITH_TIMEOUT(terminal.running(), 30000);
        terminal.type("size\r");
        QTRY_VERIFY_WITH_TIMEOUT(sshtest::screenContains(terminal.term(), "SIZE 100x30"), 20000);

        const QString d = fresh();
        sftptest::writeLargeFile(m_work + "/co.bin", 60ll << 20);
        auto p = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/" + d), 30000);
        p.browser->uploadFiles({m_work + "/co.bin"});
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->rowCount() == 1 && p.browser->transferModel()->activeCount() == 1, 30000);

        // while the transfer runs: type, produce a lot of terminal output, resize, browse
        terminal.type("flood 20000\r");
        p.browser->navigateText("/");
        QTRY_VERIFY_WITH_TIMEOUT(listed(*p.browser, "/"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(sshtest::screenContains(terminal.term(), "FLOOD-DONE"), 60000);
        terminal.session.resize(120, 40);
        terminal.type("size\r");
        QTRY_VERIFY_WITH_TIMEOUT(sshtest::screenContains(terminal.term(), "SIZE 120x40"), 20000);
        terminal.type("echo-during-transfer\r");
        QTRY_VERIFY_WITH_TIMEOUT(sshtest::screenContains(terminal.term(), "GOT:echo-during-transfer"), 20000);

        // cancel the transfer, close SFTP: the terminal must be untouched
        p.browser->cancelAllTransfers();
        QTRY_VERIFY_WITH_TIMEOUT(p.browser->transferModel()->activeCount() == 0, 20000);
        p.connection->close();
        QTRY_VERIFY_WITH_TIMEOUT(p.connection->isFinished(), 20000);
        QVERIFY(terminal.running());
        terminal.type("after-sftp-closed\r");
        QTRY_VERIFY_WITH_TIMEOUT(sshtest::screenContains(terminal.term(), "GOT:after-sftp-closed"), 20000);
        QFile::remove(m_work + "/co.bin");

        // and the other way round: closing the terminal leaves a new SFTP connection healthy
        terminal.transport.close();
        QTRY_VERIFY_WITH_TIMEOUT(terminal.closed() || terminal.failed(), 20000);
        auto again = open("/" + d);
        QTRY_VERIFY_WITH_TIMEOUT(listed(*again.browser, "/" + d), 30000);
    }
};

QTEST_MAIN(SftpUiTest)
#include "test_sftp_ui.moc"

// Pure tests: remote path handling, value types, the SFTP state machine and the transfer scheduling policy.
#include <QDir>
#include <QTemporaryDir>
#include <QtTest>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "sftp/SftpPath.h"
#include "sftp/SftpTransferManager.h"
#include "sftp/SftpTypes.h"

using namespace st::sftp;

namespace {
SftpPath P(const char* s, const SftpPath& base = SftpPath()) {
    const auto p = SftpPath::parse(s, base);
    return p ? *p : SftpPath();
}
SftpPermissions perm(std::uint32_t mode) {
    SftpPermissions p;
    p.mode = mode;
    p.known = true;
    return p;
}
TransferRequest req(const char* remote = "/f") {
    TransferRequest r;
    r.localPath = "C:\\x";
    r.remotePath = P(remote);
    return r;
}
}  // namespace

class SftpPureTest : public QObject {
    Q_OBJECT
private slots:
    // ----------------------------------------------------------------------------------------- paths
    void rootAndNormalisation() {
        QCOMPARE(QString::fromStdString(SftpPath::root().str()), QStringLiteral("/"));
        QVERIFY(SftpPath::root().isRoot());
        QCOMPARE(P("/").str(), std::string("/"));
        QCOMPARE(P("//a///b//").str(), std::string("/a/b"));
        QCOMPARE(P("/a/./b/.").str(), std::string("/a/b"));
        QCOMPARE(P("/a/b/../c").str(), std::string("/a/c"));
        QCOMPARE(P("/a/..").str(), std::string("/"));
        QCOMPARE(P("/../../x").str(), std::string("/x"));  // '..' above the root stays at the root
        QCOMPARE(P("/.").str(), std::string("/"));
    }

    void relativePathsResolveAgainstTheBase() {
        QCOMPARE(P("c", P("/a/b")).str(), std::string("/a/b/c"));
        QCOMPARE(P("../c", P("/a/b")).str(), std::string("/a/c"));
        QCOMPARE(P(".", P("/a/b")).str(), std::string("/a/b"));
        QCOMPARE(P("/abs", P("/a/b")).str(), std::string("/abs"));
        QCOMPARE(P("..", SftpPath::root()).str(), std::string("/"));
    }

    void rejectsInvalidInput() {
        QVERIFY(!SftpPath::parse(""));
        QVERIFY(!SftpPath::parse(std::string("/a\0b", 4)));
        QVERIFY(!SftpPath::parse("/" + std::string(SftpPath::kMaxLength + 10, 'x')));
    }

    void unicodeSpacesBackslashesAndDotsAreOrdinaryCharacters() {
        const std::string u = "/日本語/with space/ünï/😀/back\\slash/..dots/trailing. ";
        const auto p = SftpPath::parse(u);
        QVERIFY(p);
        QCOMPARE(p->str(), u);  // untouched: remote paths are not Windows paths
        QCOMPARE(std::string(p->name()), std::string("trailing. "));
        QCOMPARE(p->components().size(), size_t(7));
        QCOMPARE(P("/a\\b/..\\c").str(), std::string("/a\\b/..\\c"));  // a backslash is not a separator
    }

    void parentNameAndChild() {
        const SftpPath p = P("/var/log/app.log");
        QCOMPARE(std::string(p.name()), std::string("app.log"));
        QCOMPARE(p.parent().str(), std::string("/var/log"));
        QCOMPARE(P("/x").parent().str(), std::string("/"));
        QCOMPARE(SftpPath::root().parent().str(), std::string("/"));
        QVERIFY(SftpPath::root().name().empty());
        QCOMPARE(SftpPath::root().child("a")->str(), std::string("/a"));
        QCOMPARE(P("/a").child("b c")->str(), std::string("/a/b c"));
    }

    void childRefusesUnsafeComponents() {
        const SftpPath a = P("/a");
        for (const char* bad : {"", ".", "..", "x/y", "/x"}) {
            QVERIFY2(!a.child(bad), bad);
        }
        QVERIFY(!a.child(std::string("a\0b", 3)));
        QVERIFY(!a.child(std::string(SftpPath::kMaxNameLength + 1, 'n')));
        QVERIFY(a.child(std::string(SftpPath::kMaxNameLength, 'n')));
        QVERIFY(SftpPath::isValidName("..."));  // three dots is an ordinary name
        QVERIFY(!SftpPath::isValidName(".."));
    }

    void containsIsComponentWise() {
        QVERIFY(P("/a").contains(P("/a/b")));
        QVERIFY(P("/a").contains(P("/a")));
        QVERIFY(!P("/a").contains(P("/ab")));
        QVERIFY(!P("/a/b").contains(P("/a")));
        QVERIFY(SftpPath::root().contains(P("/anything")));
    }

    void orderingAndEquality() {
        QVERIFY(P("/a") == P("/a/./"));
        QVERIFY(P("/a") < P("/b"));
    }

    // ----------------------------------------------------------------------------------- permissions
    void permissionsFormatting() {
        QCOMPARE(QString::fromStdString(perm(0100755).symbolic()), QStringLiteral("rwxr-xr-x"));
        QCOMPARE(QString::fromStdString(perm(0104755).symbolic()), QStringLiteral("rwsr-xr-x"));
        QCOMPARE(QString::fromStdString(perm(0101644).symbolic()), QStringLiteral("rw-r--r-T"));
        QCOMPARE(QString::fromStdString(SftpPermissions{}.symbolic()), QStringLiteral("?????????"));
        QCOMPARE(QString::fromStdString(perm(0100644).octal()), QStringLiteral("644"));
        QCOMPARE(QString::fromStdString(perm(0104755).octal()), QStringLiteral("4755"));
        const SftpPermissions p644{0100644, true};
        QCOMPARE(p644.bits(), 0644u);
    }
    void permissionsParsing() {
        QCOMPARE(*SftpPermissions::parseOctal("644"), 0644u);
        QCOMPARE(*SftpPermissions::parseOctal("0755"), 0755u);
        QCOMPARE(*SftpPermissions::parseOctal("7777"), 07777u);
        for (const char* bad : {"", "8", "abc", "10000", "-1", "6 4", "00000000"}) QVERIFY2(!SftpPermissions::parseOctal(bad), bad);
    }

    void localFileNameSafety() {
        for (const char* ok : {"report.pdf", "\xc3\xa9\xe4\xb8\xad.txt", "with space.txt", ".hidden", "a.b.c", "CONSOLE.txt", "nul_not"}) QVERIFY2(isSafeLocalFileName(ok), ok);
        for (const char* bad : {"..\\escape.txt", "a\\b", "C:", "stream:ads", "CON", "con.txt", "NUL", "LPT1.log", "trailingdot.", "trailingspace ", "q?.txt", "a*b", "x|y", "..", ".", ""}) QVERIFY2(!isSafeLocalFileName(bad), bad);
        QVERIFY(!isSafeLocalFileName(std::string("a\x01" "b")));
    }

    // Phase 11 review fix 6: names Windows treats as a device, measured on this machine. For each candidate, Windows is
    // asked whether the bare name is a device (GetFullPathNameW gives \\.\NAME), and the name is created in a temporary
    // folder (the entry that appears must have exactly that name and be a plain file). A name the check accepts must be
    // neither a device nor renamed. Names of older Windows versions (CON.txt, "CON .txt", COM0, LPT0), which this build
    // creates as plain files, stay refused: the check is the union, so a download is refused everywhere.
    void windowsDeviceNamesAreRefused() {
        const char* const conservative[] = {"CON", "con.txt", "CON .txt", "NUL .log", "nul.tar.gz", "PRN  .x", "aux",
                                            "CONIN$", "conin$.txt", "CONOUT$", "CONOUT$.log", "COM0", "COM0.txt", "com0 .txt", "LPT0",
                                            "LPT0.txt", "COM1", "LPT9.log", "COM\xc2\xb9", "COM\xc2\xb2.txt", "COM\xc2\xb3", "LPT\xc2\xb9",
                                            "LPT\xc2\xb2.log", "LPT\xc2\xb3", "CON  ", "AUX.", "CONIN$ "};
        for (const char* bad : conservative) QVERIFY2(!isSafeLocalFileName(bad), bad);
        for (const char* ok : {"COM10", "LPT10", "CONERR$", "CLOCK$", "KEYBD$", "CONIN", "CONX", "ACON", "CON1", "COM1A", "NUL-x",
                               "console.log", "com\xc2\xb9x"}) {
            QVERIFY2(isSafeLocalFileName(ok), ok);
        }
#ifdef _WIN32
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const std::wstring folder = QDir::toNativeSeparators(dir.path()).toStdWString();
        int devices = 0;
        for (const char* name : conservative) {
            const std::wstring wide = QString::fromUtf8(name).toStdWString();
            wchar_t full[1024];
            const DWORD len = GetFullPathNameW(wide.c_str(), 1024, full, nullptr);
            if (std::wstring(full, len).rfind(L"\\\\.\\", 0) == 0) ++devices;  // refused above
        }
        for (const char* name : {"COM10", "LPT10", "CONERR$", "CLOCK$", "KEYBD$", "CONIN", "CONX", "ACON", "CON1", "COM1A", "NUL-x",
                                 "console.log", "com\xc2\xb9x", "report.pdf", "with space.txt"}) {
            QVERIFY(isSafeLocalFileName(name));
            const std::wstring wide = QString::fromUtf8(name).toStdWString();
            wchar_t full[1024];
            const DWORD len = GetFullPathNameW(wide.c_str(), 1024, full, nullptr);
            QVERIFY2(std::wstring(full, len).rfind(L"\\\\.\\", 0) != 0, name);  // not a device, also without a folder
            const std::wstring path = folder + L"\\" + wide;
            HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            QVERIFY2(h != INVALID_HANDLE_VALUE, name);
            const DWORD type = GetFileType(h);
            CloseHandle(h);
            QCOMPARE(type, DWORD(FILE_TYPE_DISK));
            const QStringList entries = QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::System);
            QCOMPARE(entries, QStringList({QString::fromUtf8(name)}));  // exactly this name: nothing stripped or renamed
            QVERIFY(DeleteFileW((L"\\\\?\\" + path).c_str()));
        }
        qInfo("%d of %d refused names are devices as bare names on this Windows build", devices,
              static_cast<int>(std::size(conservative)));
        QVERIFY(devices > 0);  // the probe itself works (CON is a device as a bare name everywhere)
#endif
    }

    void numberedNames() {
        QCOMPARE(QString::fromStdString(numberedName("report.pdf", 1)), QStringLiteral("report (1).pdf"));
        QCOMPARE(QString::fromStdString(numberedName("archive.tar.gz", 2)), QStringLiteral("archive.tar (2).gz"));
        QCOMPARE(QString::fromStdString(numberedName("noext", 3)), QStringLiteral("noext (3)"));
        QCOMPARE(QString::fromStdString(numberedName(".bashrc", 1)), QStringLiteral(".bashrc (1)"));
    }

    // ----------------------------------------------------------------------------------- state machine
    void legalSessionTransitions() {
        using S = SftpState;
        const std::vector<std::pair<S, S>> legal = {
            {S::Created, S::Connecting}, {S::Connecting, S::StartingSubsystem}, {S::StartingSubsystem, S::Ready}, {S::Ready, S::Busy},
            {S::Busy, S::Ready}, {S::Busy, S::Cancelling}, {S::Cancelling, S::Ready}, {S::Cancelling, S::Busy}, {S::Ready, S::Closing},
            {S::Busy, S::Closing}, {S::Closing, S::Closed}, {S::Connecting, S::Failed}, {S::Ready, S::Failed}, {S::Failed, S::Closed},
            {S::Created, S::Closed}, {S::Connecting, S::Closing}};
        for (auto [a, b] : legal) QVERIFY2(canTransition(a, b), qPrintable(QString("%1 -> %2").arg(toString(a), toString(b))));
    }
    void illegalSessionTransitionsAreRejected() {
        using S = SftpState;
        const std::vector<std::pair<S, S>> illegal = {{S::Created, S::Ready}, {S::Connecting, S::Ready}, {S::Ready, S::Connecting},
                                                      {S::Closed, S::Ready}, {S::Closed, S::Connecting}, {S::Closing, S::Ready},
                                                      {S::Failed, S::Ready}, {S::Closing, S::Failed}, {S::Created, S::Busy}};
        for (auto [a, b] : illegal) QVERIFY2(!canTransition(a, b), qPrintable(QString("%1 -> %2").arg(toString(a), toString(b))));
        for (int s = 0; s <= static_cast<int>(S::Failed); ++s) {
            QVERIFY(!canTransition(S::Closed, static_cast<S>(s)));  // Closed is terminal
        }
    }
    void requestsAreAcceptedOnlyWhenConnected() {
        using S = SftpState;
        for (S s : {S::Ready, S::Busy, S::Cancelling}) QVERIFY(acceptsRequests(s));
        for (S s : {S::Created, S::Connecting, S::StartingSubsystem, S::Closing, S::Closed, S::Failed}) QVERIFY(!acceptsRequests(s));
    }

    // ------------------------------------------------------------------------------ transfer manager
    void concurrencyLimitAndFifoOrder() {
        SftpTransferManager m({2, 100, 50});
        std::vector<TransferId> ids;
        for (int i = 0; i < 5; ++i) ids.push_back(std::get<TransferId>(m.submit(req(), "f")));
        QCOMPARE(m.queuedCount(), size_t(5));
        const auto first = m.promote();
        QCOMPARE(first, (std::vector<TransferId>{ids[0], ids[1]}));
        QCOMPARE(m.activeCount(), size_t(2));
        QVERIFY(m.promote().empty());  // at the limit
        QVERIFY(m.markRunning(ids[0]));
        QVERIFY(m.complete(ids[0]));
        QCOMPARE(m.promote(), (std::vector<TransferId>{ids[2]}));  // the next in line takes the free slot
        QCOMPARE(m.queuedCount(), size_t(2));
    }

    void queueIsBounded() {
        SftpTransferManager m({1, 3, 50});
        for (int i = 0; i < 3; ++i) QVERIFY(std::holds_alternative<TransferId>(m.submit(req(), "f")));
        const auto r = m.submit(req(), "f");
        QVERIFY(std::holds_alternative<SftpError>(r));
        QCOMPARE(std::get<SftpError>(r).kind, SftpErrorKind::QueueFull);
    }

    void transferStateMachine() {
        SftpTransferManager m;
        const TransferId id = std::get<TransferId>(m.submit(req(), "f"));
        QCOMPARE(m.find(id)->progress.state, TransferState::Queued);
        QVERIFY(!m.markRunning(id));  // must be Starting first
        m.promote();
        QCOMPARE(m.find(id)->progress.state, TransferState::Starting);
        QVERIFY(m.markRunning(id));
        m.update(id, 100, 1000, 0, 0, "f", 50.0, std::chrono::milliseconds(2000));
        QCOMPARE(m.find(id)->progress.bytesDone, std::uint64_t(100));
        QVERIFY(m.complete(id));
        QCOMPARE(m.find(id)->progress.state, TransferState::Completed);
        QVERIFY(!m.fail(id, SftpError{SftpErrorKind::RemoteIo, "x", {}}));  // final states are final
        QVERIFY(!m.cancel(id));
        QVERIFY(!m.markRunning(id));
        QCOMPARE(m.find(id)->progress.bytesPerSecond, 0.0);
    }

    void cancellationOfQueuedAndActiveTransfers() {
        SftpTransferManager m({1, 100, 50});
        const TransferId a = std::get<TransferId>(m.submit(req(), "a"));
        const TransferId b = std::get<TransferId>(m.submit(req(), "b"));
        m.promote();
        QCOMPARE(*m.cancel(b), TransferState::Cancelled);  // queued: immediate
        QCOMPARE(m.queuedCount(), size_t(0));
        QCOMPARE(*m.cancel(a), TransferState::Cancelling);  // active: the worker must stop it
        QVERIFY(m.find(a)->cancelRequested);
        QCOMPARE(m.activeCount(), size_t(1));  // still occupies its slot until the worker confirms
        QVERIFY(m.markCancelled(a, "partial"));
        QCOMPARE(m.activeCount(), size_t(0));
        QCOMPARE(m.find(a)->progress.error.kind, SftpErrorKind::Cancelled);
        QCOMPARE(m.find(a)->progress.keptPartial, std::string("partial"));
        QVERIFY(!m.cancel(9999));
    }

    void cancelAllAndNonFinal() {
        SftpTransferManager m({2, 100, 50});
        std::vector<TransferId> ids;
        for (int i = 0; i < 4; ++i) ids.push_back(std::get<TransferId>(m.submit(req(), "f")));
        m.promote();
        QCOMPARE(m.nonFinal().size(), size_t(4));
        const auto affected = m.cancelAll();
        QCOMPARE(affected.size(), size_t(4));
        QCOMPARE(m.find(ids[2])->progress.state, TransferState::Cancelled);
        QCOMPARE(m.find(ids[0])->progress.state, TransferState::Cancelling);
        QVERIFY(!m.idle());
        m.markCancelled(ids[0]);
        m.markCancelled(ids[1]);
        QVERIFY(m.idle());
        QVERIFY(m.nonFinal().empty());
    }

    void failureCarriesTheError() {
        SftpTransferManager m;
        const TransferId id = std::get<TransferId>(m.submit(req(), "f"));
        m.promote();
        m.markRunning(id);
        QVERIFY(m.fail(id, SftpError{SftpErrorKind::DiskFull, "disk full", "d"}, "left.part"));
        QCOMPARE(m.find(id)->progress.state, TransferState::Failed);
        QCOMPARE(m.find(id)->progress.error.kind, SftpErrorKind::DiskFull);
        QCOMPARE(m.find(id)->progress.keptPartial, std::string("left.part"));
    }

    void finishedHistoryIsBoundedButNeverDropsTheNewestResult() {
        SftpTransferManager m({4, 10000, 5});
        TransferId last = 0;
        for (int i = 0; i < 40; ++i) {
            last = std::get<TransferId>(m.submit(req(), "f"));
            m.promote();
            m.markRunning(last);
            m.complete(last);
        }
        QVERIFY2(m.size() <= 6, qPrintable(QString::number(m.size())));
        QVERIFY(m.find(last) != nullptr);
        QCOMPARE(m.find(last)->progress.state, TransferState::Completed);
    }

    void callerAssignedIdsAreHonoured() {
        SftpTransferManager m;
        QCOMPARE(std::get<TransferId>(m.submit(req(), "f", 42)), TransferId(42));
        QCOMPARE(std::get<TransferId>(m.submit(req(), "f")), TransferId(43));
    }

    void maxActiveCanBeLoweredAndRaised() {
        SftpTransferManager m({3, 100, 50});
        for (int i = 0; i < 6; ++i) (void)m.submit(req(), "f");
        QCOMPARE(m.promote().size(), size_t(3));
        m.setMaxActive(0);  // clamped to 1
        QCOMPARE(m.maxActive(), 1);
        m.setMaxActive(5);
        QCOMPARE(m.promote().size(), size_t(2));
    }
};

QTEST_APPLESS_MAIN(SftpPureTest)
#include "test_sftp_pure.moc"

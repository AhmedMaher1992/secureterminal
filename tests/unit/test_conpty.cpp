#include <windows.h>
#include <tlhelp32.h>

#include <QElapsedTimer>
#include <QtTest>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <set>

#include "platform/windows/ConPtySession.h"
#include "platform/windows/WinHandle.h"
#include "shell/CommandLine.h"
#include "shell/ShellDiscovery.h"

using namespace st::platform::win;
using namespace std::chrono_literals;

namespace {

std::wstring systemFile(const wchar_t* leaf) {
    wchar_t buf[MAX_PATH];
    const UINT n = ::GetSystemDirectoryW(buf, MAX_PATH);
    return std::wstring(buf, n) + L"\\" + leaf;
}

// The text of `raw` without CSI and OSC sequences.
std::string withoutSequences(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '\x1b') {
            out += raw[i];
            continue;
        }
        if (++i >= raw.size()) break;
        if (raw[i] == '[') {
            while (++i < raw.size() && (raw[i] < '\x40' || raw[i] > '\x7e')) {}
        } else if (raw[i] == ']') {
            while (++i < raw.size() && raw[i] != '\x07' && raw[i] != '\x1b') {}
            if (i < raw.size() && raw[i] == '\x1b') ++i;  // ESC and a backslash end it, too
        }
    }
    return out;
}

// Collects everything a session reports, thread-safely.
struct Collector {
    std::mutex m;
    std::condition_variable cv;
    std::string output;
    bool started = false;
    bool startFailed = false;
    bool finished = false;
    unsigned long pid = 0;
    unsigned long exitCode = 0;
    std::optional<WinError> startError;
    std::vector<WinError> ioErrors;
    std::size_t outputWhenFinished = 0;
    std::size_t outputCallbacks = 0;

    ConPtyCallbacks callbacks() {
        ConPtyCallbacks cb;
        cb.onStarted = [this](unsigned long p) {
            std::lock_guard l(m);
            started = true;
            pid = p;
            cv.notify_all();
        };
        cb.onStartFailed = [this](const WinError& e) {
            std::lock_guard l(m);
            startFailed = true;
            startError = e;
            cv.notify_all();
        };
        cb.onOutput = [this](const char* d, std::size_t n) {
            std::lock_guard l(m);
            output.append(d, n);
            ++outputCallbacks;
            cv.notify_all();
        };
        cb.onIoError = [this](const WinError& e) {
            std::lock_guard l(m);
            ioErrors.push_back(e);
        };
        cb.onFinished = [this](unsigned long code) {
            std::lock_guard l(m);
            finished = true;
            exitCode = code;
            outputWhenFinished = output.size();
            cv.notify_all();
        };
        return cb;
    }

    template <typename Pred>
    bool waitFor(Pred pred, std::chrono::milliseconds timeout = 20000ms) {
        std::unique_lock l(m);
        return cv.wait_for(l, timeout, pred);
    }
    // Looks in the text without escape sequences: Windows Server 2025 sends the new window title in the middle of a word
    // ("P", title, "inging").
    bool waitForOutput(const std::string& needle, std::chrono::milliseconds timeout = 20000ms) {
        return waitFor([&] { return withoutSequences(output).find(needle) != std::string::npos; }, timeout);
    }
    bool waitForFinished(std::chrono::milliseconds timeout = 20000ms) {
        return waitFor([&] { return finished; }, timeout);
    }
    // Waits for the Nth occurrence of `needle` (predicates run with the lock held: no locking helpers inside them).
    bool waitForCount(const std::string& needle, std::size_t n, std::chrono::milliseconds timeout = 20000ms) {
        return waitFor(
            [&] {
                std::size_t found = 0;
                for (auto p = output.find(needle); p != std::string::npos; p = output.find(needle, p + 1)) {
                    ++found;
                }
                return found >= n;
            },
            timeout);
    }
    std::string text() {
        std::lock_guard l(m);
        return output;
    }
    std::size_t count(const std::string& needle) {
        std::lock_guard l(m);
        std::size_t n = 0;
        for (auto p = output.find(needle); p != std::string::npos; p = output.find(needle, p + 1)) {
            ++n;
        }
        return n;
    }
};

ConPtyOptions cmdOptions(const std::wstring& arguments, short cols = 120, short rows = 30) {
    ConPtyOptions o;
    o.applicationName = systemFile(L"cmd.exe");
    o.commandLine = L"\"" + o.applicationName + L"\"" + (arguments.empty() ? L"" : L" " + arguments);
    o.columns = cols;
    o.rows = rows;
    return o;
}

bool processAlive(DWORD pid) {
    HANDLE h = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h == nullptr) {
        return false;
    }
    WinHandle guard(h);
    return ::WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
}

// When a process started, in 100 ns units; 0: gone or not accessible.
std::uint64_t startTime(DWORD pid) {
    WinHandle h(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!h.valid() || !::GetProcessTimes(h.get(), &created, &exited, &kernel, &user)) return 0;
    return (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

// A snapshot names the id of the parent, also of one that ended long ago, and Windows gives ids out again. So a process
// counts as a child only if it is younger than its parent. (On a CI runner the compiler's mspdbsrv.exe, whose parent was
// gone, passed for a child of a new shell with the same id.)
std::set<DWORD> descendantsOf(DWORD root) {
    std::set<DWORD> found;
    WinHandle snap(::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap) {
        return found;
    }
    std::vector<std::pair<DWORD, DWORD>> all;  // pid, parent
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    for (BOOL ok = ::Process32FirstW(snap.get(), &e); ok; ok = ::Process32NextW(snap.get(), &e)) {
        all.emplace_back(e.th32ProcessID, e.th32ParentProcessID);
    }
    found.insert(root);
    for (bool grew = true; grew;) {
        grew = false;
        for (const auto& [pid, parent] : all) {
            if (found.count(parent) != 0 && found.count(pid) == 0 && startTime(pid) >= startTime(parent)) {
                found.insert(pid);
                grew = true;
            }
        }
    }
    found.erase(root);
    return found;
}

DWORD handleCount() {
    DWORD n = 0;
    ::GetProcessHandleCount(::GetCurrentProcess(), &n);
    return n;
}

// Extracts "<label> <number>" from `mode con` output, e.g. "Columns:        120".
int modeConValue(const std::string& text, const std::string& label) {
    const auto p = text.rfind(label);
    if (p == std::string::npos) {
        return -1;
    }
    return std::atoi(text.c_str() + p + label.size());
}

// Asks cmd for the console size. A computed marker (the sum, which only appears in
// the command's output, never in its echo) guarantees we read the answer to *this*
// query and not text repainted by an earlier one.
// Phase 13: ConPTY's raw output is matched with escape sequences removed (a repaint after a resize can put cursor
// movements between the characters of the marker); when the marker does not come, the output is logged for diagnosis.
std::string withoutEscapes(const std::string& raw) {
    std::string out;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '\x1b') {
            out += raw[i];
            continue;
        }
        if (i + 1 < raw.size() && raw[i + 1] == '[') {  // CSI ... final byte
            i += 2;
            while (i < raw.size() && (static_cast<unsigned char>(raw[i]) < 0x40 || static_cast<unsigned char>(raw[i]) > 0x7e)) ++i;
        } else if (i + 1 < raw.size() && raw[i + 1] == ']') {  // OSC ... BEL or ST
            i += 2;
            while (i < raw.size() && raw[i] != '\x07' && !(raw[i] == '\x1b' && i + 1 < raw.size() && raw[i + 1] == '\\')) ++i;
            if (i < raw.size() && raw[i] == '\x1b') ++i;
        } else {
            ++i;  // a two-byte sequence
        }
    }
    return out;
}

std::pair<int, int> queryConsole(Collector& c, ConPtySession& s, int tag) {
    const std::string marker = std::to_string(5000 + tag);
    const std::size_t mark = c.text().size();
    const std::string command = "mode con & set /a 5000+" + std::to_string(tag) + "\r";
    s.write(command.data(), command.size());
    // The predicate runs with the collector's lock held: it reads c.output directly.
    if (!c.waitFor([&] { return withoutEscapes(c.output.substr(mark)).find(marker) != std::string::npos; }, 30000ms)) {
        std::string tail = c.text().substr(mark);
        if (tail.size() > 800) tail = tail.substr(tail.size() - 800);
        QString shown;
        for (const char ch : tail) shown += (ch >= 0x20 && ch < 0x7f) ? QString(QChar(ch)) : QStringLiteral("\\x%1").arg(static_cast<unsigned char>(ch), 2, 16, QLatin1Char('0'));
        qWarning().noquote() << "no answer to the console size query; output since the query:" << shown;
        return {-1, -1};
    }
    QTest::qWait(100);
    const std::string tail = withoutEscapes(c.text().substr(mark));
    return {modeConValue(tail, "Columns:"), modeConValue(tail, "Lines:")};
}

}  // namespace

class TestConPty : public QObject {
    Q_OBJECT
private slots:
    void apiIsAvailableOnThisMachine() { QVERIFY(ConPtySession::isSupported()); }

    void runsACommandAndCapturesItsOutput() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"/c echo hello-conpty"), c.callbacks());
        QVERIFY(c.waitForFinished());
        QVERIFY(c.started);
        QVERIFY(c.text().find("hello-conpty") != std::string::npos);
        QCOMPARE(c.exitCode, 0ul);
        QVERIFY(s.state() == ConPtySession::State::Finished);
        QVERIFY(!s.isRunning());
        QVERIFY(c.ioErrors.empty());
    }

    void outputIsCompleteBeforeTheFinishedCallback() {
        // Everything the child wrote must have been delivered when onFinished fires.
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"/c echo last-line-marker"), c.callbacks());
        QVERIFY(c.waitForFinished());
        QVERIFY(c.text().find("last-line-marker") != std::string::npos);
        QCOMPARE(c.outputWhenFinished, c.text().size());
    }

    void exitCodesPropagate() {
        for (const int code : {0, 1, 7, 255}) {
            Collector c;
            ConPtySession s;
            s.start(cmdOptions(L"/c exit " + std::to_wstring(code)), c.callbacks());
            QVERIFY(c.waitForFinished());
            QCOMPARE(static_cast<int>(c.exitCode), code);
            QCOMPARE(static_cast<int>(s.exitCode()), code);
        }
    }

    void interactiveSessionEchoesInputAndExitsCleanly() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L""), c.callbacks());
        QVERIFY(c.waitForOutput(">"));  // the prompt
        QVERIFY(s.write("echo marker42\r", 14));
        QVERIFY(c.waitFor([&] { return c.output.find("marker42", c.output.find("marker42") + 1) != std::string::npos; }));
        QVERIFY(s.write("exit 5\r", 7));
        QVERIFY(c.waitForFinished());
        QCOMPARE(c.exitCode, 5ul);
    }

    void startupIsAsynchronousAndFast() {
        Collector c;
        ConPtySession s;
        const auto t0 = std::chrono::steady_clock::now();
        s.start(cmdOptions(L"/c exit 0"), c.callbacks());
        const auto returned = std::chrono::steady_clock::now() - t0;
        QVERIFY2(returned < 50ms, "start() must not block the caller");
        QVERIFY(c.waitFor([&] { return c.started; }));
        const auto startedAfter = std::chrono::steady_clock::now() - t0;
        qInfo() << "time to shell start:" << std::chrono::duration_cast<std::chrono::milliseconds>(startedAfter).count() << "ms";
        QVERIFY(startedAfter < 15s);
    }

    // ---------------------------------------------------------- failures
    void invalidExecutableReportsAUsefulError() {
        Collector c;
        ConPtySession s;
        ConPtyOptions o = cmdOptions(L"");
        o.applicationName = L"C:\\definitely\\not\\here\\shell.exe";
        o.commandLine = L"\"" + o.applicationName + L"\"";
        s.start(o, c.callbacks());
        QVERIFY(c.waitFor([&] { return c.startFailed; }));
        QVERIFY(s.waitForFinished(5000));
        QVERIFY(s.state() == ConPtySession::State::Failed);
        QCOMPARE(c.startError->code, static_cast<unsigned long>(ERROR_PATH_NOT_FOUND));
        const std::string text = c.startError->describe();
        QVERIFY2(text.find("shell.exe") != std::string::npos, text.c_str());
        QVERIFY2(text.find("error 3") != std::string::npos, text.c_str());
        QVERIFY(!c.startError->message.empty());  // human readable, not just a number
        QVERIFY(!s.write("x", 1));
    }

    void invalidWorkingDirectoryReportsAUsefulError() {
        Collector c;
        ConPtySession s;
        ConPtyOptions o = cmdOptions(L"/c exit 0");
        o.workingDirectory = L"C:\\no\\such\\directory";
        s.start(o, c.callbacks());
        QVERIFY(c.waitFor([&] { return c.startFailed; }));
        QVERIFY(c.startError->describe().find("working directory") != std::string::npos);
    }

    void aFileThatIsNotAProgramReportsCreateProcessFailure() {
        QTemporaryDir dir;
        const QString file = dir.filePath("notes.txt");
        QFile f(file);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("this is not an executable");
        f.close();
        Collector c;
        ConPtySession s;
        ConPtyOptions o = cmdOptions(L"");
        o.applicationName = QDir::toNativeSeparators(file).toStdWString();
        o.commandLine = L"\"" + o.applicationName + L"\"";
        s.start(o, c.callbacks());
        QVERIFY(c.waitFor([&] { return c.startFailed; }));
        const std::string text = c.startError->describe();
        QVERIFY2(text.find("CreateProcessW") != std::string::npos, text.c_str());
        QVERIFY(c.startError->code == ERROR_BAD_EXE_FORMAT || c.startError->code == ERROR_ACCESS_DENIED);
    }

    void startingTwiceIsIgnored() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"/c exit 3"), c.callbacks());
        s.start(cmdOptions(L"/c exit 9"), c.callbacks());
        QVERIFY(c.waitForFinished());
        QCOMPARE(c.exitCode, 3ul);
    }

    // What Windows Server 2025 sent for "Pinging", and the same with the other end of a title.
    void textIsFoundAcrossSequences() {
        QCOMPARE(withoutSequences("ping\x1b[6;1HP\x1b]0;cmd.exe - ping\x07\x1b[?25hinging"), std::string("pingPinging"));
        QCOMPARE(withoutSequences("a\x1b]0;t\x1b\\b\x1b[1"), std::string("ab"));
    }

    // ---------------------------------------------------------- shutdown
    void gracefulStopEndsAnInteractiveShell() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L""), c.callbacks());
        QVERIFY(c.waitForOutput(">"));
        const auto t0 = std::chrono::steady_clock::now();
        s.requestStop();
        QVERIFY(c.waitForFinished(15s));
        qInfo() << "graceful stop took" << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() << "ms";
        QVERIFY(!s.isRunning());
        QVERIFY(!s.write("x", 1));
    }

    void killTerminatesTheWholeProcessTree() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L""), c.callbacks());
        QVERIFY(c.waitForOutput(">"));
        QVERIFY(s.write("ping -n 300 127.0.0.1\r", 22));
        QVERIFY(c.waitForOutput("Pinging"));
        const auto kids = descendantsOf(c.pid);
        QVERIFY2(!kids.empty(), "expected ping.exe as a child of the shell");
        for (const DWORD k : kids) {
            QVERIFY(processAlive(k));
        }
        const auto t0 = std::chrono::steady_clock::now();
        s.kill();
        QVERIFY(c.waitForFinished(10s));
        QVERIFY2(std::chrono::steady_clock::now() - t0 < 5s, "kill must not take long");
        QTest::qWait(300);
        for (const DWORD k : kids) {
            QVERIFY2(!processAlive(k), "a child process survived kill()");
        }
        QVERIFY(!processAlive(c.pid));
    }

    void destroyingTheSessionLeavesNoOrphans() {
        std::set<DWORD> kids;
        DWORD shellPid = 0;
        {
            Collector c;
            ConPtySession s;
            s.start(cmdOptions(L""), c.callbacks());
            QVERIFY(c.waitForOutput(">"));
            QVERIFY(s.write("ping -n 300 127.0.0.1\r", 22));
            QVERIFY(c.waitForOutput("Pinging"));
            shellPid = c.pid;
            kids = descendantsOf(shellPid);
            QVERIFY(!kids.empty());
        }  // ~ConPtySession: kills the tree and joins the I/O thread
        QTest::qWait(300);
        for (const DWORD k : kids) {
            QVERIFY2(!processAlive(k), "orphaned child process");
        }
        QVERIFY(!processAlive(shellPid));
    }

    void stopWhileTheChildIsBusyStillEnds() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L""), c.callbacks());
        QVERIFY(c.waitForOutput(">"));
        QVERIFY(s.write("ping -n 300 127.0.0.1\r", 22));
        QVERIFY(c.waitForOutput("Pinging"));
        s.requestStop();  // the grace period then force-terminates the tree
        QVERIFY(c.waitForFinished(15s));
    }

    void shellKilledExternallyIsDetected() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L""), c.callbacks());
        QVERIFY(c.waitForOutput(">"));
        WinHandle h(::OpenProcess(PROCESS_TERMINATE, FALSE, c.pid));
        QVERIFY(h.valid());
        QVERIFY(::TerminateProcess(h.get(), 42));
        QVERIFY(c.waitForFinished(15s));
        QCOMPARE(c.exitCode, 42ul);
        QVERIFY(s.state() == ConPtySession::State::Finished);
    }

    void writingAfterTheShellExitedIsRejected() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"/c exit 0"), c.callbacks());
        QVERIFY(c.waitForFinished());
        QVERIFY(!s.write("late", 4));
    }

    void inputQueueIsBounded() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"/c ping -n 6 127.0.0.1"), c.callbacks());  // never reads its input
        QVERIFY(c.waitFor([&] { return c.started; }));
        const std::string chunk(1 << 20, 'x');
        bool rejected = false;
        for (int i = 0; i < 40 && !rejected; ++i) {
            rejected = !s.write(chunk.data(), chunk.size());
        }
        QVERIFY2(rejected, "unbounded input queue");
        s.kill();
        QVERIFY(c.waitForFinished(15s));
    }

    void aChildThatIgnoresInputDoesNotBlockOutputOrShutdown() {
        // Fill the input pipe while the child is not reading, and make sure output
        // still flows and the session still stops (no read/write deadlock).
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"/c ping -n 4 127.0.0.1"), c.callbacks());
        QVERIFY(c.waitFor([&] { return c.started; }));
        const std::string chunk(512 * 1024, 'y');
        for (int i = 0; i < 6; ++i) {
            QVERIFY(s.write(chunk.data(), chunk.size()));
        }
        QVERIFY(c.waitForOutput("Pinging"));
        QVERIFY(c.waitForFinished(30s));
    }

    // ------------------------------------------------------------ resize
    void resizeIsAppliedToTheRunningConsole() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"", 80, 24), c.callbacks());
        QVERIFY(c.waitForOutput(">"));
        const std::pair<short, short> sizes[] = {{80, 24}, {120, 40}, {160, 50}};
        int tag = 0;
        for (const auto& [cols, rows] : sizes) {
            QVERIFY(!s.resize(cols, rows).has_value());
            const auto [gotCols, gotRows] = queryConsole(c, s, ++tag);
            QCOMPARE(gotCols, static_cast<int>(cols));
            QCOMPARE(gotRows, static_cast<int>(rows));
        }
    }

    void sizeRequestedBeforeCreationIsUsed() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"", 80, 24), c.callbacks());
        QVERIFY(!s.resize(100, 30).has_value());  // arrives before/while the console is created
        QVERIFY(c.waitForOutput(">"));
        const auto [cols, rows] = queryConsole(c, s, 1);
        QCOMPARE(cols, 100);
        QCOMPARE(rows, 30);
    }

    void tinyAndInvalidSizes() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L""), c.callbacks());
        QVERIFY(c.waitForOutput(">"));
        const auto bad = s.resize(0, 10);
        QVERIFY(bad.has_value());
        QCOMPARE(bad->code, static_cast<unsigned long>(ERROR_INVALID_PARAMETER));
        QVERIFY(s.resize(10, 0).has_value());
        QVERIFY(s.resize(-5, 5).has_value());
        // The smallest sizes either work or fail with a described error; they must never crash or hang.
        for (const auto& [cols, rows] : {std::pair<short, short>{1, 1}, {2, 1}, {10, 2}, {20, 5}}) {
            const auto r = s.resize(cols, rows);
            if (r.has_value()) {
                qInfo() << "resize" << cols << "x" << rows << "->" << QString::fromStdString(r->describe());
                QVERIFY(!r->message.empty());
            }
        }
        QVERIFY(!s.resize(120, 30).has_value());
        const auto [cols, rows] = queryConsole(c, s, 1);  // still responsive, and back at the requested size
        QCOMPARE(cols, 120);
        QCOMPARE(rows, 30);
    }

    // Phase 14: the console host of Windows Server 2022 (10.0.20348, GitHub's runner; the Windows 10 generation)
    // throws typed input away after the console was one row high and the prompt did not fit on that row: 34 of 100 runs
    // of tinyAndInvalidSizes' sequence, 116 of 120 runs of "1x1, 2x1, 120x30". With two rows it lost nothing in 640
    // runs, so a session never gives the console fewer than two rows, however small the pane is.
    void theConsoleNeverGetsFewerThanTwoRows() {
        QTemporaryDir dir;
        int n = 0;
        const auto sizeSeenByAProgram = [&](Collector& c, ConPtySession& s) -> std::pair<int, int> {
            // The answer goes to a file: the screen is too small to read it from.
            const QString file = dir.filePath(QStringLiteral("size%1.txt").arg(++n));
            const QString done = QStringLiteral("%1").arg(5000 + n);
            const QByteArray command = "mode con > \"" + QDir::toNativeSeparators(file).toLocal8Bit() + "\" & echo " + done.toLatin1() + ">> \"" +
                                       QDir::toNativeSeparators(file).toLocal8Bit() + "\"\r";
            s.write(command.constData(), static_cast<std::size_t>(command.size()));
            QByteArray text;
            const bool answered = QTest::qWaitFor([&] {
                QFile f(file);
                text = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
                return text.contains(done.toLatin1());
            }, 20000);
            if (!answered) {
                qWarning().noquote() << "no answer; the console's output:" << QString::fromLatin1(QByteArray::fromStdString(c.text()).right(400).toPercentEncoding(" "));
                return {-1, -1};
            }
            return {modeConValue(text.toStdString(), "Columns:"), modeConValue(text.toStdString(), "Lines:")};
        };
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"", 60, 1), c.callbacks());  // created with one row
        QVERIFY(c.waitForOutput(">"));
        QCOMPARE(sizeSeenByAProgram(c, s), (std::pair<int, int>{60, 2}));
        for (const auto& [cols, rows] : {std::pair<short, short>{40, 1}, {1, 1}, {30, 2}, {30, 3}}) {
            QVERIFY(!s.resize(cols, rows).has_value());
            QTest::qWait(200);
            QCOMPARE(sizeSeenByAProgram(c, s), (std::pair<int, int>{cols, std::max<int>(rows, 2)}));
        }
    }

    void inputIsNotLostAfterTheConsoleWasTiny() {
        // The symptom itself, in both orders: input right after the last resize and input typed between the resizes.
        const std::pair<short, short> sizes[] = {{1, 1}, {2, 1}, {120, 30}};
        for (int run = 1; run <= 16; ++run) {
            Collector c;
            ConPtySession s;
            s.start(cmdOptions(L""), c.callbacks());
            QVERIFY(c.waitForOutput(">"));
            const std::string command = "set /a 5000+" + std::to_string(run) + "\r";
            const std::string answer = std::to_string(5000 + run);
            const std::size_t mark = c.text().size();
            if (run % 2 == 0) {
                for (const auto& [cols, rows] : sizes) QVERIFY(!s.resize(cols, rows).has_value());
                QVERIFY(s.write(command.data(), command.size()));
            } else {
                for (std::size_t i = 0; i < command.size(); ++i) {
                    if (i < std::size(sizes)) QVERIFY(!s.resize(sizes[i].first, sizes[i].second).has_value());
                    QVERIFY(s.write(&command[i], 1));
                }
            }
            const bool answered = c.waitFor([&] { return withoutEscapes(c.output.substr(mark)).find(answer) != std::string::npos; });
            QVERIFY2(answered, qPrintable(QStringLiteral("run %1: the shell never saw the typed command").arg(run)));
        }
    }

    void rapidResizingIsSafe() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L""), c.callbacks());
        QVERIFY(c.waitForOutput(">"));
        int failures = 0;
        for (int i = 0; i < 400; ++i) {
            failures += s.resize(static_cast<short>(20 + (i * 7) % 140), static_cast<short>(5 + (i * 3) % 50)).has_value() ? 1 : 0;
        }
        QCOMPARE(failures, 0);
        QVERIFY(!s.resize(132, 33).has_value());
        // ResizePseudoConsole only queues the size. The console host of Windows Server 2025 can answer the first question
        // while it still works through the 400 sizes; the last one must arrive, so it is asked again for a few seconds.
        std::pair<int, int> size;
        QElapsedTimer asking;
        asking.start();
        for (int tag = 1; size != std::pair{132, 33} && (tag == 1 || asking.elapsed() < 5000); ++tag) {
            if (tag > 1) QTest::qWait(200);
            size = queryConsole(c, s, tag);
        }
        QCOMPARE(size.first, 132);
        QCOMPARE(size.second, 33);
    }

    void resizeAfterShutdownIsHarmless() {
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"/c exit 0"), c.callbacks());
        QVERIFY(c.waitForFinished());
        QVERIFY(!s.resize(100, 30).has_value());  // console already closed: remembered, no error, no crash
    }

    // ------------------------------------------------------ backpressure
    void pausedReadsThrottleAFastChild() {
        QTemporaryDir dir;
        const QString file = dir.filePath("big.txt");
        {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QByteArray line = "0123456789012345678901234567890123456789012345678901234567890123456789\r\n";
            for (int i = 0; i < 60000; ++i) {  // ~4 MB
                f.write(line);
            }
            f.write("END-OF-BIG-FILE\r\n");
        }
        Collector c;
        ConPtySession s;
        s.setReadPaused(true);
        s.start(cmdOptions(L"/c type \"" + QDir::toNativeSeparators(file).toStdWString() + L"\""), c.callbacks());
        QVERIFY(c.waitFor([&] { return c.started; }));
        QTest::qWait(1500);
        {
            std::lock_guard l(c.m);
            QVERIFY2(c.output.size() < 256 * 1024, "reads continued while paused");
            QVERIFY(!c.finished);  // the child is blocked on a full pipe
        }
        s.setReadPaused(false);
        QVERIFY(c.waitForFinished(60s));
        QVERIFY(c.text().find("END-OF-BIG-FILE") != std::string::npos);
        QCOMPARE(c.exitCode, 0ul);
    }

    // ----------------------------------------------------------- hygiene
    void noHandlesLeakAcrossManySessions() {
        // Each session path is measured separately so a leak points at its cause. The first
        // iterations absorb one-time allocations; a real per-session leak keeps growing after.
        // Baseline established with a standalone program (CreatePseudoConsole +
        // ClosePseudoConsole only, no process, no threads): Windows itself keeps one
        // handle per pseudoconsole (observed on 10.0.22631). The wrapper must add
        // nothing on top of that; the start-failure path creates no pseudoconsole and must be flat.
        struct Path {
            const char* name;
            int osHandlesPerSession;
            std::function<bool()> run;
        };
        const std::vector<Path> paths = {
            {"normal exit", 1,
             [&] {
                 Collector c;
                 ConPtySession s;
                 s.start(cmdOptions(L"/c echo leak-check"), c.callbacks());
                 return c.waitForFinished();
             }},
            {"start failure", 0,
             [&] {
                 Collector c;
                 ConPtySession s;
                 ConPtyOptions o = cmdOptions(L"");
                 o.applicationName = L"C:\\nope.exe";
                 o.commandLine = L"\"C:\\nope.exe\"";
                 s.start(o, c.callbacks());
                 return c.waitFor([&] { return c.startFailed; });
             }},
            {"kill", 1,
             [&] {
                 Collector c;
                 ConPtySession s;
                 s.start(cmdOptions(L""), c.callbacks());
                 if (!c.waitForOutput(">")) {
                     return false;
                 }
                 s.kill();
                 return c.waitForFinished(15s);
             }},
            {"graceful stop", 1,
             [&] {
                 Collector c;
                 ConPtySession s;
                 s.start(cmdOptions(L""), c.callbacks());
                 if (!c.waitForOutput(">")) {
                     return false;
                 }
                 s.requestStop();
                 return c.waitForFinished(15s);
             }},
        };
        QStringList leaks;
        for (const Path& p : paths) {
            for (int i = 0; i < 3; ++i) {
                QVERIFY(p.run());
            }
            QTest::qWait(300);
            const DWORD steady = handleCount();
            for (int i = 0; i < 8; ++i) {
                QVERIFY(p.run());
            }
            QTest::qWait(300);
            const DWORD after = handleCount();
            qInfo() << "handles" << p.name << ": steady" << steady << "-> after 8 more" << after << "(OS baseline" << p.osHandlesPerSession * 8 << ")";
            if (after > steady + static_cast<DWORD>(p.osHandlesPerSession * 8 + 2)) {
                leaks << QString("'%1' leaks handles: %2 -> %3").arg(p.name).arg(steady).arg(after);
            }
        }
        QVERIFY2(leaks.isEmpty(), qPrintable(leaks.join("; ")));
    }

    void childDoesNotInheritRedirectedStandardHandles() {
        // Regression: a parent with redirected stdout (scripts, CI, launchers) must not
        // leak that stream into the child; the child's output belongs to the pseudoconsole.
        HANDLE readEnd = nullptr;
        HANDLE writeEnd = nullptr;
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        QVERIFY(::CreatePipe(&readEnd, &writeEnd, &sa, 0));
        WinHandle r(readEnd);
        WinHandle w(writeEnd);
        const HANDLE oldOut = ::GetStdHandle(STD_OUTPUT_HANDLE);
        const HANDLE oldErr = ::GetStdHandle(STD_ERROR_HANDLE);
        ::SetStdHandle(STD_OUTPUT_HANDLE, w.get());
        ::SetStdHandle(STD_ERROR_HANDLE, w.get());
        Collector c;
        {
            ConPtySession s;
            s.start(cmdOptions(L"/c echo to-the-pty"), c.callbacks());
            QVERIFY(c.waitForFinished());
        }
        ::SetStdHandle(STD_OUTPUT_HANDLE, oldOut);
        ::SetStdHandle(STD_ERROR_HANDLE, oldErr);
        QVERIFY(c.text().find("to-the-pty") != std::string::npos);
        DWORD available = 0;
        QVERIFY(::PeekNamedPipe(r.get(), nullptr, 0, nullptr, &available, nullptr));
        QCOMPARE(available, 0ul);
    }

    void whatReachesTheTerminalForAlternateScreenSwitches() {
        // Empirical probe, recorded in docs/windows/conpty.md: does the child's
        // ESC[?1049h survive conhost, in each pseudoconsole mode?
        for (const bool passthrough : {false, true}) {
            Collector c;
            ConPtySession s;
            ConPtyOptions o = cmdOptions(L"");
            o.preferPassthrough = passthrough;
            s.start(o, c.callbacks());
            QVERIFY(c.waitForOutput(">"));
            const std::string command =
                "powershell -NoProfile -Command \"$e=[char]27; [Console]::Write(\\\"$e[?1049hALT-BODY$e[?1049l\\\")\"\r";
            QVERIFY(s.write(command.data(), command.size()));
            QVERIFY(c.waitForOutput("ALT-BODY", 60000ms));
            QTest::qWait(500);
            const std::string out = c.text();
            qInfo().noquote() << "mode" << (passthrough ? "passthrough-requested" : "default") << "(passthrough active:" << s.passthroughActive()
                              << ") raw stream contains ESC[?1049h:" << (out.find("\x1b[?1049h") != std::string::npos)
                              << " ESC[?1049l:" << (out.find("\x1b[?1049l") != std::string::npos);
        }
    }

    void outputIsDeliveredRawWithoutDecoding() {
        // The session must pass bytes through untouched so the terminal engine can
        // handle UTF-8 sequences split across reads. Write a known multi-byte string.
        Collector c;
        ConPtySession s;
        s.start(cmdOptions(L"/c chcp 65001 >nul & echo \u4E2D\u6587-\u00e9"), c.callbacks());
        QVERIFY(c.waitForFinished());
        const std::string out = c.text();
        QVERIFY2(out.find("\xE4\xB8\xAD\xE6\x96\x87-\xC3\xA9") != std::string::npos, "UTF-8 bytes were altered");
    }
};

QTEST_MAIN(TestConPty)
#include "test_conpty.moc"

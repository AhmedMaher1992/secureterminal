#include <windows.h>
#include <winternl.h>

#include <optional>

#include <QSignalSpy>
#include <QtTest>

#include "shell/LocalShellTransport.h"
#include "terminal/TerminalSession.h"

using namespace st::shell;
using namespace st::terminal;
using namespace st::term;

namespace {

std::string rowText(const Terminal& t, int row) {
    std::string out;
    for (const Cell& c : t.screen().row(row).cells) {
        if (!c.isContinuation()) {
            appendCellText(out, c, t.clusters());
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

std::string screenText(const Terminal& t) {
    std::string out;
    for (int r = 0; r < t.rows(); ++r) {
        out += rowText(t, r) + "\n";
    }
    return out;
}

bool hasRow(const Terminal& t, const std::string& exact) {
    for (int r = 0; r < t.rows(); ++r) {
        if (rowText(t, r) == exact) {
            return true;
        }
    }
    return false;
}

bool contains(const Terminal& t, const std::string& needle) { return screenText(t).find(needle) != std::string::npos; }

ShellInfo findShell(ShellType type) {
    for (const auto& s : discoverShells(systemDiscoveryEnvironment())) {
        if (s.type == type) {
            return s;
        }
    }
    return {};
}

// A local shell wired to the Phase 1 session exactly like the application does it.
struct Rig {
    TerminalSession session;
    LocalShellTransport transport;

    explicit Rig(const LocalShellConfig& config, int cols = 100, int rows = 30)
        : session(TerminalConfig{cols, rows, 200000}), transport([&] {
              LocalShellConfig c = config;
              c.columns = static_cast<unsigned short>(cols);
              c.rows = static_cast<unsigned short>(rows);
              return c;
          }()) {
        session.attachTransport(&transport);
        transport.open();
    }

    Terminal& term() { return session.terminal(); }
    void type(const char* text) { session.sendText(QString::fromUtf8(text)); }
    bool ready() { return contains(term(), ">"); }
};

LocalShellConfig cmdConfig() {
    LocalShellConfig c;
    c.shell = findShell(ShellType::Cmd);
    return c;
}

LocalShellConfig powerShellConfig() {
    LocalShellConfig c;
    c.shell = findShell(ShellType::WindowsPowerShell);
    c.arguments = std::vector<std::wstring>{L"-NoLogo", L"-NoProfile"};
    return c;
}

constexpr int kWait = 30000;

// RTL_USER_PROCESS_PARAMETERS.ConsoleFlags bit 0 (CONSOLE_IGNORE_CTRL_C): set by SetConsoleCtrlHandler(nullptr, TRUE)
// or CREATE_NEW_PROCESS_GROUP and inherited by child processes. Offsets are the x64 layout (PEB+0x20, params+0x18).
constexpr std::size_t kPebProcessParameters = 0x20;
constexpr std::size_t kParamsConsoleFlags = 0x18;

bool ownIgnoresCtrlC() {
    auto* params = NtCurrentTeb()->ProcessEnvironmentBlock->ProcessParameters;
    return (*reinterpret_cast<const ULONG*>(reinterpret_cast<const BYTE*>(params) + kParamsConsoleFlags) & 1u) != 0;
}

// The same flag read from another process (nullopt when it cannot be read).
std::optional<bool> processIgnoresCtrlC(quint32 pid) {
    using QueryFn = LONG(NTAPI*)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
    static const auto query = reinterpret_cast<QueryFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (h == nullptr || query == nullptr) return std::nullopt;
    PROCESS_BASIC_INFORMATION pbi{};
    std::optional<bool> result;
    void* params = nullptr;
    ULONG flags = 0;
    if (query(h, ProcessBasicInformation, &pbi, sizeof pbi, nullptr) >= 0 &&
        ReadProcessMemory(h, reinterpret_cast<BYTE*>(pbi.PebBaseAddress) + kPebProcessParameters, &params, sizeof params, nullptr) &&
        ReadProcessMemory(h, reinterpret_cast<BYTE*>(params) + kParamsConsoleFlags, &flags, sizeof flags, nullptr)) {
        result = (flags & 1u) != 0;
    }
    CloseHandle(h);
    return result;
}

// Puts this process into the state it inherits when started from Git Bash/MSYS (which create native programs with
// Ctrl+C ignored) and restores the original state afterwards.
class InheritedCtrlCIgnore {
public:
    InheritedCtrlCIgnore() : m_was(ownIgnoresCtrlC()) { SetConsoleCtrlHandler(nullptr, TRUE); }
    ~InheritedCtrlCIgnore() { SetConsoleCtrlHandler(nullptr, m_was ? TRUE : FALSE); }
    InheritedCtrlCIgnore(const InheritedCtrlCIgnore&) = delete;
    InheritedCtrlCIgnore& operator=(const InheritedCtrlCIgnore&) = delete;

private:
    bool m_was;
};

}  // namespace

class TestLocalShell : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        qRegisterMetaType<st::terminal::TransportState>();
        QVERIFY2(!findShell(ShellType::Cmd).executablePath.empty(), "cmd.exe not discovered");
    }

    // ------------------------------------------------------------- cmd
    void cmdShowsABannerAndPrompt() {
        Rig rig(cmdConfig());
        QTRY_VERIFY_WITH_TIMEOUT(rig.transport.state() == TransportState::Open, kWait);
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Microsoft Windows"), kWait);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        QVERIFY(rig.transport.processId() != 0);
    }

    void typedCommandsRunAndProduceOutput() {
        Rig rig(cmdConfig());
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.type("echo Hello\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "Hello"), kWait);
        rig.type("cd\r");
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Users"), kWait);
        rig.type("set USERNAME\r");
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "USERNAME="), kWait);
        rig.type("dir /b C:\\Windows\\System32\\cmd.exe\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "cmd.exe"), kWait);
    }

    void keysFlowThroughTheTerminalInputLayer() {
        Rig rig(cmdConfig());
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        const auto press = [&](char32_t ch) {
            KeyEvent e;
            e.key = Key::Character;
            e.ch = ch;
            rig.session.sendKey(e);
        };
        const auto key = [&](Key k) {
            KeyEvent e;
            e.key = k;
            rig.session.sendKey(e);
        };
        for (const char c : std::string("echo abx")) {
            press(static_cast<char32_t>(c));
        }
        key(Key::Backspace);
        press('c');
        key(Key::Enter);
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "abc"), kWait);

        // Arrow keys: recall the previous command from history, then run it again.
        key(Key::Up);
        key(Key::Enter);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                int n = 0;
                for (int r = 0; r < rig.term().rows(); ++r) {
                    n += rowText(rig.term(), r) == "abc" ? 1 : 0;
                }
                return n >= 2;
            }(),
            kWait);
    }

    // Regression (Phase 8b): a test binary or app started from Git Bash inherits "ignore Ctrl+C"; ConPTY children
    // inherited it too, so Ctrl+C typed into the terminal never interrupted anything. The shell must start with
    // default Ctrl+C handling regardless of the state this process inherited.
    void ctrlCWorksWhenThisProcessIgnoresCtrlC() {
        InheritedCtrlCIgnore inherited;
        QVERIFY(ownIgnoresCtrlC());
        Rig rig(cmdConfig());
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        const auto shellIgnores = processIgnoresCtrlC(rig.transport.processId());
        QVERIFY2(shellIgnores.has_value(), "could not read the shell's process parameters");
        QVERIFY2(!*shellIgnores, "the shell inherited 'ignore Ctrl+C' from this process");

        rig.type("ping 127.0.0.1 -t\r");
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Reply from"), kWait);
        KeyEvent ctrlC;
        ctrlC.key = Key::Character;
        ctrlC.ch = U'c';
        ctrlC.modifiers = mod::Ctrl;
        rig.session.sendKey(ctrlC);
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Control-C") || contains(rig.term(), "Ping statistics"), 10000);
        rig.type("echo still-alive\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "still-alive"), kWait);
    }

    void ctrlCInterruptsARunningCommandWithoutKillingTheShell() {
        Rig rig(cmdConfig());
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.type("ping 127.0.0.1 -t\r");
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Reply from"), kWait);

        KeyEvent ctrlC;
        ctrlC.key = Key::Character;
        ctrlC.ch = U'c';
        ctrlC.modifiers = mod::Ctrl;
        rig.session.sendKey(ctrlC);  // encoded by the engine as 0x03; ConPTY turns it into CTRL_C_EVENT
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Control-C") || contains(rig.term(), "Ping statistics"), kWait);

        // The same shell process is still alive and accepts commands.
        const quint32 pid = rig.transport.processId();
        rig.type("echo after-interrupt\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "after-interrupt"), kWait);
        QCOMPARE(rig.transport.processId(), pid);
        QVERIFY(rig.transport.state() == TransportState::Open);
    }

    void unicodeRoundTrips() {
        Rig rig(cmdConfig());
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.type("echo English caf\xC3\xA9\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "English caf\xC3\xA9"), kWait);
        rig.type("echo \xE4\xB8\xAD\xE6\x96\x87 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "\xE4\xB8\xAD\xE6\x96\x87 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4"), kWait);
        rig.type("echo \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xF0\x9F\x98\x80\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xF0\x9F\x98\x80"), kWait);
    }

    void exitCodeAndStateAreReported() {
        Rig rig(cmdConfig());
        QSignalSpy exited(&rig.transport, &LocalShellTransport::exited);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.type("exit 3\r");
        QTRY_COMPARE_WITH_TIMEOUT(exited.count(), 1, kWait);
        QCOMPARE(exited.at(0).at(0).toUInt(), 3u);
        QCOMPARE(*rig.transport.exitCode(), 3u);
        QVERIFY(rig.transport.state() == TransportState::Closed);
        QVERIFY(!rig.transport.isRunning());
    }

    void closeStopsTheShellGracefullyAndEmitsExit() {
        Rig rig(cmdConfig());
        QSignalSpy exited(&rig.transport, &LocalShellTransport::exited);
        QSignalSpy states(&rig.transport, &TerminalTransport::stateChanged);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.transport.close();
        QVERIFY(rig.transport.state() == TransportState::Closing);
        QTRY_COMPARE_WITH_TIMEOUT(exited.count(), 1, kWait);
        QVERIFY(rig.transport.state() == TransportState::Closed);
    }

    void destroyingTheTransportWhileOutputStreamsDoesNotHang() {
        QTemporaryDir dir;
        const QString file = dir.filePath("many.txt");
        {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            for (int i = 0; i < 100000; ++i) {
                f.write("Line " + QByteArray::number(i) + "\r\n");
            }
        }
        auto rig = std::make_unique<Rig>(cmdConfig());
        QTRY_VERIFY_WITH_TIMEOUT(rig->ready(), kWait);
        rig->type(("type \"" + QDir::toNativeSeparators(file).toStdString() + "\"\r").c_str());
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig->term(), "Line "), kWait);
        const quint32 pid = rig->transport.processId();
        QElapsedTimer t;
        t.start();
        rig.reset();  // kills the process tree and joins the I/O thread
        QVERIFY2(t.elapsed() < 5000, qPrintable(QString("shutdown took %1 ms").arg(t.elapsed())));
        QTest::qWait(300);
        HANDLE h = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (h != nullptr) {
            QCOMPARE(::WaitForSingleObject(h, 0), static_cast<DWORD>(WAIT_OBJECT_0));
            ::CloseHandle(h);
        }
    }

    // ------------------------------------------------------ configuration
    void environmentOverridesReachTheChildOnly() {
        QVERIFY(qgetenv("ST_LOCALSHELL_TEST").isEmpty());
        LocalShellConfig c = cmdConfig();
        c.environment = {{L"ST_LOCALSHELL_TEST", std::wstring(L"hello42")}};
        Rig rig(c);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.type("echo %ST_LOCALSHELL_TEST%\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "hello42"), kWait);
        rig.type("echo %COLORTERM%\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "truecolor"), kWait);
        QVERIFY(qgetenv("ST_LOCALSHELL_TEST").isEmpty());  // our own environment is untouched
    }

    void configuredWorkingDirectoryIsUsed() {
        QTemporaryDir dir;
        LocalShellConfig c = cmdConfig();
        c.workingDirectoryMode = WorkingDirectoryMode::Configured;
        c.workingDirectory = QDir::toNativeSeparators(dir.path()).toStdWString();
        Rig rig(c);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.type("cd\r");
        const std::string expected = QDir::toNativeSeparators(dir.path()).toStdString();
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), expected), kWait);
    }

    void missingWorkingDirectoryWarnsAndFallsBackToHome() {
        LocalShellConfig c = cmdConfig();
        c.workingDirectoryMode = WorkingDirectoryMode::Configured;
        c.workingDirectory = L"C:\\this\\does\\not\\exist";
        TerminalSession session(TerminalConfig{100, 30, 1000});
        LocalShellTransport transport(c);
        session.attachTransport(&transport);
        QSignalSpy warnings(&transport, &LocalShellTransport::warning);
        transport.open();
        QCOMPARE(warnings.count(), 1);
        QVERIFY(warnings.at(0).at(0).toString().contains("does not exist"));
        QTRY_VERIFY_WITH_TIMEOUT(contains(session.terminal(), ">"), kWait);
        const std::string home = qgetenv("USERPROFILE").toStdString();
        session.sendText("cd\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(session.terminal(), home), kWait);
    }

    void invalidExecutableFailsWithADescribedError() {
        LocalShellConfig c;
        c.shell.executablePath = L"C:\\nowhere\\shell.exe";
        c.shell.displayName = L"Ghost";
        TerminalSession session(TerminalConfig{80, 24, 100});
        LocalShellTransport transport(c);
        session.attachTransport(&transport);
        QSignalSpy errors(&transport, &TerminalTransport::errorOccurred);
        transport.open();
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, kWait);
        const QString msg = errors.at(0).at(0).toString();
        QVERIFY2(msg.contains("shell.exe") && msg.contains("error"), qPrintable(msg));
        QVERIFY(transport.state() == TransportState::Failed);
        QCOMPARE(transport.lastError(), msg);
    }

    void unsafeArgumentsAreRejectedBeforeAnythingStarts() {
        LocalShellConfig c = cmdConfig();
        c.arguments = std::vector<std::wstring>{std::wstring(L"a\0b", 3)};
        TerminalSession session(TerminalConfig{80, 24, 100});
        LocalShellTransport transport(c);
        QSignalSpy errors(&transport, &TerminalTransport::errorOccurred);
        transport.open();
        QCOMPARE(errors.count(), 1);
        QVERIFY(transport.state() == TransportState::Failed);
        QCOMPARE(transport.processId(), 0u);
    }

    void openingTwiceDoesNotStartASecondShell() {
        Rig rig(cmdConfig());
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        const quint32 pid = rig.transport.processId();
        rig.transport.open();
        QTest::qWait(300);
        QCOMPARE(rig.transport.processId(), pid);
    }

    // ------------------------------------------------------------ resize
    void sessionResizesReachTheShell() {
        Rig rig(cmdConfig(), 100, 30);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        const std::pair<int, int> sizes[] = {{80, 24}, {120, 40}, {160, 50}};
        for (const auto& [cols, rows] : sizes) {
            rig.session.resize(cols, rows);
            QCOMPARE(rig.term().cols(), cols);
            QTest::qWait(150);  // let the coalesced resize reach ConPTY
            rig.type("cls\r");
            QTest::qWait(300);
            rig.type("mode con\r");
            QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Columns:") && contains(rig.term(), "Lines:"), kWait);
            const std::string text = screenText(rig.term());
            const auto value = [&](const char* label) {
                const auto p = text.rfind(label);
                return p == std::string::npos ? -1 : std::atoi(text.c_str() + p + std::strlen(label));
            };
            QCOMPARE(value("Columns:"), cols);
            QCOMPARE(value("Lines:"), rows);
        }
    }

    void rapidResizesAreCoalesced() {
        Rig rig(cmdConfig(), 100, 30);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        const int before = rig.transport.resizeCallCount();
        for (int i = 0; i < 200; ++i) {
            rig.session.resize(40 + i % 90, 10 + i % 30);
        }
        rig.session.resize(110, 35);
        QTest::qWait(200);
        const int calls = rig.transport.resizeCallCount() - before;
        QVERIFY2(calls < 60, qPrintable(QString("%1 ConPTY resizes for 201 requests").arg(calls)));
        QVERIFY(calls >= 2);  // the leading edge and the final size
        rig.type("cls\r");
        QTest::qWait(300);
        rig.type("mode con\r");
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Columns:"), kWait);
        const std::string text = screenText(rig.term());
        QCOMPARE(std::atoi(text.c_str() + text.rfind("Columns:") + 8), 110);
    }

    void extremelySmallTerminalsDoNotBreakTheSession() {
        Rig rig(cmdConfig(), 100, 30);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        for (const auto& [c, r] : {std::pair{1, 1}, {2, 2}, {5, 3}, {10, 2}}) {
            rig.session.resize(c, r);
            QTest::qWait(60);
        }
        rig.session.resize(100, 30);
        QTest::qWait(200);
        rig.type("echo survived\r");
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "survived"), kWait);
    }

    void aOneRowPaneStaysInStepWithItsTwoRowConsole() {
        // Phase 14: the console behind a one-row pane has two rows (ConPtySession::kMinConsoleRows). Output arriving
        // while the sizes differ must not leave the screen wrong once the pane is larger again.
        Rig rig(cmdConfig(), 100, 30);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.session.resize(100, 1);
        QTest::qWait(200);
        rig.type("set /a 4000+1\r");
        QTest::qWait(500);
        rig.session.resize(100, 30);
        QTest::qWait(300);
        rig.type("echo in-step\r");
        QTRY_VERIFY2_WITH_TIMEOUT(hasRow(rig.term(), "in-step"), screenText(rig.term()).c_str(), kWait);
        // The prompt that follows is where the cursor is, with nothing after it on its row.
        const auto cursorRow = [&] { return rowText(rig.term(), rig.term().cursor().row); };
        QTRY_VERIFY2_WITH_TIMEOUT(!cursorRow().empty() && cursorRow().back() == '>', screenText(rig.term()).c_str(), kWait);
        QCOMPARE(static_cast<int>(cursorRow().size()), rig.term().cursor().col);
    }

    // ------------------------------------------------------ PowerShell
    void windowsPowerShellRunsCommands() {
        Rig rig(powerShellConfig());
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "PS "), kWait * 2);
        rig.type("Write-Host \"Hello\"\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "Hello"), kWait);
        rig.type("(Get-Location).Path\r");
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "Users"), kWait);
        rig.type("$PSVersionTable.PSVersion.Major\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "5"), kWait);
        rig.type("(Get-ChildItem C:\\Windows\\System32\\cmd.exe).Name\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "cmd.exe"), kWait);
    }

    void ansiColorsFromPowerShellReachTheEngine() {
        Rig rig(powerShellConfig());
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "PS "), kWait * 2);
        rig.type("Write-Host ([char]27 + '[31mRED' + [char]27 + '[0m' + ' ' + [char]27 + '[38;2;255;128;0mORANGE' + [char]27 + '[0m')\r");
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (int r = 0; r < rig.term().rows(); ++r) {
                    if (rowText(rig.term(), r) == "RED ORANGE") {
                        const Cell& red = rig.term().screen().cell(r, 0);
                        const Cell& orange = rig.term().screen().cell(r, 4);
                        return red.fg == indexedColor(1) && orange.fg == rgbColor(255, 128, 0);
                    }
                }
                return false;
            }(),
            kWait);
    }

    void fullScreenApplicationRendersAndRestoresTheScreen() {
        Rig rig(powerShellConfig());
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "PS "), kWait * 2);
        rig.type("Write-Host 'before-fullscreen'\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "before-fullscreen"), kWait);
        // A script that behaves like vim/less: enters the alternate screen, clears, draws at
        // absolute positions, waits, leaves. (The inbox ConPTY consumes the ?1049 switch itself
        // and redraws the viewport, so the engine's own alternate screen is not entered; what
        // matters to the user is that the application draws correctly and the screen is restored.)
        rig.type("$e=[char]27; [Console]::Write(\"$e[?1049h$e[2J$e[1;1HFULLSCREEN-MARKER$e[5;10Hcentered\"); Start-Sleep 3; [Console]::Write(\"$e[?1049l\")\r");
        QTRY_VERIFY2_WITH_TIMEOUT(rowText(rig.term(), 0) == "FULLSCREEN-MARKER" && rowText(rig.term(), 4) == "         centered",
                                  screenText(rig.term()).c_str(), kWait);
        qInfo() << "engine alternate screen active during the full-screen app:" << rig.term().alternateScreenActive();
        QVERIFY(!contains(rig.term(), "before-fullscreen"));  // the application owns the whole screen
        QTRY_VERIFY2_WITH_TIMEOUT(contains(rig.term(), "before-fullscreen") && rowText(rig.term(), 0) != "FULLSCREEN-MARKER",
                                  screenText(rig.term()).c_str(), kWait);  // restored afterwards
        rig.type("Write-Host 'still-usable'\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "still-usable"), kWait);
    }

    void realVimWhenAvailable() {
        const QString vim = qEnvironmentVariable("LOCALAPPDATA") + "/Programs/Git/usr/bin/vim.exe";
        if (!QFileInfo::exists(vim)) {
            QSKIP("vim.exe (Git for Windows) not installed");
        }
        QTemporaryDir dir;
        LocalShellConfig config = cmdConfig();
        config.environment = {{L"TERM", std::wstring(L"xterm-256color")}};  // MSYS programs take their terminal type from TERM
        Rig rig(config);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        rig.type("echo before-vim\r");
        QTRY_VERIFY_WITH_TIMEOUT(hasRow(rig.term(), "before-vim"), kWait);
        rig.type(("\"" + QDir::toNativeSeparators(vim).toStdString() + "\" -u NONE -N \"" + QDir::toNativeSeparators(dir.filePath("t.txt")).toStdString() + "\"\r").c_str());
        // vim fills the empty buffer with '~' lines and shows a status line.
        QTRY_VERIFY2_WITH_TIMEOUT(rowText(rig.term(), 1) == "~" && rowText(rig.term(), 5) == "~" && contains(rig.term(), "[New]"),
                                  screenText(rig.term()).c_str(), kWait);
        qInfo() << "engine alternate screen active inside vim:" << rig.term().alternateScreenActive();
        rig.type("ihello from vim");
        KeyEvent e;
        e.key = Key::Escape;
        rig.session.sendKey(e);
        QTRY_VERIFY2_WITH_TIMEOUT(rowText(rig.term(), 0) == "hello from vim", screenText(rig.term()).c_str(), kWait);
        rig.type(":q!\r");
        QTRY_VERIFY2_WITH_TIMEOUT(contains(rig.term(), "before-vim") && rig.ready() && rowText(rig.term(), 0) != "hello from vim",
                                  screenText(rig.term()).c_str(), kWait);
    }

    void pwshWhenInstalled() {
        const ShellInfo pwsh = findShell(ShellType::PowerShell);
        if (pwsh.executablePath.empty()) {
            QSKIP("PowerShell 7 (pwsh.exe) is not installed on this machine");
        }
        LocalShellConfig c;
        c.shell = pwsh;
        Rig rig(c);
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "PS "), kWait * 2);
        rig.type("$PSVersionTable.PSVersion.Major\r");
        QTRY_VERIFY_WITH_TIMEOUT(contains(rig.term(), "7"), kWait);
    }

    // ------------------------------------------------------ backpressure
    void highOutputIsThrottledAndCompletes() {
        QTemporaryDir dir;
        const QString file = dir.filePath("lines.txt");
        constexpr int kLines = 300000;
        {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QByteArray buffer;
            for (int i = 1; i <= kLines; ++i) {
                buffer += "Line " + QByteArray::number(i) + "\r\n";
                if (buffer.size() > (1 << 16)) {
                    f.write(buffer);
                    buffer.clear();
                }
            }
            f.write(buffer);
        }
        Rig rig(cmdConfig(), 120, 40);
        QTRY_VERIFY_WITH_TIMEOUT(rig.ready(), kWait);
        qint64 maxPending = 0;
        rig.type(("type \"" + QDir::toNativeSeparators(file).toStdString() + "\" & echo DONE-MARKER\r").c_str());

        QElapsedTimer timer;
        timer.start();
        qint64 maxGap = 0;
        qint64 last = timer.elapsed();
        while (!hasRow(rig.term(), "DONE-MARKER") && timer.elapsed() < 120000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            maxPending = std::max(maxPending, rig.session.pendingBytes());
            const qint64 now = timer.elapsed();
            maxGap = std::max(maxGap, now - last);
            last = now;
        }
        QVERIFY2(hasRow(rig.term(), "DONE-MARKER"), "output never completed");
        qInfo() << "300k lines via ConPTY:" << timer.elapsed() << "ms, max parse backlog" << maxPending / 1024 << "KB, worst event-loop gap"
                << maxGap << "ms, history" << rig.term().scrollbackSize() << "lines";
        QVERIFY2(maxPending < 16 * 1024 * 1024, "the parse backlog was not bounded");
#ifdef __SANITIZE_ADDRESS__
        constexpr int kMaxStallMs = 5000;  // ASan slows the engine several-fold
#else
        constexpr int kMaxStallMs = 1000;
#endif
        QVERIFY2(maxGap < kMaxStallMs, "the event loop stalled");
        QVERIFY(rig.term().scrollbackSize() >= 190000);  // the rig keeps at most 200,000 lines of history
    }
};

QTEST_MAIN(TestLocalShell)
#include "test_localshell.moc"

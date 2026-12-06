#include <windows.h>
#include <shellapi.h>

#include <QtTest>
#include <map>
#include <random>
#include <set>

#include "shell/CommandLine.h"
#include "shell/EnvironmentBlock.h"
#include "shell/ShellDiscovery.h"
#include "shell/WorkingDirectory.h"

using namespace st::shell;

namespace {

// Parses a command line exactly as a Windows program's startup code would.
std::vector<std::wstring> parseWithWindows(const std::wstring& commandLine) {
    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(commandLine.c_str(), &argc);
    std::vector<std::wstring> out;
    if (argv != nullptr) {
        for (int i = 0; i < argc; ++i) {
            out.emplace_back(argv[i]);
        }
        ::LocalFree(argv);
    }
    return out;
}

QString q(const std::wstring& s) { return QString::fromStdWString(s); }

// A simulated machine for shell discovery.
struct FakeMachine {
    std::set<std::wstring> files;
    std::map<std::wstring, std::wstring> env;
    std::map<std::wstring, std::wstring> pathHits;
    std::map<std::wstring, std::wstring> registry;
    std::map<std::wstring, std::vector<std::wstring>> dirs;
    std::wstring system = L"C:\\Windows\\System32";

    DiscoveryEnvironment make() const {
        DiscoveryEnvironment e;
        e.fileExists = [this](const std::wstring& p) { return files.count(p) > 0; };
        e.getEnv = [this](const std::wstring& n) {
            const auto it = env.find(n);
            return it == env.end() ? std::wstring() : it->second;
        };
        e.systemDirectory = [this] { return system; };
        e.searchPath = [this](const std::wstring& n) {
            const auto it = pathHits.find(n);
            return it == pathHits.end() ? std::wstring() : it->second;
        };
        e.registryAppPath = [this](const std::wstring& n) {
            const auto it = registry.find(n);
            return it == registry.end() ? std::wstring() : it->second;
        };
        e.subdirectories = [this](const std::wstring& d) {
            const auto it = dirs.find(d);
            return it == dirs.end() ? std::vector<std::wstring>() : it->second;
        };
        return e;
    }
};

}  // namespace

class TestShellConfig : public QObject {
    Q_OBJECT
private slots:
    // ----------------------------------------------------------- quoting
    void quotingLeavesSimpleArgumentsAlone() {
        QCOMPARE(q(quoteArgument(L"plain")), QString("plain"));
        QCOMPARE(q(quoteArgument(L"/k")), QString("/k"));
        QCOMPARE(q(quoteArgument(L"-NoLogo")), QString("-NoLogo"));
    }

    void quotingHandlesSpecialCases() {
        QCOMPARE(q(quoteArgument(L"")), QString("\"\""));
        QCOMPARE(q(quoteArgument(L"two words")), QString("\"two words\""));
        QCOMPARE(q(quoteArgument(L"a\"b")), QString("\"a\\\"b\""));
        QCOMPARE(q(quoteArgument(L"dir with space\\")), QString("\"dir with space\\\\\""));  // trailing backslash doubled
        QCOMPARE(q(quoteArgument(L"a\\\"b")), QString("\"a\\\\\\\"b\""));                   // backslash before quote
        QCOMPARE(q(quoteArgument(L"C:\\no\\spaces\\")), QString("C:\\no\\spaces\\"));       // backslashes alone are fine
        QCOMPARE(q(quoteArgument(L"x", true)), QString("\"x\""));
    }

    void commandLineQuotesTheExecutablePath() {
        const auto r = buildCommandLine(L"C:\\Program Files\\PowerShell\\7\\pwsh.exe", {L"-NoLogo", L"-Command", L"Get-Date; 'x y'"});
        QVERIFY(r.ok);
        QCOMPARE(q(r.commandLine), QString("\"C:\\Program Files\\PowerShell\\7\\pwsh.exe\" -NoLogo -Command \"Get-Date; 'x y'\""));
    }

    void commandLineRejectsUnsafeInput() {
        QVERIFY(!buildCommandLine(L"", {}).ok);
        QVERIFY(!buildCommandLine(L"C:\\a\"b\\x.exe", {}).ok);        // a quote in the path could end argv[0] early
        QVERIFY(!buildCommandLine(L"C:\\a\nb.exe", {}).ok);
        QVERIFY(!buildCommandLine(L"C:\\x.exe", {std::wstring(L"a\0b", 3)}).ok);
        QVERIFY(!buildCommandLine(L"C:\\x.exe", {std::wstring(L"a\0b", 3)}).error.empty());
    }

    void injectionAttemptsStayInsideOneArgument() {
        const std::vector<std::wstring> hostile = {
            L"foo\" & calc.exe & \"", L"\" -ExecutionPolicy Bypass \"", L"a\\\" b", L"%COMSPEC%", L"^& whoami", L"line1\nline2",
            L"trailing\\", L"\\\\server\\share\\", L"\"", L"\\\"", L"\\\\\"", L"tab\there"};
        for (const auto& arg : hostile) {
            const auto r = buildCommandLine(L"C:\\Program Files\\x\\tool.exe", {L"first", arg, L"last"});
            QVERIFY(r.ok);
            const auto parsed = parseWithWindows(r.commandLine);
            QCOMPARE(parsed.size(), std::size_t{4});
            QCOMPARE(q(parsed[0]), QString("C:\\Program Files\\x\\tool.exe"));
            QCOMPARE(q(parsed[2]), q(arg));
            QCOMPARE(q(parsed[3]), QString("last"));
        }
    }

    void randomArgumentsRoundTripThroughTheWindowsParser() {
        std::mt19937 rng(77);
        const std::wstring alphabet = L"ab \t\"\\&|^%<>'`$中\u00e9\u0645";
        for (int i = 0; i < 3000; ++i) {
            std::vector<std::wstring> args;
            const int n = static_cast<int>(rng() % 4);
            for (int a = 0; a < n; ++a) {
                std::wstring s;
                const int len = static_cast<int>(rng() % 9);
                for (int c = 0; c < len; ++c) {
                    s.push_back(alphabet[rng() % alphabet.size()]);
                }
                if (s.empty()) {
                    s = L"x";  // CommandLineToArgvW cannot distinguish an empty trailing argument reliably in all cases
                }
                args.push_back(s);
            }
            const auto r = buildCommandLine(L"C:\\Some Dir\\tool.exe", args);
            QVERIFY(r.ok);
            const auto parsed = parseWithWindows(r.commandLine);
            QCOMPARE(parsed.size(), args.size() + 1);
            for (std::size_t k = 0; k < args.size(); ++k) {
                QVERIFY2(parsed[k + 1] == args[k], qPrintable(QString("iteration %1 arg %2: %3").arg(i).arg(k).arg(q(r.commandLine))));
            }
        }
    }

    void unicodePathsAreSupported() {
        const auto r = buildCommandLine(L"C:\\Users\\\u0645\u062D\u0645\u062F\\\u4E2D\u6587 dir\\sh.exe", {L"\u65E5\u672C\u8A9E arg"});
        QVERIFY(r.ok);
        const auto parsed = parseWithWindows(r.commandLine);
        QCOMPARE(q(parsed[0]), QString::fromWCharArray(L"C:\\Users\\\u0645\u062D\u0645\u062F\\\u4E2D\u6587 dir\\sh.exe"));
        QCOMPARE(q(parsed[1]), QString::fromWCharArray(L"\u65E5\u672C\u8A9E arg"));
    }

    // ------------------------------------------------------- environment
    void environmentOverridesAreCaseInsensitiveAndSorted() {
        std::vector<EnvVar> base = {{L"Path", L"C:\\bin"}, {L"zeta", L"1"}, {L"ALPHA", L"2"}};
        const auto r = buildEnvironmentBlock(base, {{L"PATH", std::wstring(L"D:\\x")}, {L"New", std::wstring(L"v")}, {L"zeta", std::nullopt}});
        QVERIFY(r.ok);
        const auto vars = parseEnvironmentBlock(r.block.data());
        QCOMPARE(vars.size(), std::size_t{3});
        QCOMPARE(q(vars[0].first), QString("ALPHA"));
        QCOMPARE(q(vars[1].first), QString("New"));
        QCOMPARE(q(vars[2].first), QString("PATH"));  // the override's spelling wins
        QCOMPARE(q(vars[2].second), QString("D:\\x"));
        // double NUL terminated
        QCOMPARE(r.block[r.block.size() - 1], L'\0');
        QCOMPARE(r.block[r.block.size() - 2], L'\0');
    }

    void emptyEnvironmentIsStillATerminatedBlock() {
        const auto r = buildEnvironmentBlock({}, {});
        QVERIFY(r.ok);
        QCOMPARE(r.block.size(), std::size_t{2});
    }

    void invalidEnvironmentEntriesAreRejected() {
        QVERIFY(!buildEnvironmentBlock({}, {{L"", std::wstring(L"v")}}).ok);
        QVERIFY(!buildEnvironmentBlock({}, {{L"A=B", std::wstring(L"v")}}).ok);
        QVERIFY(!buildEnvironmentBlock({}, {{std::wstring(L"A\0B", 3), std::wstring(L"v")}}).ok);
        QVERIFY(!buildEnvironmentBlock({}, {{L"A", std::wstring(L"v\0w", 3)}}).ok);
    }

    void hiddenDriveEntriesSurviveParsing() {
        const wchar_t block[] = L"=C:=C:\\dir\0PATH=x\0\0";
        const auto vars = parseEnvironmentBlock(block);
        QCOMPARE(vars.size(), std::size_t{2});
        QCOMPARE(q(vars[0].first), QString("=C:"));
        QCOMPARE(q(vars[0].second), QString("C:\\dir"));
    }

    void buildingAnEnvironmentDoesNotChangeOurOwn() {
        const QByteArray before = qgetenv("ST_PHASE2_PROBE");
        QVERIFY(before.isEmpty());
        LPWCH raw = ::GetEnvironmentStringsW();
        auto base = parseEnvironmentBlock(raw);
        ::FreeEnvironmentStringsW(raw);
        const auto r = buildEnvironmentBlock(base, {{L"ST_PHASE2_PROBE", std::wstring(L"1")}});
        QVERIFY(r.ok);
        QVERIFY(qgetenv("ST_PHASE2_PROBE").isEmpty());
        bool hasPath = false;
        for (const auto& v : parseEnvironmentBlock(r.block.data())) {
            hasPath = hasPath || _wcsicmp(v.first.c_str(), L"PATH") == 0;
        }
        QVERIFY(hasPath);  // the inherited environment is preserved
    }

    // -------------------------------------------------- working directory
    void workingDirectoryResolution() {
        const auto isDir = [](const std::wstring& p) { return p == L"C:\\work" || p == L"C:\\Users\\me"; };
        auto r = resolveWorkingDirectory(WorkingDirectoryMode::Configured, L"C:\\work", L"C:\\Users\\me", isDir);
        QCOMPARE(q(r.path), QString("C:\\work"));
        QVERIFY(r.warning.empty());

        r = resolveWorkingDirectory(WorkingDirectoryMode::Configured, L"C:\\missing", L"C:\\Users\\me", isDir);
        QCOMPARE(q(r.path), QString("C:\\Users\\me"));
        QVERIFY(r.warning.find(L"C:\\missing") != std::wstring::npos);  // names the bad directory

        r = resolveWorkingDirectory(WorkingDirectoryMode::Home, L"", L"C:\\Users\\me", isDir);
        QCOMPARE(q(r.path), QString("C:\\Users\\me"));

        r = resolveWorkingDirectory(WorkingDirectoryMode::Inherit, L"C:\\work", L"C:\\Users\\me", isDir);
        QVERIFY(r.path.empty());
        QVERIFY(r.warning.empty());

        r = resolveWorkingDirectory(WorkingDirectoryMode::Configured, L"C:\\missing", L"C:\\gone", isDir);
        QVERIFY(r.path.empty());          // falls back to inheriting rather than failing
        QVERIFY(!r.warning.empty());

        r = resolveWorkingDirectory(WorkingDirectoryMode::Configured, L"", L"C:\\Users\\me", isDir);
        QVERIFY(!r.warning.empty());
    }

    // --------------------------------------------------------- discovery
    void discoversOnlyWhatIsInstalled() {
        FakeMachine m;
        m.files = {L"C:\\Windows\\System32\\cmd.exe"};
        m.env = {{L"ComSpec", L"C:\\Windows\\System32\\cmd.exe"}};
        auto shells = discoverShells(m.make());
        QCOMPARE(shells.size(), std::size_t{1});
        QVERIFY(shells[0].type == ShellType::Cmd);
        QCOMPARE(q(shells[0].displayName), QString("Command Prompt"));

        m.files.insert(L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
        shells = discoverShells(m.make());
        QCOMPARE(shells.size(), std::size_t{2});
        QVERIFY(shells[0].type == ShellType::WindowsPowerShell);
        QCOMPARE(shells[0].defaultArguments, std::vector<std::wstring>{L"-NoLogo"});
    }

    void missingComSpecFallsBackToTheSystemDirectory() {
        FakeMachine m;
        m.files = {L"C:\\Windows\\System32\\cmd.exe"};
        m.env = {{L"ComSpec", L"Z:\\does\\not\\exist\\cmd.exe"}};
        const auto shells = discoverShells(m.make());
        QCOMPARE(shells.size(), std::size_t{1});
        QCOMPARE(q(shells[0].executablePath), QString("C:\\Windows\\System32\\cmd.exe"));
    }

    void noShellsAtAll() {
        FakeMachine m;
        QVERIFY(discoverShells(m.make()).empty());
        QVERIFY(!preferredShell({}).has_value());
    }

    void findsPwshThroughPathRegistryProgramFilesAndStoreAlias() {
        {
            FakeMachine m;
            m.files = {L"C:\\tools\\pwsh.exe"};
            m.pathHits = {{L"pwsh.exe", L"C:\\tools\\pwsh.exe"}};
            const auto shells = discoverShells(m.make());
            QCOMPARE(shells.size(), std::size_t{1});
            QVERIFY(shells[0].type == ShellType::PowerShell);
        }
        {
            FakeMachine m;
            m.files = {L"D:\\apps\\pwsh.exe"};
            m.registry = {{L"pwsh.exe", L"D:\\apps\\pwsh.exe"}};
            QCOMPARE(discoverShells(m.make()).size(), std::size_t{1});
        }
        {
            FakeMachine m;
            m.env = {{L"ProgramFiles", L"C:\\Program Files"}};
            m.dirs = {{L"C:\\Program Files\\PowerShell", {L"6", L"7", L"7-preview", L"10"}}};
            m.files = {L"C:\\Program Files\\PowerShell\\7\\pwsh.exe", L"C:\\Program Files\\PowerShell\\6\\pwsh.exe",
                       L"C:\\Program Files\\PowerShell\\7-preview\\pwsh.exe"};
            const auto shells = discoverShells(m.make());
            QCOMPARE(shells.size(), std::size_t{1});
            QCOMPARE(q(shells[0].executablePath), QString("C:\\Program Files\\PowerShell\\7\\pwsh.exe"));  // highest installed stable
        }
        {
            FakeMachine m;
            m.env = {{L"LOCALAPPDATA", L"C:\\Users\\me\\AppData\\Local"}};
            m.files = {L"C:\\Users\\me\\AppData\\Local\\Microsoft\\WindowsApps\\pwsh.exe"};
            QCOMPARE(discoverShells(m.make()).size(), std::size_t{1});
        }
    }

    void pwshPointingAtANonexistentFileIsIgnored() {
        FakeMachine m;
        m.pathHits = {{L"pwsh.exe", L"C:\\ghost\\pwsh.exe"}};  // PATH entry whose file vanished
        QVERIFY(discoverShells(m.make()).empty());
    }

    void duplicatesAreCollapsed() {
        FakeMachine m;
        m.files = {L"C:\\Windows\\System32\\cmd.exe"};
        m.env = {{L"ComSpec", L"c:\\windows\\system32\\CMD.EXE"}};  // same file, different case
        m.files.insert(L"c:\\windows\\system32\\CMD.EXE");
        QCOMPARE(discoverShells(m.make()).size(), std::size_t{1});
    }

    void preferredShellOrder() {
        FakeMachine m;
        m.files = {L"C:\\Windows\\System32\\cmd.exe", L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe", L"C:\\p\\pwsh.exe"};
        m.pathHits = {{L"pwsh.exe", L"C:\\p\\pwsh.exe"}};
        auto shells = discoverShells(m.make());
        QCOMPARE(shells.size(), std::size_t{3});
        QVERIFY(preferredShell(shells)->type == ShellType::PowerShell);
        shells.erase(shells.begin());
        QVERIFY(preferredShell(shells)->type == ShellType::WindowsPowerShell);
        shells.erase(shells.begin());
        QVERIFY(preferredShell(shells)->type == ShellType::Cmd);
    }

    void customShellPathsAreClassifiedAndChecked() {
        FakeMachine m;
        m.files = {L"C:\\x\\CMD.EXE", L"C:\\x\\bash.exe", L"C:\\x\\PowerShell.exe"};
        const auto env = m.make();
        QVERIFY(shellFromPath(L"C:\\x\\CMD.EXE", env)->type == ShellType::Cmd);
        QVERIFY(shellFromPath(L"C:\\x\\PowerShell.exe", env)->type == ShellType::WindowsPowerShell);
        const auto bash = shellFromPath(L"C:\\x\\bash.exe", env);
        QVERIFY(bash->type == ShellType::Custom);
        QCOMPARE(q(bash->displayName), QString("bash.exe"));
        QVERIFY(!shellFromPath(L"C:\\x\\missing.exe", env).has_value());
    }

    void realMachineHasCmdAndWindowsPowerShell() {
        const auto shells = discoverShells(systemDiscoveryEnvironment());
        QVERIFY(!shells.empty());
        bool cmd = false;
        bool ps = false;
        for (const auto& s : shells) {
            QVERIFY2(::GetFileAttributesW(s.executablePath.c_str()) != INVALID_FILE_ATTRIBUTES, qPrintable(q(s.executablePath)));
            cmd = cmd || s.type == ShellType::Cmd;
            ps = ps || s.type == ShellType::WindowsPowerShell;
        }
        QVERIFY(cmd);
        QVERIFY(ps);
        qInfo() << "discovered shells:";
        for (const auto& s : shells) {
            qInfo().noquote() << "  " << q(s.displayName) << "->" << q(s.executablePath);
        }
        QVERIFY(preferredShell(shells).has_value());
    }
};

QTEST_APPLESS_MAIN(TestShellConfig)
#include "test_shellconfig.moc"

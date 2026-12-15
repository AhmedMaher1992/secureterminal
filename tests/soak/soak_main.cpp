// Phase 12 part 3.2: soak test (test-only tool, st_soak). The real MainWindow on the Windows platform runs for
// --minutes (default 60) with 12 panes that produce output every second: 4 local shells, 4 SSH and 4 Telnet panes to the
// Linux test container in Docker. Meanwhile it reconnects one SSH and one Telnet pane every 2 minutes, splits a pane and
// closes the new pane every 3 minutes, opens and closes a local tab every minute, uploads and downloads 8 MiB over SFTP
// every 30 s and runs a macro every 20 s. Phase 15: there is a second window, and the tab with the SSH panes moves between
// the two every 30 s; every minute an SSH pane is cloned into a new tab (closed after 20 s); every 45 s two panes are locked
// for 10 s, and every third time everything for a moment; every 2 minutes a snapshot is opened in a window of its own and
// closed after 20 s. Every minute it samples the process: private bytes, kernel handles, GDI and
// USER objects. Targets S1-S5 were written before the first run (build/p12/notes.md, docs/phase12-report.md).
//
//   st_soak --out <dir> [--minutes N] [--warmup N] [--lines-per-second N] [--scrollback N]
//
// The judged window starts at --warmup; without it, after the panes' histories are full (Phase 15, Judge.h). A pane that
// this program disconnected and is about to reconnect is in its planned gap, not down.
//
// Writes <dir>/soak.csv, <dir>/soak.md (the table and the verdicts) and <dir>/events.txt. Exit code 0 when every target
// is met. Docker with the test image must be running (ST_TEST_DOCKER_OFFLINE=1 keeps it to the layer cache).
#include <windows.h>
#include <psapi.h>
#include <dbghelp.h>
#include <crtdbg.h>
#include <atomic>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QItemSelectionModel>
#include <QTabWidget>
#include <QTableView>
#include <QTextStream>
#include <QTimer>
#include <QtTest>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>

#include "Judge.h"
#include "app/Settings.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "sftp/SftpDirectoryModel.h"
#include "ssh_fixture.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/MainWindow.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"
#include "ui/LockService.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "workspace/WorkspaceState.h"

using namespace st::sessions;
using st::workspace::PaneId;

namespace {

struct Sample {
    int minute = 0;
    double privateMb = 0;
    DWORD handles = 0;
    DWORD gdi = 0;
    DWORD user = 0;
    int panes = 0;
    int running = 0;
    int gap = 0;  // Phase 15: ended by the soak itself, its reconnect is due or under way
    std::size_t history = 0;  // Phase 13: history lines of all panes together
    QString activity;
};

Sample sampleNow(int minute) {
    Sample s;
    s.minute = minute;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc);
    s.privateMb = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
    GetProcessHandleCount(GetCurrentProcess(), &s.handles);
    s.gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    s.user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    return s;
}

struct UNICODE_STRING_LIKE {
    USHORT length;
    USHORT maximumLength;
    PWSTR buffer;
};

// Handles of this process by object type ("Event 412, File 37, ..."), for leak hunting. Uses the documented-in-winternl
// NtQueryInformationProcess(ProcessHandleInformation = 51) and NtQueryObject(ObjectTypeInformation = 2).
QString handleTypes() {
    using NtQip = LONG(WINAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    using NtQo = LONG(WINAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    static const auto qip = reinterpret_cast<NtQip>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryInformationProcess")));
    static const auto qo = reinterpret_cast<NtQo>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryObject")));
    if (qip == nullptr || qo == nullptr) return QStringLiteral("(not available)");
    struct Entry {
        HANDLE handle;
        ULONG_PTR count, pointerCount;
        ULONG access, typeIndex, attributes, reserved;
    };
    std::vector<char> buffer(1 << 20);
    ULONG needed = 0;
    if (qip(GetCurrentProcess(), 51, buffer.data(), static_cast<ULONG>(buffer.size()), &needed) < 0) return QStringLiteral("(query failed)");
    const auto count = *reinterpret_cast<ULONG_PTR*>(buffer.data());
    const auto* entries = reinterpret_cast<const Entry*>(buffer.data() + 2 * sizeof(ULONG_PTR));
    std::map<QString, int> byType;
    std::vector<char> info(4096);
    for (ULONG_PTR i = 0; i < count; ++i) {
        ULONG len = 0;
        QString name = QStringLiteral("?");
        if (qo(entries[i].handle, 2, info.data(), static_cast<ULONG>(info.size()), &len) >= 0) {
            const auto* us = reinterpret_cast<const UNICODE_STRING_LIKE*>(info.data());
            name = QString::fromWCharArray(us->buffer, us->length / 2);
        }
        ++byType[name];
    }
    QStringList parts;
    for (const auto& [type, n] : byType) parts << QStringLiteral("%1 %2").arg(type).arg(n);
    return parts.join(QStringLiteral(", "));
}

// Heap census (--heap-stats, leak hunting): every block in use on every heap of the process, by exact size. Writes
// <dir>/heap-<minute>.csv ("size,count") and returns a one-line summary that also counts the private committed memory
// outside the heaps (VirtualQuery), so growth can be placed on a heap or elsewhere.
QString heapCensus(const QString& dir, int minute) {
    std::vector<HANDLE> heaps(256);
    const DWORD n = GetProcessHeaps(static_cast<DWORD>(heaps.size()), heaps.data());
    heaps.resize(std::min<DWORD>(n, static_cast<DWORD>(heaps.size())));
    std::map<std::size_t, std::size_t> bySize;
    std::size_t busyBytes = 0, busyBlocks = 0, committedInHeaps = 0;
    QStringList big;  // blocks of 16 KiB or more whose size is not a power of two: address, size, first bytes
    for (HANDLE h : heaps) {
        if (!HeapLock(h)) continue;
        PROCESS_HEAP_ENTRY e{};
        while (HeapWalk(h, &e)) {
            if ((e.wFlags & PROCESS_HEAP_ENTRY_BUSY) != 0) {
                busyBytes += e.cbData;
                ++busyBlocks;
                ++bySize[e.cbData];
                if (e.cbData >= 16384 && (e.cbData & (e.cbData - 1)) != 0) {
                    const auto* p = static_cast<const unsigned char*>(e.lpData);
                    QString text;
                    for (DWORD i = 0; i < 96; ++i) text += (p[i] >= 0x20 && p[i] < 0x7f) ? QChar(p[i]) : QChar('.');
                    QString hex;
                    for (DWORD i = 0; i < 32; ++i) hex += QStringLiteral("%1").arg(p[i], 2, 16, QChar('0'));
                    big << QStringLiteral("%1 %2 %3 %4").arg(reinterpret_cast<quintptr>(e.lpData), 16, 16, QChar('0'))
                               .arg(e.cbData, 8).arg(hex, text);
                }
            } else if ((e.wFlags & PROCESS_HEAP_REGION) != 0) {
                committedInHeaps += e.Region.dwCommittedSize;
            }
        }
        HeapUnlock(h);
    }
    std::size_t privateCommitted = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    for (const char* p = nullptr; VirtualQuery(p, &mbi, sizeof mbi) == sizeof mbi; p = static_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize) {
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE) privateCommitted += mbi.RegionSize;
        if (mbi.RegionSize == 0) break;
    }
    QFile csv(QDir(dir).filePath(QStringLiteral("heap-%1.csv").arg(minute, 2, 10, QChar('0'))));
    if (csv.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QTextStream out(&csv);
        out << "size,count\n";
        for (const auto& [size, count] : bySize) out << size << ',' << count << '\n';
    }
    QFile bigFile(QDir(dir).filePath(QStringLiteral("heap-%1-big.txt").arg(minute, 2, 10, QChar('0'))));
    if (bigFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QTextStream out(&bigFile);
        for (const QString& line : big) out << line << '\n';
    }
    const double mb = 1024.0 * 1024.0;
    return QStringLiteral("heaps %1, in use %2 MB in %3 blocks, heap regions committed %4 MB, private committed (all) %5 MB")
        .arg(heaps.size()).arg(busyBytes / mb, 0, 'f', 2).arg(busyBlocks).arg(committedInHeaps / mb, 0, 'f', 2)
        .arg(privateCommitted / mb, 0, 'f', 2);
}

// Owner hunt (--heap-owners, leak hunting): for every block of 30 KiB or more whose size is not a power of two, find the
// heap blocks that hold a pointer into its first 64 bytes, and name what they are (the symbol of their first word,
// usually a vtable). Two levels. Writes <dir>/heap-<minute>-owners.txt.
struct Block {
    std::uintptr_t addr;
    std::size_t size;
};

// Reads a block's words under SEH (another thread may free it meanwhile); returns false on an access fault.
struct Hit {
    std::size_t referrer, word, target;
};
bool scanBlock(const Block& b, const std::vector<Block>& targets, std::vector<Hit>& hits, std::size_t referrerIndex) {
    __try {
        const auto* w = reinterpret_cast<const std::uintptr_t*>(b.addr);
        const std::size_t n = std::min<std::size_t>(b.size, 1 << 20) / sizeof(std::uintptr_t);
        for (std::size_t i = 0; i < n; ++i) {
            const std::uintptr_t v = w[i];
            for (std::size_t t = 0; t < targets.size(); ++t) {
                if (v >= targets[t].addr && v < targets[t].addr + 64 && targets[t].addr != b.addr) {
                    if (hits.size() < hits.capacity()) hits.push_back(Hit{referrerIndex, i, t});
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool readWord(std::uintptr_t addr, std::uintptr_t& out) {
    __try {
        out = *reinterpret_cast<const std::uintptr_t*>(addr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

QString symbolOf(std::uintptr_t value) {
    static bool init = false;
    if (!init) {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_PUBLICS_ONLY * 0);
        init = SymInitializeW(GetCurrentProcess(), nullptr, TRUE) != FALSE;
    }
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(value), &module)) {
        return QString();
    }
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(module, path, MAX_PATH);
    QString text = QFileInfo(QString::fromWCharArray(path)).fileName() +
                   QStringLiteral("+0x%1").arg(value - reinterpret_cast<std::uintptr_t>(module), 0, 16);
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512] = {};
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(buffer);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 511;
    DWORD64 displacement = 0;
    if (SymFromAddr(GetCurrentProcess(), value, &displacement, sym)) {
        text += QStringLiteral(" %1+0x%2").arg(QString::fromLatin1(sym->Name)).arg(displacement, 0, 16);
    }
    return text;
}

void heapOwners(const QString& dir, int minute) {
    std::vector<Block> blocks;
    blocks.reserve(400000);
    std::vector<HANDLE> heaps(256);
    heaps.resize(GetProcessHeaps(static_cast<DWORD>(heaps.size()), heaps.data()));
    for (HANDLE h : heaps) {
        if (!HeapLock(h)) continue;
        PROCESS_HEAP_ENTRY e{};
        while (HeapWalk(h, &e) && blocks.size() < blocks.capacity()) {
            if ((e.wFlags & PROCESS_HEAP_ENTRY_BUSY) != 0) blocks.push_back({reinterpret_cast<std::uintptr_t>(e.lpData), e.cbData});
        }
        HeapUnlock(h);
    }
    std::vector<Block> targets;
    for (const Block& b : blocks) {
        if (b.size >= 30000 && (b.size & (b.size - 1)) != 0) targets.push_back(b);
    }
    QStringList lines;
    const auto describe = [&](std::uintptr_t addr, std::size_t size) {
        std::uintptr_t w0 = 0;
        QString s = QStringLiteral("%1 (%2 bytes)").arg(addr, 16, 16, QChar('0')).arg(size);
        if (readWord(addr, w0)) {
            const QString sym = symbolOf(w0);
            if (!sym.isEmpty()) s += QStringLiteral(" word0 -> ") + sym;
        }
        return s;
    };
    for (int level = 0; level < 2 && !targets.empty(); ++level) {
        std::vector<Hit> hits;
        hits.reserve(4096);
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            if (blocks[i].size > 64 * 1024 * 1024) continue;
            scanBlock(blocks[i], targets, hits, i);
        }
        std::vector<Block> next;
        for (const Hit& hit : hits) {
            const Block& ref = blocks[hit.referrer];
            const std::size_t word = hit.word;
            const std::size_t t = hit.target;
            lines << QStringLiteral("L%1 target %2 <- %3 at word %4").arg(level).arg(describe(targets[t].addr, targets[t].size))
                         .arg(describe(ref.addr, ref.size)).arg(word);
            // Also name every word of the referrer that points into a module (vtables, functions).
            for (std::size_t k = 0; k < std::min<std::size_t>(ref.size / 8, 16); ++k) {
                std::uintptr_t v = 0;
                if (readWord(ref.addr + k * 8, v)) {
                    const QString sym = symbolOf(v);
                    if (!sym.isEmpty()) lines << QStringLiteral("      word %1 -> %2").arg(k).arg(sym);
                }
            }
            if (ref.size < 30000) next.push_back(ref);
        }
        targets = std::move(next);
    }
    QFile f(QDir(dir).filePath(QStringLiteral("heap-%1-owners.txt").arg(minute, 2, 10, QChar('0'))));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QTextStream out(&f);
        for (const QString& l : lines) out << l << '\n';
    }
}

#ifdef _DEBUG
// Allocation stacks (--alloc-stacks, Debug builds, leak hunting): the debug CRT (shared by Qt's debug DLLs) reports
// every allocation; those of 30 KiB or more whose size is not a power of two keep their call stack in a ring. Nothing
// in the hook allocates.
struct AllocRecord {
    std::size_t size;
    USHORT frames;
    void* stack[28];
};
AllocRecord g_allocs[512];
std::atomic<unsigned> g_allocNext{0};

int allocHook(int type, void*, std::size_t size, int, long, const unsigned char*, int) {
    if ((type == _HOOK_ALLOC || type == _HOOK_REALLOC) && size >= 30000 && (size & (size - 1)) != 0) {
        AllocRecord& r = g_allocs[g_allocNext.fetch_add(1) % 512];
        r.size = size;
        r.frames = CaptureStackBackTrace(1, 28, r.stack, nullptr);
    }
    return TRUE;
}

void dumpAllocStacks(const QString& dir, int minute) {
    std::map<QString, std::pair<int, std::size_t>> byStack;  // stack text -> (count, largest size)
    const unsigned n = std::min<unsigned>(g_allocNext.load(), 512);
    for (unsigned i = 0; i < n; ++i) {
        const AllocRecord r = g_allocs[i];
        QStringList frames;
        for (USHORT f = 0; f < r.frames; ++f) frames << symbolOf(reinterpret_cast<std::uintptr_t>(r.stack[f]));
        auto& entry = byStack[frames.join(QStringLiteral("\n    "))];
        ++entry.first;
        entry.second = std::max(entry.second, r.size);
    }
    QFile f(QDir(dir).filePath(QStringLiteral("allocs-%1.txt").arg(minute, 2, 10, QChar('0'))));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QTextStream out(&f);
        out << "allocations recorded so far: " << g_allocNext.load() << "\n";
        for (const auto& [stack, e] : byStack) out << e.first << " x, largest " << e.second << " bytes:\n    " << stack << "\n\n";
    }
}
#endif

// Least-squares slope (per minute) of (x, y).
double slope(const std::vector<double>& x, const std::vector<double>& y) {
    const double n = static_cast<double>(x.size());
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        sx += x[i];
        sy += y[i];
        sxx += x[i] * x[i];
        sxy += x[i] * y[i];
    }
    const double d = n * sxx - sx * sx;
    return d == 0 ? 0 : (n * sxy - sx * sy) / d;
}

}  // namespace

int main(int argc, char** argv) {
    QTemporaryDir home;
    qputenv("SECURETERMINAL_HOME", home.path().toLocal8Bit());
    QApplication app(argc, argv);
    const QStringList args = app.arguments();
    const auto value = [&args](const QString& name, const QString& fallback) {
        const int i = args.indexOf(name);
        return i >= 0 && i + 1 < args.size() ? args[i + 1] : fallback;
    };
    const int minutes = value(QStringLiteral("--minutes"), QStringLiteral("60")).toInt();
    const soak::Window window0 = soak::defaultWindow(minutes, value(QStringLiteral("--scrollback"), QStringLiteral("100000")).toInt(),
                                                     std::max(1, value(QStringLiteral("--lines-per-second"), QStringLiteral("1")).toInt()));
    const bool givenWarmup = args.contains(QStringLiteral("--warmup"));
    const int warmup = givenWarmup ? value(QStringLiteral("--warmup"), QString()).toInt() : window0.from;
    const QString out = value(QStringLiteral("--out"), QStringLiteral("soak"));
#ifdef _DEBUG
    if (args.contains(QStringLiteral("--alloc-stacks"))) _CrtSetAllocHook(allocHook);
#endif
    QDir().mkpath(out);
    QFile eventsFile(QDir(out).filePath(QStringLiteral("events.txt")));
    eventsFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
    QTextStream events(&eventsFile);
    QElapsedTimer clock;
    clock.start();
    const auto note = [&](const QString& text) {
        events << QString::number(clock.elapsed() / 1000.0, 'f', 1) << " s  " << text << "\n";
        events.flush();
    };

    // ---- the Linux test container: SSH (key) and Telnet (password)
    QString why;
    if (!sshtest::DockerSshd::available(&why)) {
        std::fprintf(stderr, "Docker is not available: %s\n", qPrintable(why));
        return 2;
    }
    QTemporaryDir keys;
    const auto key = sshtest::generateKey(keys.path(), QStringLiteral("soak_ed25519"), QStringLiteral("ed25519"));
    if (!key) return 2;
    const QString telnetPassword = QStringLiteral("Soak-%1-pw").arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));
    sshtest::DockerSshd server;
    server.setTelnet(telnetPassword);
    if (!server.start(*key) || server.telnetPort() == 0) {
        std::fprintf(stderr, "the test container did not start\n");
        return 2;
    }
    note(QStringLiteral("container up: ssh %1, telnet %2").arg(server.port()).arg(server.telnetPort()));

    // ---- sessions
    auto store = std::make_shared<st::security::InMemoryCredentialStore>();
    auto opened = SessionManager::open(std::filesystem::path(home.filePath(QStringLiteral("sessions.db")).toStdWString()), store);
    if (!opened.ok()) return 2;
    auto manager = std::move(opened).value();
    SavedSession ssh;
    ssh.name = "soak ssh";
    ssh.protocol = Protocol::Ssh;
    ssh.ssh.host = "127.0.0.1";
    ssh.ssh.port = server.port();
    ssh.ssh.username = "tester";
    ssh.ssh.auth = SshAuthMethod::PublicKey;
    ssh.ssh.privateKeyPath = key->privatePath.toStdString();
    ssh.ssh.hostKeyPolicy = KnownHostPolicy::AcceptNew;
    // Phase 13: --lines-per-second N (default 1, as in Phase 12): every pane prints N lines a second, so the default
    // 100,000-line history fills within the run (N = 50: about 34 minutes) and the plateau is observed.
    const int perSecond = std::max(1, value(QStringLiteral("--lines-per-second"), QStringLiteral("1")).toInt());
    const auto shellLoop = [perSecond](const char* label) {
        return perSecond == 1 ? QStringLiteral("while true; do date '+%1 %T'; sleep 1; done").arg(QLatin1String(label))
                              : QStringLiteral("while true; do t=$(date +%T); for i in $(seq %2); do echo \"%1 $t $i\"; done; sleep 1; done")
                                    .arg(QLatin1String(label)).arg(perSecond);
    };
    ssh.ssh.startupCommand = shellLoop("ssh").toStdString();
    const auto sshSaved = manager->createSession(ssh).value();
    SavedSession sftp = ssh;
    sftp.name = "soak sftp";
    sftp.ssh.startupCommand.clear();
    sftp.ssh.sftpStartPath = "/tmp";
    const auto sftpSaved = manager->createSession(sftp).value();
    SavedSession telnet;
    telnet.name = "soak telnet";
    telnet.protocol = Protocol::Telnet;
    telnet.telnet.host = "127.0.0.1";
    telnet.telnet.port = server.telnetPort();
    LogonAction user{"login:", false, 30000, LogonSendKind::Text, "tester", true};
    LogonAction pass{"Password:", false, 30000, LogonSendKind::SavedSecret, "", true};
    LogonAction loop{"$ ", false, 30000, LogonSendKind::Text, shellLoop("telnet").toStdString(), true};
    telnet.telnet.logonActions = {user, pass, loop};
    auto telnetSaved = manager->createSession(telnet).value();
    (void)manager->setSecret(telnetSaved.id, st::security::SecureString(telnetPassword.toStdString()));
    Macro macro;
    macro.name = "soak macro";
    MacroStep send;
    send.kind = MacroStepKind::SendText;
    send.text = "echo SOAK-MARK";
    send.appendEnter = true;
    MacroStep wait;
    wait.kind = MacroStepKind::WaitFor;
    wait.text = "SOAK-MARK";
    wait.timeoutMs = 10000;
    macro.steps = {send, wait};

    // --scrollback N: every profile keeps at most N lines of history, so history stops growing after N seconds of output
    // per pane (separates history from leaks; default: the profiles' own 100,000 lines).
    if (args.contains(QStringLiteral("--scrollback"))) {
        const int lines = value(QStringLiteral("--scrollback"), QStringLiteral("100000")).toInt();
        if (auto profiles = manager->listProfiles(); profiles.ok()) {
            for (auto p : profiles.value()) {
                p.scrollbackLines = lines;
                (void)manager->updateProfile(p);
            }
        }
        note(QStringLiteral("scrollback limited to %1 lines").arg(lines));
    }
    st::app::Settings settings(home.filePath(QStringLiteral("settings.ini")));
    st::ui::MainWindow window(settings);
    window.setDataDirectory(home.filePath(QStringLiteral("data")));
    window.setSessionManager(manager.get());
    window.controller().setCleartextSecretConfirmation([](const QString&, const QString&) { return true; });  // test container
    window.resize(1600, 1000);
    window.show();
    auto& c = window.controller();

    // ---- 12 panes in 3 tabs of 4 (2x2)
    std::vector<PaneId> local, sshPanes, telnetPanes;
    const auto openGroup = [&](const std::function<std::optional<PaneId>(st::ui::Placement)>& open, std::vector<PaneId>& into) {
        for (int i = 0; i < 4; ++i) {
            if (auto p = open(i == 0 ? st::ui::Placement::NewTab : st::ui::Placement::NewPane)) into.push_back(*p);
            QTest::qWait(300);
        }
    };
    openGroup([&](st::ui::Placement pl) { return c.openLocal(QStringLiteral("cmd"), pl); }, local);
    openGroup([&](st::ui::Placement pl) { return c.openSaved(QString::fromStdString(sshSaved.id), pl); }, sshPanes);
    openGroup([&](st::ui::Placement pl) { return c.openSaved(QString::fromStdString(telnetSaved.id), pl); }, telnetPanes);
    QTest::qWait(8000);
    // Local panes 0-2 print the time every second (cmd's own loop, typed like a user would); pane 3 runs the macro.
    for (int i = 0; i < 3 && i < static_cast<int>(local.size()); ++i) {
        if (auto* t = c.terminal(local[static_cast<size_t>(i)]); t != nullptr && t->session() != nullptr) {
            t->session()->sendText(perSecond == 1
                                       ? QStringLiteral("for /l %i in (0,0,1) do @(echo local %time% & ping -n 2 127.0.0.1 >nul)\r")
                                       : QStringLiteral("for /l %i in (0,0,1) do @((for /l %j in (1,1,%1) do @echo local %time% %j) & ping -n 2 127.0.0.1 >nul)\r")
                                             .arg(perSecond));
        }
    }
    note(QStringLiteral("panes: %1 local, %2 ssh, %3 telnet").arg(local.size()).arg(sshPanes.size()).arg(telnetPanes.size()));

    // ---- SFTP browser
    const QString sftpLocal = home.filePath(QStringLiteral("sftp"));
    QDir().mkpath(sftpLocal + QStringLiteral("/down"));
    {
        QFile f(sftpLocal + QStringLiteral("/soak.bin"));
        if (f.open(QIODevice::WriteOnly)) {
            QByteArray block(1024 * 1024, '\0');
            for (int i = 0; i < block.size(); ++i) block[i] = static_cast<char>(i * 31);
            for (int i = 0; i < 8; ++i) f.write(block);
        }
    }
    const auto browserId = window.sftp().openForSaved(QString::fromStdString(sftpSaved.id));
    st::ui::SftpBrowser* browser = browserId ? window.sftp().browser(*browserId) : nullptr;
    if (browser != nullptr) {
        browser->dialogs().resolveConflicts = [](const QStringList&, bool) { return std::optional(st::sftp::ConflictPolicy::Overwrite); };
        browser->dialogs().report = [&note](const QString& t, const QString& text) { note(QStringLiteral("SFTP report: %1: %2").arg(t, text)); };
    }

    int uploads = 0, downloads = 0, macros = 0, reconnects = 0, splits = 0, tabs = 0, problems = 0;
    int moves = 0, clones = 0, locks = 0, snapshots = 0;  // Phase 15
    bool uploadNext = true;
    std::optional<PaneId> splitPane;
    std::optional<st::workspace::TabId> extraTab;
    std::vector<Sample> samples;
    int rotate = 0;
    soak::PlannedGaps gaps;
    QElapsedTimer gapClock;
    gapClock.start();
    const auto countPanes = [&](Sample& s) {
        s.panes = s.running = s.gap = 0;
        for (const auto& group : {local, sshPanes, telnetPanes}) {
            for (PaneId p : group) {
                ++s.panes;
                const auto* pane = c.workspace().pane(p);
                const bool running = pane != nullptr && (pane->status == st::workspace::PaneStatus::Running ||
                                                         pane->status == st::workspace::PaneStatus::Connecting);
                if (gaps.inGap(p, running, gapClock.elapsed())) ++s.gap;
                else if (running) ++s.running;
            }
        }
    };

    QTimer sftpTimer, macroTimer, reconnectTimer, splitTimer, tabTimer, sampleTimer;
    // Splits and extra tabs are closed again after 20 s (half the interval in --focus runs).
    const int closeDelay = args.contains(QStringLiteral("--focus")) ? value(QStringLiteral("--focus-interval"), QStringLiteral("10000")).toInt() / 2 : 20000;
    QObject::connect(&sftpTimer, &QTimer::timeout, [&] {
        if (browser == nullptr || !browser->isReady()) {
            ++problems;
            note(QStringLiteral("SFTP browser not ready"));
            return;
        }
        if (uploadNext) {
            browser->uploadFiles({sftpLocal + QStringLiteral("/soak.bin")});
            ++uploads;
        } else {
            const int row = browser->directoryModel()->rowOf("soak.bin");
            if (row >= 0) {
                browser->directoryView()->selectionModel()->select(browser->directoryModel()->index(row, 0),
                                                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                QDir(sftpLocal + QStringLiteral("/down")).remove(QStringLiteral("soak.bin"));
                browser->downloadSelected(sftpLocal + QStringLiteral("/down"));
                ++downloads;
            }
        }
        uploadNext = !uploadNext;
        browser->clearFinishedTransfers();
    });
    QObject::connect(&macroTimer, &QTimer::timeout, [&] {
        if (local.size() < 4) return;
        QStringList refused;
        if (c.runMacro(macro, {local[3]}, &refused) == 1) ++macros;
        else note(QStringLiteral("macro refused: %1").arg(refused.join(QStringLiteral("; "))));
    });
    QObject::connect(&reconnectTimer, &QTimer::timeout, [&] {
        // End one SSH pane (Ctrl+C ends its command) and one Telnet pane (Ctrl+C, exit), then reconnect both.
        const PaneId s = sshPanes[static_cast<size_t>(rotate % sshPanes.size())];
        const PaneId t = telnetPanes[static_cast<size_t>(rotate % telnetPanes.size())];
        ++rotate;
        const QString only = value(QStringLiteral("--focus"), QString());  // reconnect-ssh / reconnect-telnet: one kind only
        const bool doSsh = only != QLatin1String("reconnect-telnet");
        const bool doTelnet = only != QLatin1String("reconnect-ssh");
        if (doSsh) gaps.begin(s, gapClock.elapsed());
        if (doTelnet) gaps.begin(t, gapClock.elapsed());
        if (auto* a = c.terminal(s); doSsh && a != nullptr && a->session() != nullptr) a->session()->sendBytes(QByteArray("\x03"));
        if (auto* a = c.terminal(t); doTelnet && a != nullptr && a->session() != nullptr) a->session()->sendBytes(QByteArray("\x03" "exit\r"));
        QTimer::singleShot(static_cast<int>(soak::PlannedGaps::kPauseMs), [&, s, t, doSsh, doTelnet] {
            std::vector<PaneId> which;
            if (doSsh) which.push_back(s);
            if (doTelnet) which.push_back(t);
            for (PaneId p : which) {
                // A locked pane refuses it; everything is locked only for a moment.
                (void)QTest::qWaitFor([&] { return !c.isLocked(p); }, 5000);
                if (c.canReconnect(p) && c.reconnect(p)) ++reconnects;
                else note(QStringLiteral("pane %1 could not be reconnected").arg(p));
            }
        });
    });
    QObject::connect(&splitTimer, &QTimer::timeout, [&] {
        if (splitPane) return;
        c.focusPane(local[0]);
        splitPane = c.splitActivePane(st::workspace::SplitDirection::Vertical);
        if (splitPane) ++splits;
        QTimer::singleShot(closeDelay, [&] {
            if (splitPane) c.closePane(*splitPane);
            splitPane.reset();
        });
    });
    QObject::connect(&tabTimer, &QTimer::timeout, [&] {
        if (auto p = c.openLocal(QStringLiteral("cmd"), st::ui::Placement::NewTab)) {
            ++tabs;
            const auto* pane = c.workspace().pane(*p);
            extraTab = pane != nullptr ? std::optional(pane->tab) : std::nullopt;
            QTimer::singleShot(closeDelay, [&] {
                if (extraTab) c.closeTab(*extraTab);
                extraTab.reset();
            });
        }
    });
    // ---- Phase 15: a second window, moving, cloning, locking, snapshots
    QTimer moveTimer, cloneTimer, lockTimer, snapshotTimer;
    const auto home1 = window.windowId();
    const auto home2 = window.app().newWindow()->windowId();
    (void)c.openLoopback();  // the second window is never empty, so it stays when the tab leaves again
    c.setActiveWindow(home1);
    QObject::connect(&moveTimer, &QTimer::timeout, [&] {
        const auto* pane = c.workspace().pane(sshPanes[0]);
        if (pane == nullptr || c.isLocked(sshPanes[0])) return;
        const auto to = c.workspace().windowOfPane(sshPanes[0]) == home1 ? home2 : home1;
        if (c.moveTabToWindow(pane->tab, to)) ++moves;
        else note(QStringLiteral("the tab could not be moved"));
        c.setActiveWindow(home1);
    });
    QObject::connect(&cloneTimer, &QTimer::timeout, [&] {
        c.setActiveWindow(home1);
        const auto copy = c.clone(sshPanes[1], st::ui::WorkspaceController::CloneTo::NewTab);
        if (!copy) {
            note(QStringLiteral("the pane could not be cloned"));
            return;
        }
        ++clones;
        QTimer::singleShot(closeDelay, [&c, p = *copy] { c.closePane(p); });
    });
    int lockRound = 0;
    QObject::connect(&lockTimer, &QTimer::timeout, [&] {
        const auto password = [] { return st::security::SecureString("soak-lock"); };
        if (++lockRound % 3 == 0) {
            c.locks().lockAll(password(), true, [&](const QString& problem) {
                if (!problem.isEmpty()) return;
                c.locks().unlock(st::ui::LockScope::All, 0, password(), [&](const QString& why2) {
                    if (why2.isEmpty()) ++locks;
                    else note(QStringLiteral("unlocking everything failed: %1").arg(why2));
                });
            });
            return;
        }
        c.locks().lockPanes({local[1], local[2]}, password(), true, {});
        QTimer::singleShot(10000, [&] {
            c.locks().unlock(st::ui::LockScope::Pane, local[1], password(), [&](const QString&) {
                c.locks().unlock(st::ui::LockScope::Pane, local[2], password(), [&](const QString& why2) {
                    if (why2.isEmpty()) ++locks;
                    else note(QStringLiteral("unlocking a pane failed: %1").arg(why2));
                });
            });
        });
    });
    QObject::connect(&snapshotTimer, &QTimer::timeout, [&] {
        if (c.hasLocks()) return;
        // A window with a local shell split in two.
        auto snapshot = st::workspace::workspaceFromJson(
            R"({"version":2,"activeWindow":0,"windows":[{"activeTab":0,"tabs":[{"activeLeaf":0,"layout":{"type":"split","direction":"vertical","ratio":0.5,)"
            R"("first":{"type":"local","shell":"cmd","title":"a"},"second":{"type":"local","shell":"cmd","title":"b"}}}]}]})");
        if (!snapshot) {
            ++problems;
            note(QStringLiteral("the soak's own snapshot is not valid"));
            return;
        }
        std::set<st::workspace::WindowId> before;
        for (const auto& w : c.workspace().windows()) before.insert(w.id);
        c.setActiveWindow(home1);
        if (c.openSnapshot(std::move(*snapshot)).windows == 1) ++snapshots;
        std::vector<st::workspace::WindowId> opened2;
        for (const auto& w : c.workspace().windows()) {
            if (before.count(w.id) == 0) opened2.push_back(w.id);
        }
        c.setActiveWindow(home1);
        QTimer::singleShot(closeDelay, [&c, opened2, home1] {
            for (const auto w : opened2) c.closeWindow(w);
            c.setActiveWindow(home1);
        });
    });
    QObject::connect(&sampleTimer, &QTimer::timeout, [&] {
        Sample s = sampleNow(static_cast<int>(samples.size()));  // samples[0] is minute 0
        for (const auto& group : {local, sshPanes, telnetPanes}) {
            for (PaneId p : group) {
                if (auto* t = c.terminal(p); t != nullptr && t->session() != nullptr) s.history += t->session()->terminal().scrollback().size();
            }
        }
        countPanes(s);
        s.activity = QStringLiteral("up %1, down %2, macros %3, reconnects %4, splits %5, tabs %6").arg(uploads).arg(downloads).arg(macros)
                         .arg(reconnects).arg(splits).arg(tabs) +
                     QStringLiteral(", moves %1, clones %2, locks %3, snapshots %4").arg(moves).arg(clones).arg(locks).arg(snapshots);
        samples.push_back(s);
        if (args.contains(QStringLiteral("--handle-types"))) note(QStringLiteral("minute %1 handles: %2").arg(s.minute).arg(handleTypes()));
        if (args.contains(QStringLiteral("--heap-owners"))) heapOwners(out, s.minute);
#ifdef _DEBUG
        if (args.contains(QStringLiteral("--alloc-stacks"))) dumpAllocStacks(out, s.minute);
#endif
        if (args.contains(QStringLiteral("--heap-stats"))) {
            std::size_t lines = 0, bytes = 0;
            for (const auto& group : {local, sshPanes, telnetPanes}) {
                for (PaneId p : group) {
                    if (auto* t = c.terminal(p); t != nullptr && t->session() != nullptr) {
                        lines += t->session()->terminal().scrollback().size();
                        bytes += t->session()->terminal().scrollback().memoryBytes();
                    }
                }
            }
            note(QStringLiteral("minute %1 heap: %2; history %3 lines, %4 MB").arg(s.minute).arg(heapCensus(out, s.minute)).arg(lines)
                     .arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 2));
        }
        std::printf("minute %2d: private %.1f MB, handles %lu, GDI %lu, USER %lu, panes running %d/%d (%d in a planned reconnect), %s\n", s.minute, s.privateMb,
                    static_cast<unsigned long>(s.handles), static_cast<unsigned long>(s.gdi), static_cast<unsigned long>(s.user), s.running,
                    s.panes, s.gap, qPrintable(s.activity));
        std::fflush(stdout);
    });
    // --focus <sftp|macro|reconnect|split|tab|move|clone|lock|snapshot|none>: only that activity, every --focus-interval ms (leak hunting; the
    // panes still print every second). Default: everything at the soak's own intervals.
    const QString focus = value(QStringLiteral("--focus"), QString());
    const int focusInterval = value(QStringLiteral("--focus-interval"), QStringLiteral("10000")).toInt();
    const auto startIf = [&](QTimer& t, const char* name, int normal) {
        if (focus.isEmpty()) t.start(normal);
        else if (focus == QLatin1String(name)) t.start(focusInterval);
    };
    startIf(sftpTimer, "sftp", 30000);
    startIf(macroTimer, "macro", 20000);
    startIf(reconnectTimer, "reconnect", 120000);
    if (focus == QLatin1String("reconnect-ssh") || focus == QLatin1String("reconnect-telnet")) reconnectTimer.start(focusInterval);
    startIf(splitTimer, "split", 180000);
    startIf(tabTimer, "tab", 60000);
    startIf(moveTimer, "move", 30000);
    startIf(cloneTimer, "clone", 60000);
    startIf(lockTimer, "lock", 45000);
    startIf(snapshotTimer, "snapshot", 120000);
    sampleTimer.start(value(QStringLiteral("--sample-interval"), QStringLiteral("60000")).toInt());
    samples.push_back(sampleNow(0));
    QTimer::singleShot(minutes * 60000 + 2000, &app, &QApplication::quit);
    QApplication::exec();
    for (QTimer* t : {&sftpTimer, &macroTimer, &reconnectTimer, &splitTimer, &tabTimer, &moveTimer, &cloneTimer, &lockTimer, &snapshotTimer, &sampleTimer}) t->stop();

    // ---- verdicts
    QFile csv(QDir(out).filePath(QStringLiteral("soak.csv")));
    csv.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
    QTextStream cs(&csv);
    cs << "minute,private_mb,handles,gdi,user,panes_running,planned_reconnect,history_lines,activity\n";
    for (const auto& s : samples) {
        cs << s.minute << "," << QString::number(s.privateMb, 'f', 2) << "," << s.handles << "," << s.gdi << "," << s.user << "," << s.running << "," << s.gap << ","
           << s.history << ",\""
           << s.activity << "\"\n";
    }
    QFile md(QDir(out).filePath(QStringLiteral("soak.md")));
    md.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
    QTextStream ms(&md);
    ms << "| minute | private MB | handles | GDI | USER | panes running | planned reconnect | history lines |\n| --- | --- | --- | --- | --- | --- | --- | --- |\n";
    for (const auto& s : samples) {
        ms << "| " << s.minute << " | " << QString::number(s.privateMb, 'f', 1) << " | " << s.handles << " | " << s.gdi << " | " << s.user << " | "
           << s.running << "/" << s.panes << " | " << s.gap << " | " << s.history << " |\n";
    }
    ms << "\nJudged window: minute " << warmup << " to the end ("
       << (givenWarmup ? "given on the command line" : window0.historiesFull ? "default: the histories are full before it starts"
                                                                             : "default: this run is too short for the histories to fill up, so their growth is judged too")
       << ").\n";
    std::vector<double> x, mb, h, g, u;
    for (const auto& s : samples) {
        if (s.minute < warmup) continue;
        x.push_back(s.minute);
        mb.push_back(s.privateMb);
        h.push_back(s.handles);
        g.push_back(s.gdi);
        u.push_back(s.user);
    }
    const auto windowMax = [&](const std::vector<double>& y, int from, int to) {
        double m = 0;
        for (size_t i = 0; i < x.size(); ++i) {
            if (x[i] >= from && x[i] <= to) m = std::max(m, y[i]);
        }
        return m;
    };
    const int last = samples.empty() ? 0 : samples.back().minute;
    bool allMet = true;
    const auto verdict = [&](const char* name, const std::vector<double>& y, double slopeLimitPerHour, double growthLimit, const char* unit) {
        const double perHour = slope(x, y) * 60.0;
        const double growth = windowMax(y, std::max(warmup, last - 10), last) - windowMax(y, warmup, warmup + 10);
        const bool met = perHour <= slopeLimitPerHour && growth <= growthLimit;
        allMet = allMet && met;
        ms << "\n" << name << ": slope " << QString::number(perHour, 'f', 2) << " " << unit << "/hour (limit " << slopeLimitPerHour << "), last 10 min max - first 10 min max "
           << QString::number(growth, 'f', 2) << " " << unit << " (limit " << growthLimit << "): " << (met ? "met" : "**missed**") << "\n";
    };
    verdict("S1 private bytes", mb, 4.0, 8.0, "MB");
    verdict("S2 kernel handles", h, 30.0, 30.0, "handles");
    verdict("S3 GDI objects", g, 10.0, 10.0, "objects");
    verdict("S4 USER objects", u, 10.0, 10.0, "objects");
    const Sample& end = samples.back();
    // A pane in the gap this program made itself is not down (Phase 15); one that did not come back in time is.
    const bool s5 = end.running + end.gap == end.panes && uploads > 0 && downloads > 0 && macros > 0 && reconnects > 0 && splits > 0 && tabs > 0 &&
                    moves > 0 && clones > 0 && locks > 0 && snapshots > 0;
    allMet = allMet && s5;
    ms << "\nS5 panes running at the end " << end.running << "/" << end.panes << " (" << end.gap << " more in a planned reconnect); " << end.activity << "; loop problems " << problems << ": "
       << (s5 ? "met" : "**missed**") << "\n";
    ms.flush();
    std::printf("%s\n", allMet ? "all targets met" : "a target was missed (see soak.md)");
    note(QStringLiteral("done"));
    return allMet ? 0 : 1;
}

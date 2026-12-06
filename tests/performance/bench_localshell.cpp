// End-to-end local shell benchmark: cmd.exe -> ConPTY -> LocalShellTransport -> TerminalSession.
// Generates a file, `type`s it in a real cmd.exe and measures time to the completion marker,
// peak memory, process CPU and event-loop lag (a 5 ms timer's worst gap).
//   bench_localshell [--quick]
#include <windows.h>

#include <psapi.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <QFileInfo>
#include <QTimer>
#include <cstdio>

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
    return out;
}

bool screenHas(const Terminal& t, const std::string& needle) {
    for (int r = 0; r < t.rows(); ++r) {
        if (rowText(t, r).find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

double cpuSeconds() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    auto v = [](FILETIME f) { return (static_cast<unsigned long long>(f.dwHighDateTime) << 32 | f.dwLowDateTime) / 1e7; };
    return v(k) + v(u);
}

double cyclesG() {
    ULONG64 cycles = 0;
    QueryProcessCycleTime(GetCurrentProcess(), &cycles);
    return static_cast<double>(cycles) / 1e9;
}

double peakMiB() {
    PROCESS_MEMORY_COUNTERS pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc);
    return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
}

struct Workload {
    const char* name;
    bool unicode;
    std::function<QByteArray(int)> line;
};

bool run(const Workload& w, int lines, const QString& dir) {
    const QString path = dir + "/" + w.name + ".txt";
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) {
            return false;
        }
        for (int i = 1; i <= lines; ++i) {
            f.write(w.line(i));
            f.write("\r\n");
        }
    }

    LocalShellConfig config;
    for (const auto& s : discoverShells(systemDiscoveryEnvironment())) {
        if (s.type == ShellType::Cmd) {
            config.shell = s;
        }
    }
    config.columns = 120;
    config.rows = 40;
    TerminalSession session(TerminalConfig{120, 40, 100000});
    LocalShellTransport transport(config);
    session.attachTransport(&transport);
    transport.open();

    auto pump = [&](auto&& done, int timeoutMs) {
        QElapsedTimer t;
        t.start();
        while (!done() && t.elapsed() < timeoutMs) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(2);
        }
        return done();
    };
    if (!pump([&] { return screenHas(session.terminal(), ">"); }, 60000)) {
        std::printf("%-10s shell did not start\n", w.name);
        return false;
    }
    session.sendText(w.unicode ? "chcp 65001 >nul\r" : "\r");
    pump([] { return false; }, 300);

    qint64 maxGapMs = 0;
    QElapsedTimer gap;
    gap.start();
    QTimer lag;
    lag.setInterval(5);
    QObject::connect(&lag, &QTimer::timeout, [&] {
        maxGapMs = std::max<qint64>(maxGapMs, gap.elapsed());
        gap.restart();
    });
    lag.start();

    const double cpu0 = cpuSeconds();
    const double cyc0 = cyclesG();
    QElapsedTimer wall;
    wall.start();
    session.sendText(QString("type \"%1\" & echo BENCH^DONE\r").arg(QDir::toNativeSeparators(path)));
    const bool ok = pump([&] { return screenHas(session.terminal(), "BENCHDONE"); }, 600000);
    const double secs = wall.elapsed() / 1000.0;
    lag.stop();

    const double bytes = static_cast<double>(QFileInfo(path).size());
    std::printf("%-10s %8d lines %7.1f MiB  %8.2f s  %7.1f MB/s  cpu %6.2f s (%6.2f Gcyc)  peak %6.1f MiB  max loop gap %4lld ms%s\n",
                w.name, lines, bytes / 1048576.0, secs, bytes / 1e6 / secs, cpuSeconds() - cpu0, cyclesG() - cyc0, peakMiB(),
                static_cast<long long>(maxGapMs), ok ? "" : "  TIMED OUT");
    std::fflush(stdout);
    transport.kill();
    transport.waitForStopped(5000);
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    qRegisterMetaType<st::terminal::TransportState>();
    const bool quick = app.arguments().contains("--quick");
    QTemporaryDir dir;

    const std::vector<Workload> workloads = {
        {"plain", false, [](int i) { return QByteArray("Line ") + QByteArray::number(i); }},
        {"ansi", false,
         [](int i) {
             return "\x1b[3" + QByteArray::number(1 + i % 7) + "m\x1b[1mLine " + QByteArray::number(i) + "\x1b[0m \x1b[38;2;" +
                    QByteArray::number(i % 256) + ";128;64mtruecolor\x1b[0m";
         }},
        {"unicode", true,
         [](int i) {
             return QString("Line %1 \u0645\u0631\u062d\u0628\u0627 \u4e2d\u6587\u6d4b\u8bd5 \u65e5\u672c\u8a9e \ud55c\uad6d\uc5b4 \U0001F600")
                 .arg(i)
                 .toUtf8();
         }},
    };
    const std::vector<int> sizes = quick ? std::vector<int>{20000} : std::vector<int>{100000, 1000000};
    bool allOk = true;
    for (int n : sizes) {
        for (const auto& w : workloads) {
            allOk = run(w, n, dir.path()) && allOk;
        }
    }
    return allOk ? 0 : 1;
}

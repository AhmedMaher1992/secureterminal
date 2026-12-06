// Workspace benchmark: tab/pane creation, switching, splitting, closing, idle CPU and memory with N terminals.
// Default uses loopback terminals (no process); --shells uses real local shells through ConPTY (slow to start).
// Usage: bench_workspace [--shells] [--counts=1,10,25,50] [--out file]
#include <windows.h>
#include <psapi.h>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTextStream>

#include "ui/ActiveTerminal.h"
#include "ui/MainWindow.h"
#include "app/Settings.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"
#include "terminal/TerminalSession.h"

using namespace st::ui;
using namespace st::workspace;

namespace {

double ms(const QElapsedTimer& t) { return static_cast<double>(t.nsecsElapsed()) / 1.0e6; }

double workingSetMiB() {
    PROCESS_MEMORY_COUNTERS_EX c{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c);
    return static_cast<double>(c.WorkingSetSize) / (1024.0 * 1024.0);
}

double privateMiB() {
    PROCESS_MEMORY_COUNTERS_EX c{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c);
    return static_cast<double>(c.PrivateUsage) / (1024.0 * 1024.0);
}

double cpuSeconds() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    const auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1.0e7; };
    return v(k) + v(u);
}

void spin(int msec) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < msec) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        Sleep(2);
    }
}

}  // namespace

int main(int argc, char** argv) {
    qputenv("SECURETERMINAL_HOME", qgetenv("TEMP") + "/st_bench_ws");
    QApplication app(argc, argv);
    bool shells = false;
    QString outPath;
    QList<int> counts = {1, 10, 25, 50};
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == "--shells") shells = true;
        else if (a == "--out" && i + 1 < argc) outPath = QString::fromLocal8Bit(argv[++i]);
        else if (a.startsWith("--counts=")) {
            counts.clear();
            for (const QString& s : a.mid(9).split(',')) counts << s.toInt();
        }
    }
    QString report;
    QTextStream out(&report);
    out << (shells ? "mode: real local shells (cmd via ConPTY)\n" : "mode: loopback terminals (no process)\n");
    out << "tabs | panes | create/tab ms | split ms | switch ms (avg of all) | idle CPU % (5 s) | close/tab ms | WS MiB | private MiB | WS MiB per terminal\n";

    for (const int n : counts) {
        WorkspaceController c;
        c.setShells(st::shell::discoverShells(st::shell::systemDiscoveryEnvironment()));
        c.setDataDirectory(QDir::tempPath());
        auto* view = new WorkspaceView(c);
        view->resize(1100, 700);
        view->show();
        spin(300);
        const double baseWs = workingSetMiB();

        QElapsedTimer t;
        t.start();
        for (int i = 0; i < n; ++i) {
            if (shells) c.openLocal(QStringLiteral("cmd")); else c.openLoopback();
        }
        const double createMs = ms(t) / n;
        spin(shells ? 8000 + n * 400 : 500);

        // one split in every fifth tab
        t.restart();
        int splits = 0;
        for (int i = 0; i < n; i += 5) {
            c.activateTabAt(i);
            if (shells) c.splitActivePane(SplitDirection::Vertical); else c.openLoopback(Placement::NewPane);
            ++splits;
        }
        const double splitMs = splits ? ms(t) / splits : 0;
        spin(shells ? 4000 : 300);

        t.restart();
        for (int round = 0; round < 3; ++round) {
            for (int i = 0; i < n; ++i) {
                c.activateTabAt(i);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
        }
        const double switchMs = ms(t) / (3.0 * n);

        spin(1000);
        const double cpu0 = cpuSeconds();
        QElapsedTimer wall;
        wall.start();
        spin(5000);
        const double idle = (cpuSeconds() - cpu0) / (wall.elapsed() / 1000.0) * 100.0;

        const double ws = workingSetMiB(), priv = privateMiB();
        const int panes = static_cast<int>(c.workspace().paneCount());

        t.restart();
        c.shutdown();
        c.destroyAllTerminals();
        const double closeMs = ms(t) / std::max(1, panes);
        delete view;
        out << QString::number(n).rightJustified(4) << " | " << panes << " | " << QString::number(createMs, 'f', 2) << " | "
            << QString::number(splitMs, 'f', 2) << " | " << QString::number(switchMs, 'f', 2) << " | " << QString::number(idle, 'f', 2)
            << " | " << QString::number(closeMs, 'f', 2) << " | " << QString::number(ws, 'f', 1) << " | " << QString::number(priv, 'f', 1)
            << " | " << QString::number((ws - baseWs) / std::max(1, panes), 'f', 2) << "\n";
    }
    if (!outPath.isEmpty()) {
        QFile f(outPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) f.write(report.toUtf8());
    }
    QTextStream(stdout) << report;
    return 0;
}

// Phase 8 productivity measurements (run the Release build):
//   A  search over 1,000,000 retained lines (provider batches and the real find bar)
//   B  10 and 50 simultaneous terminals with views: streaming throughput, idle CPU, memory
//   C  terminal logging (raw and plain text) at a paced 10 and 50 MB/s
//   D  broadcast input latency to 10 panes
//   E  the worst GUI event-loop gap seen during B, C, D and the find-bar run
//
// Targets were fixed before the first measurement (docs/productivity/testing.md). Only the search target comes from
// earlier documentation (250 ms per 100,000 lines, scaled linearly); the others are this phase's own choice:
//   search 1M lines        <= 2500 ms for a full scan, no single UI batch > 16 ms
//   10 / 50 terminals      worst event-loop gap <= 100 ms while all stream; idle CPU < 1 %
//   logging 10 / 50 MB/s   recorder never fails or drops, file size == bytes received (raw), gap <= 100 ms
//   broadcast, 10 panes    keystroke delivered to all 10 transports <= 16 ms (p99)
//   event-loop gap         <= 100 ms in every scenario
//
// Usage: bench_productivity [--only=ABCDE] [--quick]   (QT_QPA_PLATFORM=offscreen recommended for repeatability)
#include <windows.h>
#include <psapi.h>

#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>

#include "terminal/TerminalSession.h"
#include "terminal/core/Terminal.h"
#include "ui/ActiveTerminal.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalSearchProvider.h"
#include "ui/terminal/TerminalView.h"

using namespace st::ui;
using st::terminal::TerminalSession;

namespace {

double workingSetMiB() {
    PROCESS_MEMORY_COUNTERS_EX c{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c);
    return static_cast<double>(c.WorkingSetSize) / (1024.0 * 1024.0);
}

double cpuSeconds() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    const auto v = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1.0e7; };
    return v(k) + v(u);
}

double ms(const QElapsedTimer& t) { return static_cast<double>(t.nsecsElapsed()) / 1e6; }

// Measures how long the GUI event loop goes without servicing a 1 ms precise timer.
class GapProbe {
public:
    GapProbe() {
        m_timer.setTimerType(Qt::PreciseTimer);
        m_timer.setInterval(1);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            const qint64 now = m_clock.nsecsElapsed();
            if (m_last >= 0) m_worst = std::max(m_worst, now - m_last);
            m_last = now;
        });
    }
    void start() {
        m_worst = 0;
        m_last = -1;
        m_clock.start();
        m_timer.start();
    }
    double stopMs() {
        m_timer.stop();
        return static_cast<double>(m_worst) / 1e6;
    }

private:
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_last = -1;
    qint64 m_worst = 0;
};

// Runs the real event loop (blocking, not busy-polling) for msTotal milliseconds.
void spin(int msTotal) {
    QEventLoop loop;
    QTimer::singleShot(msTotal, &loop, &QEventLoop::quit);
    loop.exec();
}

// Runs the event loop until pred() holds (checked every millisecond) or the timeout passes.
template <class Pred>
bool waitUntil(Pred pred, int timeoutMs) {
    if (pred()) return true;
    QEventLoop loop;
    QTimer check;
    check.setTimerType(Qt::PreciseTimer);
    QObject::connect(&check, &QTimer::timeout, &loop, [&] {
        if (pred()) loop.quit();
    });
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    check.start(1);
    loop.exec();
    return pred();
}

// Typical log-ish output with some colour: ~90 bytes per line.
QByteArray textBlock(int lines, int seed) {
    QByteArray out;
    out.reserve(lines * 96);
    for (int i = 0; i < lines; ++i) {
        out += "\x1b[32m2026-12-06 12:00:00\x1b[0m INFO worker-";
        out += QByteArray::number((seed + i) % 64);
        out += " handled request id=";
        out += QByteArray::number(seed * 7919 + i);
        out += " status=200 bytes=4512 in 3 ms\r\n";
    }
    return out;
}

QString row(const QStringList& cells) { return QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) + QStringLiteral(" |\n"); }
QString num(double v, int prec = 1) { return QString::number(v, 'f', prec); }

// ------------------------------------------------------------------------------------------ A: search
void benchSearch(QTextStream& out, bool quick, double& worstGap) {
    const int lines = quick ? 100000 : 1000000;
    TerminalSession session(st::term::TerminalConfig{120, 40, static_cast<std::size_t>(lines + 100)});
    QElapsedTimer t;
    t.start();
    for (int i = 0; i < lines; i += 10000) session.feedNow(textBlock(std::min(10000, lines - i), i));
    session.feedNow("the NEEDLE-AT-THE-END line\r\n");
    const double fillMs = ms(t);
    const auto& term = session.terminal();
    out << "A. Search: " << (term.endLine() - term.firstLine()) << " retained lines (" << num(workingSetMiB(), 0)
        << " MiB working set, filled in " << num(fillMs, 0) << " ms)\n\n";
    out << row({"query", "found", "lines scanned", "total ms", "batches (256 lines)", "worst batch ms", "target"});
    out << row({"---", "---", "---", "---", "---", "---", "---"});
    struct Case {
        const char* label;
        QString query;
        TerminalSearchOptions options;
    };
    TerminalSearchOptions whole;
    whole.wholeWord = true;
    TerminalSearchOptions cs;
    cs.caseSensitive = true;
    for (const Case& c : {Case{"match on the last line", "NEEDLE-AT-THE-END", {}}, Case{"no match (full scan)", "NOT-PRESENT-XYZ", {}},
                          Case{"no match, case-sensitive", "NOT-PRESENT-XYZ", cs}, Case{"no match, whole word", "NOT-PRESENT-XYZ", whole}}) {
        TerminalSearchProvider p;
        p.begin(term, c.query, c.options, {term.firstLine(), -1}, TerminalSearchProvider::Direction::Forward, false);
        int batches = 0;
        double worst = 0;
        QElapsedTimer total;
        total.start();
        bool done = false;
        while (!done) {
            QElapsedTimer b;
            b.start();
            done = p.advance(256);
            worst = std::max(worst, ms(b));
            ++batches;
            if (p.found()) break;
        }
        const double totalMs = ms(total);
        out << row({c.label, p.found() ? "yes" : "no", QString::number(static_cast<qint64>(batches) * 256), num(totalMs), QString::number(batches),
                    num(worst, 2), totalMs <= (quick ? 250.0 : 2500.0) && worst <= 16.0 ? "met" : "**missed**"});
    }

    // The same search through the real find bar (one 256-line batch per event-loop turn, painting in between).
    TerminalView view;
    view.setSession(&session);
    view.resize(1000, 640);
    view.show();
    spin(200);
    view.openSearch();
    GapProbe probe;
    probe.start();
    QElapsedTimer ui;
    ui.start();
    view.searchEdit()->setText(QStringLiteral("NEEDLE-AT-THE-END"));  // starts a forward search from the top of the view
    // The view starts at the bottom and wraps; search from the oldest line instead to scan everything.
    view.scrollLines(1 << 30);
    view.findNext();
    waitUntil([&] { return !view.searchInProgress() && view.currentSearchMatch().has_value(); }, 120000);
    const double uiMs = ms(ui);
    const double gap = probe.stopMs();
    worstGap = std::max(worstGap, gap);
    out << "\nFind bar, same buffer, match on the last line: " << num(uiMs, 0) << " ms until highlighted, worst event-loop gap "
        << num(gap, 1) << " ms (" << (view.currentSearchMatch() ? "found" : "NOT FOUND") << ").\n\n";
    view.setSession(nullptr);
}

// ------------------------------------------------------------------------------------------ B: many terminals
void benchTerminals(QTextStream& out, bool quick, double& worstGap) {
    out << "B. Simultaneous terminals (all visible: 10 at 400x250 px, 50 at 200x150 px; 100,000-line scrollback each; fed like a "
           "transport that honours flow control)\n\n";
    out << row({"terminals", "streaming s", "aggregate MB/s parsed", "per terminal MB/s", "worst gap ms", "idle CPU % (5 s)", "WS MiB",
                "WS MiB / terminal", "target"});
    out << row({"---", "---", "---", "---", "---", "---", "---", "---", "---"});
    const QList<QByteArray> blocks = {textBlock(400, 1), textBlock(400, 2), textBlock(400, 3)};
    for (const int n : {10, 50}) {
        const double ws0 = workingSetMiB();
        QWidget grid;
        auto* layout = new QGridLayout(&grid);
        std::vector<std::unique_ptr<TerminalSession>> sessions;
        std::vector<TerminalView*> views;
        for (int i = 0; i < n; ++i) {
            sessions.push_back(std::make_unique<TerminalSession>(st::term::TerminalConfig{80, 24, 100000}));
            auto* v = new TerminalView(&grid);
            v->setSession(sessions.back().get());
            // 10 terminals: 5 per row at 400x250 px; 50 terminals: 10 per row at 200x150 px (a wall of small panes).
            const int perRow = n == 10 ? 5 : 10;
            v->setMinimumSize(n == 10 ? 400 : 200, n == 10 ? 250 : 150);
            layout->addWidget(v, i / perRow, i % perRow);
            views.push_back(v);
        }
        grid.show();
        spin(500);
        qint64 offered = 0;
        QTimer feeder;
        int turn = 0;
        QObject::connect(&feeder, &QTimer::timeout, [&] {
            for (auto& s : sessions) {
                if (s->pendingBytes() < 1024 * 1024) {  // the transports' high-water behaviour
                    const QByteArray& b = blocks[static_cast<qsizetype>(turn++ % blocks.size())];
                    s->enqueue(b);
                    offered += b.size();
                }
            }
        });
        GapProbe probe;
        const int seconds = quick ? 2 : 10;
        feeder.start(5);
        probe.start();
        QElapsedTimer t;
        t.start();
        spin(seconds * 1000);
        feeder.stop();
        const double gap = probe.stopMs();
        qint64 pending = 0;
        for (auto& s : sessions) pending += s->pendingBytes();
        const double parsedMB = static_cast<double>(offered - pending) / (1024.0 * 1024.0);
        const double secs = ms(t) / 1000.0;
        spin(1500);  // drain
        const double ws = workingSetMiB();
        const double cpu0 = cpuSeconds();
        QElapsedTimer idle;
        idle.start();
        spin(quick ? 2000 : 5000);
        const double idleCpu = (cpuSeconds() - cpu0) / (idle.elapsed() / 1000.0) * 100.0;
        worstGap = std::max(worstGap, gap);
        out << row({QString::number(n), num(secs, 1), num(parsedMB / secs), num(parsedMB / secs / n, 2), num(gap), num(idleCpu, 2), num(ws, 0),
                    num((ws - ws0) / n, 1), gap <= 100.0 && idleCpu < 1.0 ? "met" : "**missed**"});
        for (auto* v : views) v->setSession(nullptr);
    }
    out << "\n";
}

// ------------------------------------------------------------------------------------------ C: logging
void benchLogging(QTextStream& out, bool quick, double& worstGap) {
    out << "C. Terminal logging at a paced input rate (one session with a 1000x640 view; input arrives every 10 ms)\n\n";
    out << row({"format", "offered MB/s", "seconds", "received MB", "parsed MB/s", "file MB", "recorder state", "max backlog KB", "peak recorder queue MiB",
                "worst gap ms", "target"});
    out << row({"---", "---", "---", "---", "---", "---", "---", "---", "---", "---", "---"});
    QTemporaryDir dir;
    for (const bool plain : {false, true}) {
        for (const int rate : {10, 50}) {
            TerminalSession session(st::term::TerminalConfig{120, 40, 100000});
            TerminalView view;
            view.setSession(&session);
            view.resize(1000, 640);
            view.show();
            spin(200);
            const QString path = dir.filePath(QStringLiteral("log_%1_%2.log").arg(plain ? "plain" : "raw").arg(rate));
            TerminalSession::RecordingOptions o;
            o.format = plain ? TerminalSession::RecordingOptions::Format::PlainText : TerminalSession::RecordingOptions::Format::Raw;
            o.timestamps = plain;
            o.maxFileBytes = 4ull * 1024 * 1024 * 1024;
            if (!session.startRecording(path, o)) {
                out << row({plain ? "plain" : "raw", QString::number(rate), "-", "-", "-", "-", "start failed", "-", "-", "-", "**missed**"});
                continue;
            }
            const QByteArray chunk = [&] {
                QByteArray b;
                const qsizetype want = static_cast<qsizetype>(rate) * 1024 * 1024 / 100;  // per 10 ms
                int seed = 0;
                while (b.size() < want) b += textBlock(50, seed += 50);
                return b.left(want);
            }();
            qint64 fed = 0, maxPending = 0;
            QTimer feeder;
            feeder.setTimerType(Qt::PreciseTimer);
            QElapsedTimer clock;
            QObject::connect(&feeder, &QTimer::timeout, [&] {
                // Catch up to the wall clock so the offered rate is exact even if a turn was late.
                const qint64 due = clock.elapsed() / 10 + 1;
                while (fed / chunk.size() < due) {
                    session.enqueue(chunk);
                    fed += chunk.size();
                }
                maxPending = std::max(maxPending, session.pendingBytes());
            });
            const int seconds = quick ? 2 : 6;
            GapProbe probe;
            probe.start();
            clock.start();
            feeder.start(10);
            QElapsedTimer t;
            t.start();
            spin(seconds * 1000);
            feeder.stop();
            const double gap = probe.stopMs();
            const qint64 left = session.pendingBytes();
            const double secs = ms(t) / 1000.0;
            waitUntil([&] { return session.pendingBytes() == 0; }, 120000);
            const auto state = session.recordingState();
            const double peakQueueMiB = static_cast<double>(session.recorder()->peakQueuedBytes()) / 1048576.0;
            const QString stateText = state == st::terminal::TerminalRecorder::State::Recording ? "recording" : "**failed/stopped**";
            session.stopRecording();
            waitUntil([&] {
                return session.recordingState() == st::terminal::TerminalRecorder::State::Stopped ||
                       session.recordingState() == st::terminal::TerminalRecorder::State::Failed;
            }, 60000);
            const double fileMB = static_cast<double>(QFileInfo(path).size()) / (1024.0 * 1024.0);
            const double fedMB = static_cast<double>(fed) / (1024.0 * 1024.0);
            const bool complete = plain ? fileMB > 0 : QFileInfo(path).size() == fed;
            worstGap = std::max(worstGap, gap);
            const double parsedRate = (fedMB - static_cast<double>(left) / 1048576.0) / secs;
            // Logging must never slow the terminal: it has to keep parsing at (nearly) the offered rate.
            const bool met = state == st::terminal::TerminalRecorder::State::Recording && complete && gap <= 100.0 && parsedRate >= 0.95 * rate;
            out << row({plain ? "plain text + timestamps" : "raw", QString::number(rate), num(secs, 1), num(fedMB), num(parsedRate),
                        num(fileMB), stateText, QString::number(maxPending / 1024), num(peakQueueMiB, 1), num(gap), met ? "met" : "**missed**"});
            view.setSession(nullptr);
        }
    }
    out << "\n";
}

// ------------------------------------------------------------------------------------------ D: broadcast
void benchBroadcast(QTextStream& out, bool quick, double& worstGap) {
    WorkspaceController c;
    c.setDataDirectory(QDir::tempPath());
    auto* view = new WorkspaceView(c);
    view->resize(1100, 700);
    view->show();
    std::vector<st::workspace::PaneId> panes;
    for (int i = 0; i < 10; ++i) {
        const auto id = i == 0 ? c.openLoopback() : c.openLoopback(Placement::NewPane);
        if (id) panes.push_back(*id);
    }
    spin(800);
    c.setBroadcastMode(BroadcastMode::EntireWorkspace);
    const int rounds = quick ? 200 : 2000;
    std::vector<double> deliver;
    deliver.reserve(static_cast<std::size_t>(rounds));
    GapProbe probe;
    probe.start();
    for (int i = 0; i < rounds; ++i) {
        QElapsedTimer t;
        t.start();
        c.routeKeyboardInput(panes.front(), QByteArray(1, static_cast<char>('a' + i % 26)));  // synchronous to every transport
        deliver.push_back(ms(t));
        if (i % 20 == 19) {
            c.routeKeyboardInput(panes.front(), "\r");
            spin(2);
        }
    }
    // End to end: keystroke until every one of the 10 terminals has parsed the echo (each emits updated(), which
    // schedules its repaint).
    std::vector<int> updates(panes.size(), 0);
    for (std::size_t k = 0; k < panes.size(); ++k) {
        QObject::connect(c.terminal(panes[k])->session(), &TerminalSession::updated, [&updates, k] { ++updates[k]; });
    }
    waitUntil([&] { return std::all_of(panes.begin(), panes.end(), [&](auto p) { return c.terminal(p)->session()->pendingBytes() == 0; }); },
              5000);
    std::vector<double> shown;
    for (int i = 0; i < (quick ? 20 : 200); ++i) {
        const std::vector<int> before = updates;
        QElapsedTimer t;
        t.start();
        c.routeKeyboardInput(panes.front(), "x");
        waitUntil([&] {
            for (std::size_t k = 0; k < updates.size(); ++k) {
                if (updates[k] == before[k]) return false;
            }
            return true;
        }, 2000);
        shown.push_back(ms(t));
        if (i % 20 == 19) {
            c.routeKeyboardInput(panes.front(), "\r");
            spin(20);
        }
    }
    const double gap = probe.stopMs();
    worstGap = std::max(worstGap, gap);
    auto pct = [](std::vector<double> v, double p) {
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<double>(v.size())))];
    };
    out << "D. Broadcast input, " << panes.size() << " loopback panes (Entire Workspace)\n\n";
    out << row({"measure", "samples", "median ms", "p99 ms", "max ms", "target"});
    out << row({"---", "---", "---", "---", "---", "---"});
    out << row({"keystroke delivered to all transports", QString::number(deliver.size()), num(pct(deliver, 0.5), 3), num(pct(deliver, 0.99), 3),
                num(*std::max_element(deliver.begin(), deliver.end()), 3), pct(deliver, 0.99) <= 16.0 ? "met" : "**missed**"});
    out << row({"keystroke until all 10 views show the echo", QString::number(shown.size()), num(pct(shown, 0.5), 2), num(pct(shown, 0.99), 2),
                num(*std::max_element(shown.begin(), shown.end()), 2), "(informational)"});
    out << "\nWorst event-loop gap during D: " << num(gap) << " ms\n\n";
    c.shutdown();
    c.destroyAllTerminals();
    delete view;
}

}  // namespace

int main(int argc, char** argv) {
    qputenv("SECURETERMINAL_HOME", qgetenv("TEMP") + "/st_bench_productivity");
    QApplication app(argc, argv);
    QString only = QStringLiteral("ABCDE");
    bool quick = false;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a.startsWith("--only=")) only = a.mid(7).toUpper();
        if (a == "--quick") quick = true;
    }
    QString report;
    QTextStream out(&report);
    out << "bench_productivity" << (quick ? " (--quick)" : "") << ", platform " << QGuiApplication::platformName() << "\n\n";
    double worstGap = 0;
    if (only.contains('A')) benchSearch(out, quick, worstGap);
    if (only.contains('B')) benchTerminals(out, quick, worstGap);
    if (only.contains('C')) benchLogging(out, quick, worstGap);
    if (only.contains('D')) benchBroadcast(out, quick, worstGap);
    out << "E. Worst GUI event-loop gap over the scenarios run: " << num(worstGap) << " ms (target <= 100 ms: "
        << (worstGap <= 100.0 ? "met" : "**missed**") << ")\n";
    out.flush();
    std::fputs(report.toUtf8().constData(), stdout);
    QFile file(QDir::current().filePath(QStringLiteral("bench_productivity.md")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write(report.toUtf8());
    return 0;
}

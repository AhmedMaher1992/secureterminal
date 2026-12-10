// Phase 11 part 1 item 3: macro wait steps during an output flood (run the Release build; Debug numbers are reported
// separately and are not the target).
//
// A raw TCP pane (the application's own WorkspaceController, WorkspaceView and StreamTransport) receives an endless
// flood of log-like text from a loopback peer. Each round measures the same pane setup three times, in alternating
// order: no macro, a macro waiting for a literal that never appears, and a macro waiting for a slow but valid regular
// expression (one that passes the save-time check, sessions::checkPattern, close to its 1 ms per row limit) that never
// matches. The GUI event-loop gap is measured with a 1 ms precise timer.
//
// Targets, written before the first measurement (docs/phase11-report.md, M1-M3):
//   M1  worst GUI event-loop gap <= 100 ms in every configuration
//   M2  flood throughput (bytes parsed per second) with a waiting macro >= 90 % of the same round's no-macro run
//   M3  a wait step whose matching exceeds the runtime budget stops the macro with a message saying why; the pane and
//       the flood continue
//
// Usage: bench_macros [--seconds=N] [--rounds=N] [--regex=<pattern>] [--modes=none,literal,regex,pause] [--allow-throttling]   (QT_QPA_PLATFORM=offscreen recommended)
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTextStream>
#include <QTimer>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "conn/ConnConfig.h"
#include "conn_fixture.h"
#include "sessions/Model.h"
#include "sessions/Pattern.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/MacroRunner.h"
#include "ui/OutputMatcher.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"

using namespace st::ui;
using namespace st::workspace;

namespace {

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

void spin(int msTotal) {
    QEventLoop loop;
    QTimer::singleShot(msTotal, &loop, &QEventLoop::quit);
    loop.exec();
}

template <class Pred>
bool waitUntil(Pred pred, int timeoutMs) {
    if (pred()) return true;
    QEventLoop loop;
    QTimer check;
    QObject::connect(&check, &QTimer::timeout, &loop, [&] {
        if (pred()) loop.quit();
    });
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    check.start(1);
    loop.exec();
    return pred();
}

QByteArray floodBlock() {
    QByteArray out;
    for (int i = 0; i < 4096; ++i) {
        out += "\x1b[32m2026-12-09 12:00:00\x1b[0m INFO worker-";
        out += QByteArray::number(i % 64);
        out += " handled request id=";
        out += QByteArray::number(i * 7919);
        out += " status=200 bytes=4512 in 3 ms path=/api/v1/items/";
        out += QByteArray::number(i);
        out += "\r\n";
    }
    return out;  // about 500 KB
}

struct Result {
    QString mode;
    double seconds = 0;
    double mbPerSecond = 0;
    double gapMs = 0;
    double chunkKiB = 0;
    QString macroState;
};

QString row(const QStringList& cells) { return QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) + QStringLiteral(" |\n"); }
QString num(double v, int prec = 1) { return QString::number(v, 'f', prec); }

st::sessions::Macro waitingMacro(const QString& pattern, bool regex) {
    st::sessions::Macro m;
    m.name = regex ? "regex wait" : "literal wait";
    st::sessions::MacroStep w;
    w.kind = st::sessions::MacroStepKind::WaitFor;
    w.text = pattern.toStdString();
    w.regex = regex;
    w.timeoutMs = 600000;
    m.steps.push_back(w);
    st::sessions::MacroStep t;
    t.kind = st::sessions::MacroStepKind::SendText;
    t.text = "matched";
    m.steps.push_back(t);
    return m;
}

Result runOne(const QString& mode, const QString& regex, int seconds) {
    const QByteArray block = floodBlock();
    conntest::TcpPeer peer([&block](conntest::net::SocketHandle s, conntest::TcpPeer& p) {
        while (!p.stopping()) {
            if (!p.sendAll(s, block)) break;
        }
    });
    WorkspaceController c;
    WorkspaceView view(c);
    view.resize(1000, 640);
    view.show();
    st::conn::RawTcpConfig raw;
    raw.endpoint.host = "127.0.0.1";
    raw.endpoint.port = peer.port();
    Result r;
    r.mode = mode;
    const auto pane = c.openRawTcp(raw);
    if (!pane || !waitUntil([&] { return c.terminal(*pane)->status() == PaneStatus::Running; }, 10000)) {
        r.macroState = "connect failed";
        return r;
    }
    ActiveTerminal* t = c.terminal(*pane);
    qint64 received = 0;
    qint64 chunks = 0;
    QObject::connect(t->transport(), &st::terminal::TerminalTransport::dataReceived, t, [&](const QByteArray& b) {
        received += b.size();
        ++chunks;
    });
    spin(500);  // the flood is running
    if (mode == "literal") c.runMacro(waitingMacro(QStringLiteral("READY-PROMPT-THAT-NEVER-APPEARS>"), false), {*pane});
    if (mode == "regex") c.runMacro(waitingMacro(regex, true), {*pane});
    if (mode == "pause") {  // the runner keeps the output for a later wait but searches nothing
        st::sessions::Macro m;
        m.name = "pause";
        st::sessions::MacroStep p;
        p.kind = st::sessions::MacroStepKind::Pause;
        p.timeoutMs = 600000;
        m.steps.push_back(p);
        c.runMacro(m, {*pane});
    }
    const qint64 parsed0 = received - t->session()->pendingBytes();
    const qint64 chunks0 = chunks, received0 = received;
    GapProbe probe;
    QElapsedTimer clock;
    probe.start();
    clock.start();
    spin(seconds * 1000);
    r.gapMs = probe.stopMs();
    r.seconds = static_cast<double>(clock.nsecsElapsed()) / 1e9;
    const qint64 parsed1 = received - t->session()->pendingBytes();
    r.mbPerSecond = static_cast<double>(parsed1 - parsed0) / 1048576.0 / r.seconds;
    r.chunkKiB = chunks > chunks0 ? static_cast<double>(received - received0) / static_cast<double>(chunks - chunks0) / 1024.0 : 0;
    if (MacroRunner* m = c.macroRunner(*pane)) {
        switch (m->state()) {
            case MacroRunner::State::Running: r.macroState = "still waiting"; break;
            case MacroRunner::State::Done: r.macroState = "done (unexpected match)"; break;
            default: r.macroState = "stopped: " + m->statusText(); break;
        }
    } else {
        r.macroState = "-";
    }
    c.shutdown();
    c.destroyAllTerminals();
    return r;
}

// Phase 12: a windowless process (offscreen platform, started from a background shell) can be given EcoQoS by Windows
// and run on the efficiency cores of a hybrid CPU, which halved and scattered the numbers on the i7-12700H used here.
// The benchmark opts its own process out of execution-speed throttling (no system setting changes) unless
// --allow-throttling is given, and reports which it did.
QString setPowerThrottling(bool allow) {
#ifdef _WIN32
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = allow ? 0 : PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;
    if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state))) {
        return QStringLiteral("could not be changed (error %1)").arg(GetLastError());
    }
    return allow ? QStringLiteral("left to Windows (--allow-throttling)") : QStringLiteral("off for this process");
#else
    (void)allow;
    return QStringLiteral("not applicable");
#endif
}

}  // namespace

int main(int argc, char** argv) {
    qputenv("SECURETERMINAL_HOME", qgetenv("TEMP") + "/st_bench_macros");
    QApplication app(argc, argv);
    int seconds = 8;
    int rounds = 3;
    // Slow but valid: four greedy runs before a character class (no required literal PCRE2 could check first); 730 us
    // per adversarial row in checkPattern (limit 1000; --candidates lists the others tried), costly on every line.
    QString regex = QString::fromLatin1(R"(.*.*.*=.*[#~])");
    QStringList modes = {"none", "literal", "regex"};
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a.startsWith("--seconds=")) seconds = a.mid(10).toInt();
        if (a.startsWith("--rounds=")) rounds = a.mid(9).toInt();
        if (a.startsWith("--regex=")) regex = a.mid(8);
        if (a.startsWith("--modes=")) modes = a.mid(8).split(',');
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--candidates"))) {
        // Helps choose the "slow but valid" pattern: checkPattern's worst time per adversarial row for candidates.
        const QStringList candidates = {
            QString::fromLatin1(R"((\w+[=:]?\s*){4,}\d+\s+[#~])"),
            QString::fromLatin1(R"(.*.*=.*[#~])"),
            QString::fromLatin1(R"(.*.*.*=.*[#~])"),
            QString::fromLatin1(R"((\w*\s*)*[#~])"),
            QString::fromLatin1(R"((\S+\s+)*[#~])"),
            QString::fromLatin1(R"((\w+\s?)*[#~])"),
            QString::fromLatin1(R"((.+)+[#~])"),
            QString::fromLatin1(R"(.*(\d+).*(\d+).*[#~])"),
            QString::fromLatin1(R"((?:[a-z0-9]+[ =]?){2,}[#~])"),
            QString::fromLatin1(R"((.{1,40}){1,5}[#~])"),
            QString::fromLatin1(R"((.*\s){1,6}[#~])"),
            QString::fromLatin1(R"((.*\s){1,3}[#~])"),
            QString::fromLatin1(R"((\w+\W+){1,8}\d+[#~])"),
            QString::fromLatin1(R"((\w+\W+){1,4}[#~])"),
            QString::fromLatin1(R"(.*.*.*.*[#~])"),
            QString::fromLatin1(R"(.*.*.*[#~])"),
            QString::fromLatin1(R"(.*.*[#~])"),
            QString::fromLatin1(R"((\w+=\S*\s*){2,}[#~])"),
            QString::fromLatin1(R"((\S+\s){3,}\S*[#~])"),
            QString::fromLatin1(R"((?:\S+\s+){2,}\S*[#~])"),
            QString::fromLatin1(R"((?:\w+\W){5,}[#~])"),
        };
        for (const QString& p : candidates) {
            const auto c = st::sessions::checkPattern(p.toStdString(), true, true);
            std::printf("%-45s %s %8.0f us %s\n", p.toUtf8().constData(), c.ok ? "ok      " : "REJECTED", c.worstMicros, c.error.c_str());
        }
        return 0;
    }
    const QString throttling = setPowerThrottling(QCoreApplication::arguments().contains(QStringLiteral("--allow-throttling")));
    if (QCoreApplication::arguments().contains(QStringLiteral("--matcher"))) {
        // Phase 12: the matcher alone, without a pane: CPU time of OutputMatcher::feed per MiB of the flood text, for a
        // literal, and for the regular expression with and without the literal prefilter. Five runs of 256 MiB each.
        const QByteArray block = floodBlock();
        const qint64 total = 256LL * 1024 * 1024;
        std::printf("matcher cost, %s, execution-speed throttling %s, %lld MiB per run\n", qPrintable(regex), qPrintable(throttling),
                    static_cast<long long>(total >> 20));
        for (int run = 1; run <= 5; ++run) {
            for (const char* mode : {"no pattern", "literal", "regex-no-prefilter", "regex"}) {
                // The runtime budget would stop a runner here (the loop does nothing but match); the matcher itself
                // keeps going, so OverBudget is ignored and only a match is an error.
                OutputMatcher m;
                const bool isRegex = std::strncmp(mode, "regex", 5) == 0;
                m.setPrefilterEnabled(std::strcmp(mode, "regex") == 0);
                if (std::strcmp(mode, "no pattern") != 0) m.setPattern(isRegex ? regex : QStringLiteral("this text never appears"), isRegex);
                QElapsedTimer t;
                t.start();
                qint64 fed = 0;
                while (fed < total) {
                    if (m.feed(block) == OutputMatcher::Result::Matched) {
                        std::printf("unexpected match in %s\n", mode);
                        return 1;
                    }
                    fed += block.size();
                }
                const double ms = static_cast<double>(t.nsecsElapsed()) / 1e6;
                std::printf("run %d %-20s %8.1f ms  %7.2f ms/MiB  %7.0f MiB/s  skipped pieces %lld\n", run, mode, ms, ms / (fed >> 20),
                            (fed >> 20) / (ms / 1000.0), static_cast<long long>(m.skippedPieces()));
            }
        }
        return 0;
    }
    QString report;
    QTextStream out(&report);
    const auto check = st::sessions::checkPattern(regex.toStdString(), true, true);
    out << "bench_macros, platform " << QGuiApplication::platformName() << ", " << seconds << " s per run, " << rounds << " rounds, execution-speed throttling " << throttling << "\n\n";
    out << "Regex `" << regex << "`: checkPattern " << (check.ok ? "accepts" : "REJECTS") << " it, worst " << num(check.worstMicros, 0)
        << " us per 200-column adversarial row (limit 1000)" << (check.ok ? "" : QString(": ") + QString::fromStdString(check.error)) << "\n\n";
    out << row({"round", "mode", "parsed MB/s", "vs no macro", "worst gap ms", "mean chunk KiB", "macro", "M1 gap", "M2 throughput"});
    out << row({"---", "---", "---", "---", "---", "---", "---", "---", "---"});
    double worstGap = 0, worstRatio = 10;
    for (int round = 1; round <= rounds; ++round) {
        // Alternate the order so drift (thermal, background load) does not favour one mode.
        QStringList order = modes;
        if (round % 2 == 0) std::reverse(order.begin(), order.end());
        std::vector<Result> results;
        for (const QString& mode : order) results.push_back(runOne(mode, regex, seconds));
        double base = 0;
        for (const auto& r : results) {
            if (r.mode == "none") base = r.mbPerSecond;
        }
        for (const auto& r : results) {
            const double ratio = base > 0 ? r.mbPerSecond / base : 0;
            worstGap = std::max(worstGap, r.gapMs);
            const bool waiting = r.mode != "none";
            if (waiting) worstRatio = std::min(worstRatio, ratio);
            out << row({QString::number(round), r.mode, num(r.mbPerSecond), waiting ? num(ratio * 100, 1) + " %" : "-", num(r.gapMs),
                        num(r.chunkKiB), r.macroState, r.gapMs <= 100.0 ? "met" : "**missed**",
                        waiting ? (ratio >= 0.9 ? "met" : "**missed**") : "-"});
        }
        out.flush();
        std::fputs(report.toUtf8().constData(), stdout);
        report.clear();
    }
    out << "\nM1 worst gap over all runs: " << num(worstGap) << " ms (" << (worstGap <= 100 ? "met" : "**missed**") << "); M2 lowest ratio: "
        << num(worstRatio * 100, 1) << " % (" << (worstRatio >= 0.9 ? "met" : "**missed**") << ")\n";
    out.flush();
    std::fputs(report.toUtf8().constData(), stdout);
    return 0;
}

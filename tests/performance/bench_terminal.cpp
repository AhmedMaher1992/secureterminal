// Terminal engine benchmarks. Usage: bench_terminal [--quick] [--only=A,B,...]
//
// Measures wall time, process CPU time and memory for the scenarios in
// docs/performance.md. Rendering is measured with the QPainter renderer into an
// offscreen QImage (software raster); it does not include window-system
// compositing, so real frame rates will be somewhat lower.
#include <QApplication>
#include <QImage>
#include <QPainter>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <vector>

#ifdef _WIN32
#define PSAPI_VERSION 2
#include <windows.h>
#include <psapi.h>
#endif

#include "terminal/core/Harness.h"
#include "terminal/core/Terminal.h"
#include "ui/TerminalDemos.h"
#include "ui/terminal/Highlighter.h"
#include "ui/terminal/PainterRenderer.h"

using namespace st::term;
using Clock = std::chrono::steady_clock;

namespace {

double secondsSince(Clock::time_point t0) {
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

// Windows' tick-based process-time counters under-report on some machines (a
// 3 s busy loop can show as 0.06 s), so CPU use is derived from the thread's
// cycle counter, calibrated against a spin loop of known 100% utilization.
double cycleHz() {
#ifdef _WIN32
    static const double hz = [] {
        ULONG64 c0 = 0;
        ULONG64 c1 = 0;
        QueryThreadCycleTime(GetCurrentThread(), &c0);
        const auto t0 = Clock::now();
        while (secondsSince(t0) < 0.25) {
        }
        QueryThreadCycleTime(GetCurrentThread(), &c1);
        return static_cast<double>(c1 - c0) / secondsSince(t0);
    }();
    return hz;
#else
    return 1;
#endif
}

double cpuSeconds() {
#ifdef _WIN32
    ULONG64 cycles = 0;
    if (QueryThreadCycleTime(GetCurrentThread(), &cycles)) {
        return static_cast<double>(cycles) / cycleHz();
    }
#endif
    return 0;
}

double workingSetMB() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
#endif
    return 0;
}

double peakWorkingSetMB() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
#endif
    return 0;
}

struct Timer {
    Clock::time_point wall = Clock::now();
    double cpu = cpuSeconds();
    double mem = workingSetMB();
    double wallSeconds() const { return secondsSince(wall); }
    double cpuPercent() const {
        const double w = wallSeconds();
        return w > 0 ? 100.0 * (cpuSeconds() - cpu) / w : 0;
    }
    double memDeltaMB() const { return workingSetMB() - mem; }
};

std::string plainLines(int first, int count) {
    std::string out;
    out.reserve(static_cast<std::size_t>(count) * 80);
    for (int i = 0; i < count; ++i) {
        out += "log line " + std::to_string(first + i) + ": the quick brown fox jumps over the lazy dog 0123456789\r\n";
    }
    return out;
}

// Colors, cursor movement, erasing, progress bars, Unicode and TrueColor.
std::string ansiHeavy(std::size_t targetBytes) {
    std::mt19937 rng(42);
    static const char* const words[] = {"error", "warning", "ok", "build", "link", "test", "passed", "failed"};
    static const char* const unicode[] = {"中文测试", "日本語", "한국어", "مرحبا", "café", "e\xCC\x81", "😀", "─│┌┐└┘"};
    std::string out;
    out.reserve(targetBytes + 1024);
    int progress = 0;
    while (out.size() < targetBytes) {
        switch (rng() % 10) {
            case 0:
                out += "\x1b[3" + std::to_string(rng() % 8) + "m" + words[rng() % 8] + "\x1b[0m ";
                break;
            case 1:
                out += "\x1b[1;" + std::to_string(30 + rng() % 8) + ";4" + std::to_string(rng() % 8) + "m" + words[rng() % 8] +
                       "\x1b[0m\r\n";
                break;
            case 2:
                out += "\x1b[38;5;" + std::to_string(rng() % 256) + "m" + words[rng() % 8] + "\x1b[m ";
                break;
            case 3:
                out += "\x1b[38;2;" + std::to_string(rng() % 256) + ";" + std::to_string(rng() % 256) + ";" +
                       std::to_string(rng() % 256) + "m" + words[rng() % 8] + "\x1b[m\r\n";
                break;
            case 4: {
                progress = (progress + 1) % 101;
                out += "\r\x1b[K[" + std::string(static_cast<std::size_t>(progress / 4), '#') +
                       std::string(static_cast<std::size_t>(25 - progress / 4), '.') + "] " + std::to_string(progress) + "%";
                break;
            }
            case 5:
                out += "\x1b[" + std::to_string(1 + rng() % 24) + ";" + std::to_string(1 + rng() % 80) + "Hx";
                break;
            case 6:
                out += std::string(unicode[rng() % 8]) + " ";
                break;
            case 7:
                out += "\x1b[" + std::to_string(1 + rng() % 5) + (rng() % 2 ? "A" : "B") + "\x1b[2K";
                break;
            case 8:
                if (rng() % 40 == 0) {
                    out += "\x1b[2J\x1b[H";
                }
                out += "\x1b[" + std::to_string(1 + rng() % 4) + "@\x1b[" + std::to_string(1 + rng() % 4) + "P";
                break;
            default:
                out += "plain text line with some content " + std::to_string(rng() % 1000) + "\r\n";
                break;
        }
    }
    return out;
}

void feedChunked(Terminal& t, const std::string& data, std::size_t chunk) {
    for (std::size_t i = 0; i < data.size(); i += chunk) {
        t.feed(std::string_view(data).substr(i, chunk));
    }
}

bool enabled(const std::string& only, char id) { return only.empty() || only.find(id) != std::string::npos; }

// ---------------------------------------------------------------- scenarios

void scenarioA(bool quick) {
    std::printf("\n[A] Normal output: '$ echo hello' round trip (80x24)\n");
    TerminalHarness h(80, 24, 1000);
    const std::string seq = "$ echo hello\r\nhello\r\n$ ";
    const int n = quick ? 20000 : 500000;
    Timer t;
    for (int i = 0; i < n; ++i) {
        h.feed(seq);
    }
    const double s = t.wallSeconds();
    std::printf("    %d iterations in %.3f s  ->  %.2f us per command (%.0f MB/s)\n", n, s, s / n * 1e6,
                static_cast<double>(seq.size()) * n / s / 1e6);
}

void scenarioB(bool quick) {
    std::printf("\n[B] High-frequency plain output (80x24, 10k-line scrollback)\n");
    const int lines = quick ? 100000 : 2000000;
    const std::string data = plainLines(0, lines);
    for (const std::size_t chunk : {std::size_t{4096}, std::size_t{65536}}) {
        Terminal t({80, 24, 10000});
        Timer timer;
        feedChunked(t, data, chunk);
        const double s = timer.wallSeconds();
        std::printf("    %7d lines, %5zu-byte reads: %.3f s  ->  %.1f MB/s, %.2f M lines/s, cpu %.0f%%\n", lines, chunk, s,
                    static_cast<double>(data.size()) / s / 1e6, lines / s / 1e6, timer.cpuPercent());
    }
    std::printf("    (a 1 Gbit/s link delivers at most ~125 MB/s)\n");
}

void scenarioC(bool quick) {
    std::printf("\n[C] Large output with 1,000,000-line scrollback (80x24)\n");
    const int total = quick ? 200000 : 4000000;
    Terminal t({80, 24, 1000000});
    const std::string chunk = plainLines(0, 1000);
    Timer timer;
    std::printf("    %-12s %-10s %-12s %-14s %-12s\n", "lines fed", "elapsed s", "M lines/s", "history lines", "history MB");
    int done = 0;
    int nextReport = quick ? 50000 : 250000;
    Clock::time_point lap = Clock::now();
    int lapLines = 0;
    while (done < total) {
        t.feed(chunk);
        done += 1000;
        lapLines += 1000;
        if (done >= nextReport) {
            const double lapSeconds = secondsSince(lap);
            std::printf("    %-12d %-10.2f %-12.2f %-14zu %-12.1f\n", done, timer.wallSeconds(), lapLines / lapSeconds / 1e6,
                        t.scrollbackSize(), static_cast<double>(t.scrollback().memoryBytes()) / (1024.0 * 1024.0));
            lap = Clock::now();
            lapLines = 0;
            nextReport *= 2;
        }
    }
    std::printf("    total: %d lines in %.2f s, cpu %.0f%%, working set %+.0f MB, peak %.0f MB\n", done, timer.wallSeconds(),
                timer.cpuPercent(), timer.memDeltaMB(), peakWorkingSetMB());
    std::printf("    steady-state memory per history line: %.1f bytes (naive 80x16B cells: 1280)\n",
                static_cast<double>(t.scrollback().memoryBytes()) / static_cast<double>(t.scrollback().size()));

    // Decode throughput of history, as used when painting scrolled-back views.
    std::vector<Cell> scratch;
    bool wrapped = false;
    Timer read;
    std::size_t cells = 0;
    for (std::int64_t id = t.firstLine(); id < t.screenTopLine(); ++id) {
        cells += t.line(id, scratch, wrapped).size();
    }
    std::printf("    decoding all %zu history lines sequentially: %.2f s (%.1f M lines/s)\n", t.scrollbackSize(),
                read.wallSeconds(), static_cast<double>(t.scrollbackSize()) / read.wallSeconds() / 1e6);
    (void)cells;

    std::mt19937_64 rng(7);
    Timer random;
    const int frames = 20000;
    for (int f = 0; f < frames; ++f) {
        const std::int64_t top = t.firstLine() + static_cast<std::int64_t>(rng() % (t.scrollbackSize() - 50));
        for (int r = 0; r < 40; ++r) {
            cells += t.line(top + r, scratch, wrapped).size();
        }
    }
    std::printf("    random-access 40-row views of history: %.1f us per view\n", random.wallSeconds() / frames * 1e6);
}

void scenarioD(bool quick) {
    std::printf("\n[D] ANSI-heavy output: colors, cursor movement, erase, progress bars, Unicode, TrueColor (80x24)\n");
    const std::size_t bytes = quick ? 4u << 20 : 100u << 20;
    const std::string data = ansiHeavy(bytes);
    Terminal t({80, 24, 10000});
    Timer timer;
    feedChunked(t, data, 16384);
    const double s = timer.wallSeconds();
    std::printf("    %.1f MB in %.3f s  ->  %.1f MB/s, cpu %.0f%%\n", static_cast<double>(data.size()) / 1e6, s,
                static_cast<double>(data.size()) / s / 1e6, timer.cpuPercent());
}

void scenarioE(bool quick) {
    std::printf("\n[E] Full-screen application: continuous rewrite (vim/htop-like), engine + software rendering\n");
    std::printf("    %-9s %-12s %-14s %-14s %-16s %-14s\n", "size", "bytes/frame", "parse us/frame", "render ms/frame", "total frames/s",
                "1-row render us");
    const int frames = quick ? 300 : 3000;
    for (const auto& [cols, rows] : {std::pair{80, 24}, std::pair{120, 40}, std::pair{200, 60}}) {
        Terminal t({cols, rows, 1000});
        st::ui::PainterRenderer renderer;
        st::ui::TerminalFontConfig font;
        font.family = st::ui::defaultMonospaceFamily();
        renderer.setFont(font, 1.0);
        const auto& m = renderer.metrics();
        QImage image(static_cast<int>(cols * m.cellWidth) + 1, static_cast<int>(rows * m.cellHeight) + 1,
                     QImage::Format_ARGB32_Premultiplied);

        std::vector<QByteArray> data;
        for (int f = 0; f < 60; ++f) {
            data.push_back(st::ui::demos::fullScreenFrame(cols, rows, f));
        }

        double parse = 0;
        double render = 0;
        for (int f = 0; f < frames; ++f) {
            const QByteArray& frame = data[static_cast<std::size_t>(f % 60)];
            auto t0 = Clock::now();
            t.feed(frame.constData() == nullptr ? std::string_view() : std::string_view(frame.constData(), static_cast<std::size_t>(frame.size())));
            parse += secondsSince(t0);

            t0 = Clock::now();
            QPainter p(&image);
            st::ui::FrameParams fp;
            fp.terminal = &t;
            fp.topLine = t.screenTopLine();
            fp.visibleRows = rows;
            fp.showCursor = true;
            renderer.paint(p, QRectF(0, 0, image.width(), image.height()), fp);
            p.end();
            t.clearDamage();
            render += secondsSince(t0);
        }

        // Single changed row: only that row is painted.
        t.feed("\x1b[5;1Hone line changed");
        Timer oneRow;
        const int rowFrames = frames * 5;
        for (int f = 0; f < rowFrames; ++f) {
            QPainter p(&image);
            st::ui::FrameParams fp;
            fp.terminal = &t;
            fp.topLine = t.screenTopLine();
            fp.visibleRows = rows;
            renderer.paint(p, QRectF(0, 4 * m.cellHeight, image.width(), m.cellHeight), fp);
        }
        const double rowUs = oneRow.wallSeconds() / rowFrames * 1e6;
        const double parseUs = parse / frames * 1e6;
        const double renderMs = render / frames * 1e3;
        std::printf("    %3dx%-5d %-12lld %-14.1f %-14.2f %-16.0f %-14.1f\n", cols, rows, static_cast<long long>(data[0].size()), parseUs,
                    renderMs, 1.0 / (parse / frames + render / frames), rowUs);
    }
}

// Phase 9: keyword highlighting cost. Full repaint of a 200x60 screen of log-like text with 0, 10 and 50 rules (a mix of
// literal words and typical regular expressions). Target, set before measuring: 50 rules add at most 16 ms (one frame
// at 60 Hz) to a full 200x60 repaint in Release.
void scenarioH(bool quick) {
    std::printf("\n[H] Keyword highlighting: full 200x60 repaint (target: +<= 16 ms with 50 rules, Release)\n");
    const int cols = 200;
    const int rows = 60;
    Terminal t({cols, rows, 1000});
    std::string text;
    const char* lines[] = {"2026-12-07 10:15:%02d INFO  [worker-%d] request id=%05d from 10.1.%d.%d took %d ms",
                           "2026-12-07 10:15:%02d WARN  [worker-%d] retry %d of 5 for job-%05d (connection reset by peer)",
                           "2026-12-07 10:15:%02d ERROR [worker-%d] failed to open /var/lib/app/data-%05d.db: permission denied %d",
                           "2026-12-07 10:15:%02d DEBUG [worker-%d] cache hit ratio 0.%02d user=alice session=%08x %d"};
    for (int r = 0; r < rows; ++r) {
        char buf[256];
        std::snprintf(buf, sizeof buf, lines[r % 4], r % 60, r % 8, r * 37, r % 250, (r * 7) % 250, r * 3);
        text += buf;
        if (r + 1 < rows) text += "\r\n";
    }
    t.feed(text);
    st::ui::PainterRenderer renderer;
    st::ui::TerminalFontConfig font;
    font.family = st::ui::defaultMonospaceFamily();
    renderer.setFont(font, 1.0);
    const auto& m = renderer.metrics();
    QImage image(static_cast<int>(cols * m.cellWidth) + 1, static_cast<int>(rows * m.cellHeight) + 1, QImage::Format_ARGB32_Premultiplied);
    // Ten distinct rules; 50 rules repeat them with different options, which costs the same as 50 distinct ones.
    const std::vector<std::pair<std::string, bool>> pool = {
        {"error", false}, {"warn", false}, {"failed", false}, {"denied", false}, {"timeout", false},
        {R"(\b\d{1,3}(\.\d{1,3}){3}\b)", true}, {R"(\d{4}-\d{2}-\d{2})", true}, {R"(id=\d+)", true},
        {R"(\bjob-\d+\b)", true}, {R"(/var/[\w/.-]+)", true}};
    const int frames = quick ? 20 : 200;
    double baseline = 0;
    for (int count : {0, 10, 50}) {
        std::vector<st::sessions::HighlightRule> rules;
        for (int i = 0; i < count; ++i) {
            st::sessions::HighlightRule r;
            r.pattern = pool[static_cast<std::size_t>(i) % pool.size()].first;
            r.regex = pool[static_cast<std::size_t>(i) % pool.size()].second;
            r.caseSensitive = (i / static_cast<int>(pool.size())) % 2 == 1;
            r.color = 0xFF5555u + static_cast<std::uint32_t>(i);
            r.bold = i % 2 == 0;
            rules.push_back(r);
        }
        st::ui::Highlighter h;
        h.setRules(rules);
        Timer timer;
        for (int f = 0; f < frames; ++f) {
            QPainter p(&image);
            st::ui::FrameParams fp;
            fp.terminal = &t;
            fp.topLine = t.screenTopLine();
            fp.visibleRows = rows;
            h.beginFrame();
            fp.decorator = count > 0 ? &h : nullptr;
            renderer.paint(p, QRectF(0, 0, image.width(), image.height()), fp);
        }
        const double ms = timer.wallSeconds() / frames * 1e3;
        if (count == 0) baseline = ms;
        std::printf("    %2d rules: %6.2f ms per full repaint (+%.2f ms), %d rule(s) still active\n", count, ms, ms - baseline,
                    h.activeRules());
        if (count == 50) {
            std::printf("    target +<= 16 ms with 50 rules: %s\n", ms - baseline <= 16.0 ? "met" : "MISSED");
        }
    }
}

// Two reasonable designs for history storage, measured head to head.
struct NaiveScrollback {
    std::deque<std::vector<Cell>> lines;
    void push(std::span<const Cell> cells) { lines.emplace_back(cells.begin(), cells.end()); }
};

void scenarioF(bool quick) {
    std::printf("\n[F] History representation: naive Cell rows (16 B x 80 cols) vs packed UTF-8 + style runs\n");
    const int lines = quick ? 50000 : 300000;
    TerminalHarness src(80, 24, 0);
    // Realistic mix: mostly default-style text, some colored lines.
    std::mt19937 rng(5);
    std::vector<std::vector<Cell>> sample;
    for (int i = 0; i < 1000; ++i) {
        std::string line = "\x1b[2J\x1b[H";
        if (rng() % 4 == 0) {
            line += "\x1b[1;3" + std::to_string(rng() % 8) + "m";
        }
        line += "log line " + std::to_string(i) + ": the quick brown fox jumps over the lazy dog 0123456789 \x1b[0m";
        src.feed(line);
        const auto& cells = src.term().screen().row(0).cells;
        sample.emplace_back(cells.begin(), cells.end());
    }

    {
        const double before = workingSetMB();
        NaiveScrollback naive;
        Timer timer;
        for (int i = 0; i < lines; ++i) {
            naive.push(sample[static_cast<std::size_t>(i) % sample.size()]);
        }
        std::printf("    naive : %d lines  %.2f s  %.1f MB resident (%.0f bytes/line)\n", lines, timer.wallSeconds(),
                    workingSetMB() - before, (workingSetMB() - before) * 1024 * 1024 / lines);
    }
    {
        ClusterTable clusters;
        Scrollback packed(clusters, static_cast<std::size_t>(lines));
        const double before = workingSetMB();
        Timer timer;
        for (int i = 0; i < lines; ++i) {
            packed.push(sample[static_cast<std::size_t>(i) % sample.size()], false);
        }
        std::printf("    packed: %d lines  %.2f s  %.1f MB resident (%.0f bytes/line, accounted %.1f)\n", lines, timer.wallSeconds(),
                    workingSetMB() - before, (workingSetMB() - before) * 1024 * 1024 / lines,
                    static_cast<double>(packed.memoryBytes()) / lines);
        std::printf("    => at 1,000,000 lines the packed form needs ~%.0f MB; the naive form ~%.0f MB\n",
                    static_cast<double>(packed.memoryBytes()) / lines, 80.0 * sizeof(Cell) * 1e6 / (1024 * 1024));
    }
    std::printf("    sizeof(Cell) = %zu bytes\n", sizeof(Cell));
}

// Phase 13 (rc2 review 2.5): what one history line costs once the default 100,000-line history is full. Private
// bytes of the process before and after filling a fresh Scrollback with 300,000 lines (the last 100,000 kept), divided
// by the lines kept; the chunk bytes are known, so the rest is the line index (LineRef + its container overhead).
double privateMB() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
    return static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
}

void scenarioI(const std::string& shape) {
    // One fill per process (a second fill in the same process reuses the heap the first one freed).
    const bool empty = shape == "empty";
    std::printf("\n[I] History memory per line at a full default history (100,000 lines kept), %s lines\n", empty ? "empty" : "80-column ASCII");
    const std::size_t kept = 100000;
    const int pushed = 300000;  // the history turns over twice
    TerminalHarness src(80, 24, 0);
    src.feed("\x1b[2J\x1b[Hthe quick brown fox jumps over the lazy dog 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklm");
    const std::vector<Cell> cells = empty ? std::vector<Cell>(80, Cell{})
                                          : std::vector<Cell>(src.term().screen().row(0).cells.begin(), src.term().screen().row(0).cells.end());
    ClusterTable clusters;
    const double before = privateMB();
    auto history = std::make_unique<Scrollback>(clusters, kept);
    Timer timer;
    for (int i = 0; i < pushed; ++i) history->push(cells, false);
    const double seconds = timer.wallSeconds();
    const double total = (privateMB() - before) * 1024.0 * 1024.0;
    const double index = static_cast<double>(history->indexBytes());
    const double text = static_cast<double>(history->memoryBytes()) - index;
    std::printf("    %zu lines kept: %.1f bytes/line in total (process private bytes); text chunks %.1f (accounted); line index %.1f "
                "accounted, %.1f measured (total minus text); push %.1f M lines/s\n",
                history->size(), total / kept, text / kept, index / kept, (total - text) / kept, pushed / seconds / 1e6);
}

void scenarioG() {
    std::printf("\n[G] Resize cost with a full screen and 100k-line history\n");
    Terminal t({200, 60, 100000});
    t.feed(plainLines(0, 100000));
    Timer timer;
    int resizes = 0;
    for (int i = 0; i < 200; ++i) {
        t.resize(80 + (i % 7) * 20, 24 + (i % 5) * 9);
        ++resizes;
    }
    std::printf("    %d resizes (reflow of the visible screen): %.1f us each\n", resizes, timer.wallSeconds() / resizes * 1e6);
}

}  // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    bool quick = false;
    std::string only;
    std::string shape = "ascii";  // scenario I (only with --only=I): ascii or empty
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--quick") == 0) {
            quick = true;
        } else if (std::strncmp(argv[i], "--only=", 7) == 0) {
            only = argv[i] + 7;
        } else if (std::strncmp(argv[i], "--shape=", 8) == 0) {
            shape = argv[i] + 8;
        }
    }
    std::printf("SecureTerminal engine benchmarks%s\n", quick ? " (quick mode: reduced sizes)" : "");
    std::printf("sizeof(Cell)=%zu, calibrated cycle rate %.2f GHz\n", sizeof(Cell), cycleHz() / 1e9);

    if (enabled(only, 'A')) scenarioA(quick);
    if (enabled(only, 'B')) scenarioB(quick);
    if (enabled(only, 'C')) scenarioC(quick);
    if (enabled(only, 'D')) scenarioD(quick);
    if (enabled(only, 'E')) scenarioE(quick);
    if (enabled(only, 'F')) scenarioF(quick);
    if (enabled(only, 'G')) scenarioG();
    if (enabled(only, 'H')) scenarioH(quick);
    if (only == "I") scenarioI(shape);
    std::printf("\npeak working set: %.0f MB, main-thread cpu time: %.1f s\n", peakWorkingSetMB(), cpuSeconds());
    return 0;
}

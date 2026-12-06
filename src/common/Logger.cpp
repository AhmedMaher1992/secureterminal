#include "common/Logger.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <system_error>
#include <vector>

#include "common/Redaction.h"

namespace st::log {

namespace {

constexpr std::array<std::string_view, 6> kLevelNames{"TRACE", "DEBUG", "INFO",
                                                      "WARN",  "ERROR", "CRIT"};

std::string timestampUtc() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t t = system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", tm.tm_year + 1900,
                       tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                       static_cast<int>(ms.count()));
}

std::string sanitizeLine(std::string text) {
    // One record per line: prevents log forging through embedded newlines.
    for (char& c : text) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return text;
}

void rotate(const std::filesystem::path& file, int keep) {
    std::error_code ec;
    if (keep <= 0) {
        std::filesystem::remove(file, ec);
        return;
    }
    auto numbered = [&](int n) {
        auto p = file;
        p += "." + std::to_string(n);
        return p;
    };
    std::filesystem::remove(numbered(keep), ec);
    for (int i = keep - 1; i >= 1; --i) {
        std::filesystem::rename(numbered(i), numbered(i + 1), ec);
    }
    std::filesystem::rename(file, numbered(1), ec);
}

}  // namespace

std::string_view toString(Level level) noexcept {
    return kLevelNames[static_cast<std::size_t>(level)];
}

std::optional<Level> parseLevel(std::string_view text) noexcept {
    auto equalsIgnoreCase = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            if ((a[i] | 0x20) != (b[i] | 0x20)) {
                return false;
            }
        }
        return true;
    };
    for (std::size_t i = 0; i < kLevelNames.size(); ++i) {
        if (equalsIgnoreCase(text, kLevelNames[i])) {
            return static_cast<Level>(i);
        }
    }
    if (equalsIgnoreCase(text, "warning")) {
        return Level::Warning;
    }
    if (equalsIgnoreCase(text, "critical")) {
        return Level::Critical;
    }
    return std::nullopt;
}

Logger::~Logger() { stop(); }

bool Logger::start(LoggerOptions options) {
    stop();
    if (!options.file.empty()) {
        // Fail early so callers learn about an unusable log location.
        std::ofstream probe(options.file, std::ios::app);
        if (!probe) {
            return false;
        }
    }
    m_options = std::move(options);
    m_level.store(m_options.level, std::memory_order_relaxed);
    {
        std::lock_guard lock(m_mutex);
        m_running = true;
    }
    m_thread = std::thread([this] { run(); });
    return true;
}

void Logger::stop() noexcept {
    {
        std::lock_guard lock(m_mutex);
        if (!m_running) {
            return;
        }
        m_running = false;
    }
    m_wake.notify_all();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void Logger::log(Level level, std::string_view category, std::string_view message) {
    if (!enabled(level)) {
        return;
    }
    std::string line = std::format("{} {:<5} [{}] {}", timestampUtc(), toString(level), category,
                                   sanitizeLine(redact(message)));
    {
        std::lock_guard lock(m_mutex);
        if (!m_running) {
            return;
        }
        if (m_queue.size() >= m_options.maxQueuedMessages) {
            m_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        m_queue.push_back(std::move(line));
    }
    m_wake.notify_one();
}

void Logger::run() {
    std::ofstream out;
    std::uintmax_t written = 0;
    if (!m_options.file.empty()) {
        out.open(m_options.file, std::ios::app | std::ios::binary);
        std::error_code ec;
        written = std::filesystem::file_size(m_options.file, ec);
        if (ec) {
            written = 0;
        }
    }

    std::vector<std::string> batch;
    for (;;) {
        bool done = false;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this] { return !m_queue.empty() || !m_running; });
            batch.assign(std::make_move_iterator(m_queue.begin()),
                         std::make_move_iterator(m_queue.end()));
            m_queue.clear();
            done = !m_running;
        }

        for (const std::string& line : batch) {
            if (out.is_open()) {
                if (written + line.size() + 1 > m_options.maxFileBytes && written > 0) {
                    out.close();
                    rotate(m_options.file, m_options.rotatedFiles);
                    out.open(m_options.file, std::ios::app | std::ios::binary);
                    written = 0;
                }
                out << line << '\n';
                written += line.size() + 1;
            }
            if (m_options.echoToStderr) {
                std::fprintf(stderr, "%s\n", line.c_str());
            }
        }
        if (out.is_open()) {
            out.flush();
        }
        batch.clear();
        if (done) {
            break;
        }
    }
}

Logger& logger() {
    static Logger instance;
    return instance;
}

}  // namespace st::log

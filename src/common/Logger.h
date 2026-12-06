#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace st::log {

enum class Level : std::uint8_t { Trace, Debug, Info, Warning, Error, Critical };

[[nodiscard]] std::string_view toString(Level level) noexcept;
[[nodiscard]] std::optional<Level> parseLevel(std::string_view text) noexcept;

struct LoggerOptions {
    std::filesystem::path file;                 // empty: no file sink
    Level level = Level::Info;
    std::uintmax_t maxFileBytes = 5U * 1024 * 1024;
    int rotatedFiles = 3;                       // app.log.1 .. app.log.N
    bool echoToStderr = false;
    std::size_t maxQueuedMessages = 8192;
};

/// Thread-safe asynchronous logger.
///
/// Callers only format, redact and enqueue under a short mutex; a single
/// writer thread performs all file I/O, so logging never blocks on the disk.
/// When the queue is full, new messages are dropped (and counted) rather than
/// stalling the caller. Messages are redacted before being queued.
class Logger {
public:
    Logger() = default;
    ~Logger();
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    /// Starts the writer thread. Returns false if the log file cannot be opened.
    bool start(LoggerOptions options);
    /// Flushes pending messages and joins the writer thread. Idempotent.
    void stop() noexcept;

    void setLevel(Level level) noexcept { m_level.store(level, std::memory_order_relaxed); }
    [[nodiscard]] Level level() const noexcept { return m_level.load(std::memory_order_relaxed); }
    [[nodiscard]] bool enabled(Level level) const noexcept { return level >= this->level(); }
    [[nodiscard]] std::uint64_t droppedCount() const noexcept {
        return m_dropped.load(std::memory_order_relaxed);
    }

    void log(Level level, std::string_view category, std::string_view message);

private:
    void run();

    std::atomic<Level> m_level{Level::Info};
    std::atomic<std::uint64_t> m_dropped{0};
    LoggerOptions m_options;

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::string> m_queue;
    bool m_running = false;
    std::thread m_thread;
};

/// Process-wide logger instance (constructed on first use).
[[nodiscard]] Logger& logger();

}  // namespace st::log

// Arguments are only formatted when the level is enabled.
#define ST_LOG(lvl, category, ...)                                              \
    do {                                                                        \
        if (::st::log::logger().enabled(lvl)) {                                 \
            ::st::log::logger().log(lvl, category, std::format(__VA_ARGS__));   \
        }                                                                       \
    } while (false)

#define ST_TRACE(category, ...) ST_LOG(::st::log::Level::Trace, category, __VA_ARGS__)
#define ST_DEBUG(category, ...) ST_LOG(::st::log::Level::Debug, category, __VA_ARGS__)
#define ST_INFO(category, ...) ST_LOG(::st::log::Level::Info, category, __VA_ARGS__)
#define ST_WARN(category, ...) ST_LOG(::st::log::Level::Warning, category, __VA_ARGS__)
#define ST_ERROR(category, ...) ST_LOG(::st::log::Level::Error, category, __VA_ARGS__)
#define ST_CRITICAL(category, ...) ST_LOG(::st::log::Level::Critical, category, __VA_ARGS__)

#pragma once
// Phase 10 part 4: an in-process serial device with Win32 overlapped semantics, driven by the test thread. Reads stay
// pending until data "arrives"; writes can be partial or pending; open can fail like CreateFile (in use, missing,
// unsupported settings); a running port can fail an operation or disappear (unplug).
#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "conn/SerialPort.h"
#include "conn/WinSerialPort.h"

namespace serialtest {

using st::conn::ConnError;
using st::conn::SerialConfig;
using st::conn::SerialPort;

/// State shared by the test and every FakeSerialPort it hands out (one per connection attempt).
struct Line {
    std::mutex mutex;
    std::condition_variable changed;
    // Device -> host bytes waiting to be read.
    std::string rx;
    // Host -> device bytes the port accepted.
    std::string tx;
    // Behaviour.
    std::optional<DWORD> openError;          // a Win32 error for CreateFile (ERROR_ACCESS_DENIED: in use ...)
    std::size_t maxWriteChunk = SIZE_MAX;   // partial writes
    bool writesPend = false;                 // writes complete later (after writeDelay)
    std::chrono::milliseconds writeDelay{5};
    bool unplugged = false;                  // checkPresent fails; pending and new operations fail
    std::optional<DWORD> failNextRead;       // the next read completes with this error
    bool neverCompleteReads = false;         // a read stays pending even when data arrives (cancel test)
    // Observations.
    int opens = 0, closes = 0, cancels = 0, breaks = 0;
    bool dtr = false, rts = false;
    std::optional<SerialConfig> config;
    bool open = false;

    void deviceSends(const std::string& bytes) {
        {
            std::lock_guard l(mutex);
            rx += bytes;
        }
        changed.notify_all();
    }
    void unplug() {
        {
            std::lock_guard l(mutex);
            unplugged = true;
        }
        changed.notify_all();
    }
    void replug() {
        std::lock_guard l(mutex);
        unplugged = false;
        openError.reset();
    }
    std::string written() {
        std::lock_guard l(mutex);
        return tx;
    }
};

class FakeSerialPort final : public SerialPort {
public:
    explicit FakeSerialPort(std::shared_ptr<Line> line) : m_line(std::move(line)) {}

    std::optional<ConnError> open(const SerialConfig& config) override {
        std::lock_guard l(m_line->mutex);
        ++m_line->opens;
        if (m_line->unplugged) return st::conn::WinSerialPort::mapError(ERROR_FILE_NOT_FOUND, config.port, true);
        if (m_line->openError) return st::conn::WinSerialPort::mapError(*m_line->openError, config.port, true);
        m_line->config = config;
        m_line->open = true;
        m_name = config.port;
        return std::nullopt;
    }
    void close() noexcept override {
        std::lock_guard l(m_line->mutex);
        if (m_line->open) ++m_line->closes;
        m_line->open = false;
    }
    Op startRead(char* buffer, std::size_t capacity) override {
        std::lock_guard l(m_line->mutex);
        m_buffer = buffer;
        m_capacity = capacity;
        if (auto e = failure()) return *e;
        if (m_line->rx.empty() || m_line->neverCompleteReads) {
            m_readPending = true;
            return Op{Op::Status::Pending, 0, {}};
        }
        return take();
    }
    Op finishRead() override {
        std::lock_guard l(m_line->mutex);
        m_readPending = false;
        if (auto e = failure()) return *e;
        return take();
    }
    Op startWrite(const char* data, std::size_t size) override {
        std::lock_guard l(m_line->mutex);
        if (m_line->unplugged) return fail(ERROR_BAD_COMMAND);
        const std::size_t n = std::min(size, m_line->maxWriteChunk);
        m_pendingWrite.assign(data, n);
        if (m_line->writesPend) {
            m_writePending = true;
            m_writeDue = std::chrono::steady_clock::now() + m_line->writeDelay;
            return Op{Op::Status::Pending, 0, {}};
        }
        m_line->tx += m_pendingWrite;
        return Op{Op::Status::Done, n, {}};
    }
    Op finishWrite() override {
        std::lock_guard l(m_line->mutex);
        m_writePending = false;
        if (m_line->unplugged) return fail(ERROR_BAD_COMMAND);
        m_line->tx += m_pendingWrite;
        return Op{Op::Status::Done, m_pendingWrite.size(), {}};
    }
    Ready wait(bool readPending, bool writePending, std::chrono::milliseconds timeout) override {
        std::unique_lock l(m_line->mutex);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        Ready r;
        for (;;) {
            r.woken = m_wake;
            r.read = readPending && m_readPending && !m_line->neverCompleteReads &&
                     (!m_line->rx.empty() || m_line->unplugged || m_line->failNextRead.has_value());
            r.write = writePending && m_writePending && (std::chrono::steady_clock::now() >= m_writeDue || m_line->unplugged);
            if (r.woken || r.read || r.write || std::chrono::steady_clock::now() >= deadline) break;
            const auto until = writePending && m_writePending ? std::min(deadline, m_writeDue) : deadline;
            m_line->changed.wait_until(l, until);
        }
        m_wake = false;
        return r;
    }
    void cancelAll() noexcept override {
        std::lock_guard l(m_line->mutex);
        ++m_line->cancels;
        m_readPending = false;
        m_writePending = false;
    }
    void wake() noexcept override {
        {
            std::lock_guard l(m_line->mutex);
            m_wake = true;
        }
        m_line->changed.notify_all();
    }
    std::optional<ConnError> setLines(bool dtr, bool rts) override {
        std::lock_guard l(m_line->mutex);
        if (m_line->unplugged) return st::conn::WinSerialPort::mapError(ERROR_BAD_COMMAND, m_name, false);
        m_line->dtr = dtr;
        m_line->rts = rts;
        return std::nullopt;
    }
    std::optional<ConnError> sendBreak(std::chrono::milliseconds) override {
        std::lock_guard l(m_line->mutex);
        ++m_line->breaks;
        return std::nullopt;
    }
    std::optional<ModemLines> modemLines() override { return ModemLines{true, true, false, true}; }
    std::optional<ConnError> checkPresent() override {
        std::lock_guard l(m_line->mutex);
        if (m_line->unplugged) return st::conn::WinSerialPort::mapError(ERROR_BAD_COMMAND, m_name, false);
        return std::nullopt;
    }

private:
    // Caller holds the mutex.
    std::optional<Op> failure() {
        if (m_line->unplugged) return fail(ERROR_DEVICE_REMOVED);
        if (m_line->failNextRead) {
            const DWORD code = *m_line->failNextRead;
            m_line->failNextRead.reset();
            return fail(code);
        }
        return std::nullopt;
    }
    Op fail(DWORD code) { return Op{Op::Status::Failed, 0, st::conn::WinSerialPort::mapError(code, m_name, false)}; }
    Op take() {
        const std::size_t n = std::min(m_capacity, m_line->rx.size());
        std::memcpy(m_buffer, m_line->rx.data(), n);
        m_line->rx.erase(0, n);
        return Op{Op::Status::Done, n, {}};
    }

    std::shared_ptr<Line> m_line;
    std::string m_name = "COM?";
    char* m_buffer = nullptr;
    std::size_t m_capacity = 0;
    bool m_readPending = false;
    bool m_writePending = false;
    std::string m_pendingWrite;
    std::chrono::steady_clock::time_point m_writeDue{};
    bool m_wake = false;
};

}  // namespace serialtest

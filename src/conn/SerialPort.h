#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>

#include "conn/ConnConfig.h"
#include "conn/StreamDevice.h"

namespace st::conn {

/// The serial device behind an interface (Phase 10): the Win32 implementation uses overlapped I/O on \\.\COMn; tests use
/// an in-process double with the same semantics (operations may complete at once or stay pending, writes may be
/// partial, the device can fail or disappear). Every call is made on the transport's worker thread except wake().
class SerialPort {
public:
    /// Result of starting or finishing an operation.
    struct Op {
        enum class Status { Done, Pending, Failed };
        Status status = Status::Done;
        std::size_t bytes = 0;
        ConnError error;  // Failed
    };
    struct Ready {
        bool read = false;   // the pending read completed
        bool write = false;  // the pending write completed
        bool woken = false;
    };
    struct ModemLines {
        bool cts = false, dsr = false, ring = false, dcd = false;
    };

    virtual ~SerialPort() = default;

    /// Opens and configures the port. Errors: the port does not exist, is in use, or rejects the settings.
    [[nodiscard]] virtual std::optional<ConnError> open(const SerialConfig& config) = 0;
    virtual void close() noexcept = 0;

    /// Starts a read into `buffer` (which must stay valid until it is finished). At most one read is pending.
    [[nodiscard]] virtual Op startRead(char* buffer, std::size_t capacity) = 0;
    [[nodiscard]] virtual Op finishRead() = 0;
    /// Starts a write of `data` (valid until finished). At most one write is pending. May complete partially.
    [[nodiscard]] virtual Op startWrite(const char* data, std::size_t size) = 0;
    [[nodiscard]] virtual Op finishWrite() = 0;
    /// Waits for the pending operations or a wake-up.
    [[nodiscard]] virtual Ready wait(bool readPending, bool writePending, std::chrono::milliseconds timeout) = 0;
    /// Cancels pending operations and waits for them to end (bounded).
    virtual void cancelAll() noexcept = 0;
    /// Any thread.
    virtual void wake() noexcept = 0;

    [[nodiscard]] virtual std::optional<ConnError> setLines(bool dtr, bool rts) = 0;
    [[nodiscard]] virtual std::optional<ConnError> sendBreak(std::chrono::milliseconds duration) = 0;
    [[nodiscard]] virtual std::optional<ModemLines> modemLines() = 0;
    /// Detects a device that disappeared without failing a pending operation yet (USB adapter unplugged while idle).
    [[nodiscard]] virtual std::optional<ConnError> checkPresent() = 0;
};

}  // namespace st::conn

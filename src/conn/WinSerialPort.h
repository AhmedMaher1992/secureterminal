#pragma once

#include <atomic>

#include "conn/SerialPort.h"

namespace st::conn {

/// Win32 COM port with overlapped I/O (Phase 10). Only "COM<n>" names are accepted; the path opened is \\.\COM<n>.
/// Reads return as soon as at least one byte is available (ReadIntervalTimeout = ReadTotalTimeoutMultiplier = MAXDWORD).
class WinSerialPort final : public SerialPort {
public:
    WinSerialPort();
    ~WinSerialPort() override;
    WinSerialPort(const WinSerialPort&) = delete;
    WinSerialPort& operator=(const WinSerialPort&) = delete;

    [[nodiscard]] std::optional<ConnError> open(const SerialConfig& config) override;
    void close() noexcept override;
    [[nodiscard]] Op startRead(char* buffer, std::size_t capacity) override;
    [[nodiscard]] Op finishRead() override;
    [[nodiscard]] Op startWrite(const char* data, std::size_t size) override;
    [[nodiscard]] Op finishWrite() override;
    [[nodiscard]] Ready wait(bool readPending, bool writePending, std::chrono::milliseconds timeout) override;
    void cancelAll() noexcept override;
    void wake() noexcept override;
    [[nodiscard]] std::optional<ConnError> setLines(bool dtr, bool rts) override;
    [[nodiscard]] std::optional<ConnError> sendBreak(std::chrono::milliseconds duration) override;
    [[nodiscard]] std::optional<ModemLines> modemLines() override;
    [[nodiscard]] std::optional<ConnError> checkPresent() override;

    /// Maps a Win32 error of an open or I/O call to the connection error model (exposed for tests).
    [[nodiscard]] static ConnError mapError(unsigned long code, const std::string& port, bool opening);

private:
    void* m_handle;  // HANDLE
    void* m_readEvent;
    void* m_writeEvent;
    void* m_wakeEvent;
    struct Overlapped;
    Overlapped* m_readOv;
    Overlapped* m_writeOv;
    std::string m_name;
    bool m_readPending = false;
    bool m_writePending = false;
};

}  // namespace st::conn

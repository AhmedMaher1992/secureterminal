#pragma once

#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "conn/SerialPort.h"
#include "conn/StreamDevice.h"

namespace st::conn {

/// Requests from the GUI thread for the serial line (DTR/RTS changes, break) and the modem lines seen by the worker.
/// Shared by SerialTransport and the SerialDevice of the current connection; everything is guarded by `mutex`.
struct SerialControl {
    std::mutex mutex;
    std::optional<bool> dtr;
    std::optional<bool> rts;
    std::optional<std::chrono::milliseconds> breakFor;
    // Reported by the worker.
    bool dtrState = false;
    bool rtsState = false;
    std::optional<SerialPort::ModemLines> modem;
};

/// StreamDevice over a SerialPort: keeps one overlapped read pending while reading is wanted, owns the bytes of an
/// accepted write until the port has taken all of them (partial completions are continued), applies DTR/RTS/break
/// requests between operations and checks once a second that the device is still present.
class SerialDevice final : public StreamDevice {
public:
    static constexpr std::size_t kReadBuffer = 16 * 1024;
    static constexpr std::size_t kWriteChunk = 16 * 1024;
    static constexpr std::chrono::milliseconds kPresenceInterval{1000};

    SerialDevice(std::unique_ptr<SerialPort> port, SerialConfig config, std::shared_ptr<SerialControl> control);
    ~SerialDevice() override;

    [[nodiscard]] std::optional<ConnError> open(std::stop_token stop) override;
    [[nodiscard]] Events wait(bool wantRead, bool wantWrite, std::chrono::milliseconds timeout) override;
    [[nodiscard]] std::size_t read(char* buffer, std::size_t capacity, Io& status, ConnError& error) override;
    [[nodiscard]] std::size_t write(const char* data, std::size_t size, Io& status, ConnError& error) override;
    void wake() noexcept override;
    void close() noexcept override;
    [[nodiscard]] std::optional<ConnError> service() override;

private:
    void startRead();
    void continueWrite();

    std::unique_ptr<SerialPort> m_port;
    SerialConfig m_config;
    std::shared_ptr<SerialControl> m_control;
    bool m_open = false;

    std::vector<char> m_readBuffer;
    bool m_readPending = false;
    std::string m_readData;
    std::size_t m_readOffset = 0;
    std::optional<ConnError> m_readError;

    std::string m_writeData;  // accepted bytes the port has not taken yet
    bool m_writePending = false;
    std::optional<ConnError> m_writeError;

    std::chrono::steady_clock::time_point m_lastPresence{};
};

}  // namespace st::conn

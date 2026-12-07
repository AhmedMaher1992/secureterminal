#pragma once

#include <functional>
#include <memory>

#include "conn/ConnConfig.h"
#include "conn/SerialDevice.h"
#include "conn/StreamTransport.h"

namespace st::conn {

/// A serial (COM) port as a terminal transport (Phase 10). The device is the Win32 port by default; tests inject a
/// double through the factory. DTR/RTS and break are requests applied by the worker between I/O operations.
class SerialTransport final : public StreamTransport {
    Q_OBJECT
public:
    using PortFactory = std::function<std::unique_ptr<SerialPort>()>;

    explicit SerialTransport(SerialConfig config, PortFactory factory = {}, QObject* parent = nullptr);
    [[nodiscard]] QString displayTarget() const override;
    [[nodiscard]] const SerialConfig& config() const noexcept { return m_config; }

    void setDtr(bool on);
    void setRts(bool on);  // ignored under RTS/CTS flow control
    void sendBreak(std::chrono::milliseconds duration = std::chrono::milliseconds(250));
    [[nodiscard]] bool dtr() const;
    [[nodiscard]] bool rts() const;
    [[nodiscard]] std::optional<SerialPort::ModemLines> modemLines() const;

protected:
    [[nodiscard]] std::unique_ptr<StreamDevice> createDevice() override;
    [[nodiscard]] std::unique_ptr<StreamCodec> createCodec() override;

private:
    SerialConfig m_config;
    PortFactory m_factory;
    std::shared_ptr<SerialControl> m_control = std::make_shared<SerialControl>();
};

}  // namespace st::conn

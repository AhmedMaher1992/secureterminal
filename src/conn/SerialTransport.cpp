#include "conn/SerialTransport.h"

#include "conn/RawTcpTransport.h"
#include "conn/WinSerialPort.h"

namespace st::conn {

SerialTransport::SerialTransport(SerialConfig config, PortFactory factory, QObject* parent)
    : StreamTransport(parent), m_config(std::move(config)), m_factory(std::move(factory)) {
    if (!m_factory) m_factory = [] { return std::make_unique<WinSerialPort>(); };
    m_control->dtrState = m_config.dtr;
    m_control->rtsState = m_config.rts;
}

QString SerialTransport::displayTarget() const { return QString::fromStdString(displaySerial(m_config)); }

std::unique_ptr<StreamDevice> SerialTransport::createDevice() { return std::make_unique<SerialDevice>(m_factory(), m_config, m_control); }

std::unique_ptr<StreamCodec> SerialTransport::createCodec() { return std::make_unique<RawCodec>(m_config.line); }

void SerialTransport::setDtr(bool on) {
    {
        std::lock_guard lock(m_control->mutex);
        m_control->dtr = on;
    }
    wakeWorker();
}

void SerialTransport::setRts(bool on) {
    {
        std::lock_guard lock(m_control->mutex);
        m_control->rts = on;
    }
    wakeWorker();
}

void SerialTransport::sendBreak(std::chrono::milliseconds duration) {
    {
        std::lock_guard lock(m_control->mutex);
        m_control->breakFor = duration;
    }
    wakeWorker();
}

bool SerialTransport::dtr() const {
    std::lock_guard lock(m_control->mutex);
    return m_control->dtr.value_or(m_control->dtrState);
}

bool SerialTransport::rts() const {
    std::lock_guard lock(m_control->mutex);
    return m_control->rts.value_or(m_control->rtsState);
}

std::optional<SerialPort::ModemLines> SerialTransport::modemLines() const {
    std::lock_guard lock(m_control->mutex);
    return m_control->modem;
}

}  // namespace st::conn

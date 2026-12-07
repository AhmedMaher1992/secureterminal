#include "conn/SerialDevice.h"

#include <algorithm>
#include <cstring>

namespace st::conn {

SerialDevice::SerialDevice(std::unique_ptr<SerialPort> port, SerialConfig config, std::shared_ptr<SerialControl> control)
    : m_port(std::move(port)), m_config(std::move(config)), m_control(std::move(control)), m_readBuffer(kReadBuffer) {}

SerialDevice::~SerialDevice() { close(); }

std::optional<ConnError> SerialDevice::open(std::stop_token stop) {
    if (stop.stop_requested()) return std::nullopt;
    if (auto e = m_port->open(m_config)) return e;
    m_open = true;
    // RTS is driven by the driver under RTS/CTS flow control; otherwise both lines start as configured.
    if (auto e = m_port->setLines(m_config.dtr, m_config.flowControl == FlowControl::RtsCts ? true : m_config.rts)) return e;
    {
        std::lock_guard lock(m_control->mutex);
        m_control->dtrState = m_config.dtr;
        m_control->rtsState = m_config.flowControl == FlowControl::RtsCts ? true : m_config.rts;
    }
    m_lastPresence = std::chrono::steady_clock::now();
    return std::nullopt;
}

void SerialDevice::startRead() {
    if (m_readPending || m_readError || m_readOffset < m_readData.size()) return;
    const SerialPort::Op op = m_port->startRead(m_readBuffer.data(), m_readBuffer.size());
    switch (op.status) {
        case SerialPort::Op::Status::Done:
            m_readData.assign(m_readBuffer.data(), op.bytes);
            m_readOffset = 0;
            break;
        case SerialPort::Op::Status::Pending: m_readPending = true; break;
        case SerialPort::Op::Status::Failed: m_readError = op.error; break;
    }
}

void SerialDevice::continueWrite() {
    while (!m_writePending && !m_writeError && !m_writeData.empty()) {
        const std::size_t chunk = std::min(m_writeData.size(), kWriteChunk);
        const SerialPort::Op op = m_port->startWrite(m_writeData.data(), chunk);
        if (op.status == SerialPort::Op::Status::Failed) {
            m_writeError = op.error;
            return;
        }
        if (op.status == SerialPort::Op::Status::Pending) {
            m_writePending = true;
            return;
        }
        if (op.bytes == 0) return;  // the driver took nothing (flow control): try again on the next turn
        m_writeData.erase(0, op.bytes);
    }
}

StreamDevice::Events SerialDevice::wait(bool wantRead, bool wantWrite, std::chrono::milliseconds timeout) {
    (void)wantWrite;
    Events ev;
    if (wantRead) startRead();
    continueWrite();
    const bool haveData = m_readOffset < m_readData.size() || m_readError.has_value();
    if (!(wantRead && haveData)) {
        // A write still owned by us is continued here; the caller sees "writable" only once everything was taken.
        const SerialPort::Ready ready = m_port->wait(m_readPending && wantRead, m_writePending, haveData ? std::chrono::milliseconds(0) : timeout);
        ev.woken = ready.woken;
        if (ready.read && m_readPending) {
            m_readPending = false;
            const SerialPort::Op op = m_port->finishRead();
            if (op.status == SerialPort::Op::Status::Failed) {
                m_readError = op.error;
            } else if (op.status == SerialPort::Op::Status::Done) {
                m_readData.assign(m_readBuffer.data(), op.bytes);
                m_readOffset = 0;
            }
        }
        if (ready.write && m_writePending) {
            m_writePending = false;
            const SerialPort::Op op = m_port->finishWrite();
            if (op.status == SerialPort::Op::Status::Failed) {
                m_writeError = op.error;
            } else if (op.status == SerialPort::Op::Status::Done) {
                m_writeData.erase(0, std::min(op.bytes, m_writeData.size()));  // a partial write continues next turn
            }
            continueWrite();
        }
    }
    ev.readable = wantRead && (m_readOffset < m_readData.size() || m_readError.has_value());
    ev.writable = m_writeData.empty() && !m_writePending;
    return ev;
}

std::size_t SerialDevice::read(char* buffer, std::size_t capacity, Io& status, ConnError& error) {
    if (m_readOffset < m_readData.size()) {
        const std::size_t n = std::min(capacity, m_readData.size() - m_readOffset);
        std::memcpy(buffer, m_readData.data() + m_readOffset, n);
        m_readOffset += n;
        status = Io::Ok;
        return n;
    }
    if (m_readError) {
        status = Io::Error;
        error = *m_readError;
        return 0;
    }
    status = Io::WouldBlock;
    return 0;
}

std::size_t SerialDevice::write(const char* data, std::size_t size, Io& status, ConnError& error) {
    if (m_writeError) {
        status = Io::Error;
        error = *m_writeError;
        return 0;
    }
    if (!m_writeData.empty() || m_writePending) {
        status = Io::WouldBlock;  // one batch at a time: the transport keeps the rest (flow control reaches the terminal)
        return 0;
    }
    const std::size_t n = std::min(size, kWriteChunk);
    m_writeData.assign(data, n);
    continueWrite();
    if (m_writeError) {
        status = Io::Error;
        error = *m_writeError;
        return 0;
    }
    status = Io::Ok;
    return n;
}

std::optional<ConnError> SerialDevice::service() {
    if (m_writeError) return m_writeError;
    std::optional<bool> dtr, rts;
    std::optional<std::chrono::milliseconds> breakFor;
    {
        std::lock_guard lock(m_control->mutex);
        dtr.swap(m_control->dtr);
        rts.swap(m_control->rts);
        breakFor.swap(m_control->breakFor);
    }
    if (dtr || rts) {
        bool d = false, r = false;
        {
            std::lock_guard lock(m_control->mutex);
            d = dtr.value_or(m_control->dtrState);
            r = rts.value_or(m_control->rtsState);
        }
        if (m_config.flowControl == FlowControl::RtsCts) r = true;  // the driver owns RTS
        if (auto e = m_port->setLines(d, r)) return e;
        std::lock_guard lock(m_control->mutex);
        m_control->dtrState = d;
        m_control->rtsState = r;
    }
    if (breakFor) {
        if (auto e = m_port->sendBreak(*breakFor)) return e;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - m_lastPresence >= kPresenceInterval) {
        m_lastPresence = now;
        if (auto e = m_port->checkPresent()) return e;
        auto lines = m_port->modemLines();
        std::lock_guard lock(m_control->mutex);
        m_control->modem = lines;
    }
    return std::nullopt;
}

void SerialDevice::wake() noexcept { m_port->wake(); }

void SerialDevice::close() noexcept {
    if (!m_open) return;
    m_open = false;
    m_port->cancelAll();
    m_port->close();
}

}  // namespace st::conn

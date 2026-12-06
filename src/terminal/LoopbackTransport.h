#pragma once

#include <QByteArray>

#include "terminal/TerminalTransport.h"

namespace st::terminal {

// Transport used by the harness and the demo window: it has no remote end.
// Whatever the user types is echoed back to the terminal, with control
// characters shown in caret notation, so keyboard input and escape sequences
// can be observed without SSH.
class LoopbackTransport : public TerminalTransport {
    Q_OBJECT
public:
    using TerminalTransport::TerminalTransport;

    void open() override;
    void close() override;
    void write(const QByteArray& data) override;
    void resize(TerminalSize size) override { m_size = size; }
    [[nodiscard]] TransportState state() const override { return m_state; }
    [[nodiscard]] TerminalSize size() const noexcept { return m_size; }

private:
    void setState(TransportState state);

    TransportState m_state = TransportState::Closed;
    TerminalSize m_size;
};

}  // namespace st::terminal

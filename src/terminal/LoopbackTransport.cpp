#include "terminal/LoopbackTransport.h"

namespace st::terminal {

void LoopbackTransport::setState(TransportState state) {
    if (m_state != state) {
        m_state = state;
        emit stateChanged(state);
    }
}

void LoopbackTransport::open() { setState(TransportState::Open); }

void LoopbackTransport::close() { setState(TransportState::Closed); }

void LoopbackTransport::write(const QByteArray& data) {
    if (m_state != TransportState::Open) {
        return;
    }
    QByteArray echo;
    for (const char ch : data) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == '\r') {
            echo += "\r\n";
        } else if (c == 0x7F) {
            echo += "\b \b";
        } else if (c == '\t') {
            echo += '\t';
        } else if (c < 0x20) {
            echo += '^';
            echo += static_cast<char>(c + 0x40);
        } else {
            echo += ch;
        }
    }
    emit dataReceived(echo);
}

}  // namespace st::terminal

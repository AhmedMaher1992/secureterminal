#include "terminal/TerminalTransport.h"

namespace st::terminal {

std::string_view toString(TransportState state) noexcept {
    switch (state) {
        case TransportState::Closed: return "closed";
        case TransportState::Connecting: return "connecting";
        case TransportState::Open: return "open";
        case TransportState::Closing: return "closing";
        case TransportState::Failed: return "failed";
    }
    return "unknown";
}

}  // namespace st::terminal

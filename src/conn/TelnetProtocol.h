#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace st::conn::telnet {

// RFC 854 commands.
inline constexpr std::uint8_t SE = 240, NOP = 241, DM = 242, BRK = 243, IP = 244, AO = 245, AYT = 246, EC = 247, EL = 248,
                              GA = 249, SB = 250, WILL = 251, WONT = 252, DO = 253, DONT = 254, IAC = 255;

/// The Telnet protocol between the terminal and the network, as a pure state machine (no I/O, no Qt): bytes from the
/// server go in, terminal data and protocol replies come out. The same object handles bytes typed in the terminal
/// (IAC doubling, CR rules).
class TelnetProtocol {
public:
    TelnetProtocol();

    /// Bytes from the server -> data for the terminal and replies for the server.
    void receive(std::string_view in, std::string& terminal, std::string& reply);
    /// Bytes typed or pasted in the terminal -> bytes for the server.
    void send(std::string_view typed, std::string& out);

    /// True when the server does not echo, so the client must echo typed text itself (RFC 854 default).
    [[nodiscard]] bool localEcho() const noexcept { return true; }

    struct Stats {
        std::uint64_t commands = 0;
        std::uint64_t refused = 0;
        std::uint64_t subnegotiationBytesDropped = 0;
    };
    [[nodiscard]] const Stats& stats() const noexcept { return m_stats; }

    static constexpr std::size_t kMaxSubnegotiation = 1024;

private:
    enum class State { Data, Iac, Will, Wont, Do, Dont, Sb, SbIac, Cr };
    void command(std::uint8_t verb, std::uint8_t option, std::string& reply);

    State m_state = State::Data;
    std::string m_sb;
    Stats m_stats;
    bool m_lastSentCr = false;
};

}  // namespace st::conn::telnet

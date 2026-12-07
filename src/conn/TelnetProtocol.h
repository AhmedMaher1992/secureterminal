#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace st::conn::telnet {

// RFC 854 commands.
inline constexpr std::uint8_t SE = 240, NOP = 241, DM = 242, BRK = 243, IP = 244, AO = 245, AYT = 246, EC = 247, EL = 248,
                              GA = 249, SB = 250, WILL = 251, WONT = 252, DO = 253, DONT = 254, IAC = 255;
// Options handled here.
inline constexpr std::uint8_t OPT_BINARY = 0, OPT_ECHO = 1, OPT_SGA = 3, OPT_TTYPE = 24, OPT_NAWS = 31, OPT_NEW_ENVIRON = 39;
// Subnegotiation verbs (TTYPE, NEW-ENVIRON).
inline constexpr std::uint8_t SB_IS = 0, SB_SEND = 1;

/// Which side of an option: "us" is enabled with WILL (we perform it), "him" with DO (the server performs it).
enum class Side { Us, Him };

struct Settings {
    std::string terminalType = "xterm-256color";  // the TTYPE answer
    bool allowNewEnviron = false;  // NEW-ENVIRON is refused unless this is set (it would only ever send an empty list)
};

/// The Telnet protocol (RFC 854/855) between the terminal and the network, as a pure state machine (no I/O, no Qt):
/// bytes from the server go in, terminal data and protocol replies come out; typed bytes go out with IAC doubled.
///
/// Option negotiation follows the Q method of RFC 1143, per option and side, which never acknowledges a state the
/// option is already in, so two correct peers cannot loop. Accepted from the server (DO): ECHO, SGA, BINARY. Offered
/// and accepted for us (WILL): NAWS, TTYPE, SGA, BINARY. NEW-ENVIRON is refused unless allowed; every other option is
/// refused. Against a hostile peer that keeps toggling an option, an option is frozen (no further replies) after
/// kMaxChangesPerOption state changes. Subnegotiations are bounded to kMaxSubnegotiation bytes; longer ones are dropped.
class TelnetProtocol {
public:
    static constexpr std::size_t kMaxSubnegotiation = 1024;
    static constexpr int kMaxChangesPerOption = 32;

    explicit TelnetProtocol(Settings settings = {});

    /// The requests sent when the connection opens: DO SGA, DO ECHO, WILL NAWS, WILL TTYPE.
    void start(std::string& reply);
    /// Bytes from the server -> data for the terminal and replies for the server.
    void receive(std::string_view in, std::string& terminal, std::string& reply);
    /// Bytes typed or pasted in the terminal -> bytes for the server.
    void send(std::string_view typed, std::string& out);
    /// File-transfer bytes -> bytes for the server: no end-of-line mapping; IAC is doubled and, unless our side
    /// transmits in BINARY mode, a CR is sent as CR NUL so that the server delivers exactly the bytes given.
    void sendBinary(std::string_view data, std::string& out);
    /// The terminal size; sent as NAWS when that option is enabled (now, or once it becomes enabled).
    void setWindowSize(int columns, int rows, std::string& reply);

    /// True when the server does not echo, so the client must echo typed text itself (RFC 854 default).
    [[nodiscard]] bool localEcho() const noexcept { return !enabled(Side::Him, OPT_ECHO); }
    [[nodiscard]] bool enabled(Side side, std::uint8_t option) const noexcept;
    [[nodiscard]] bool frozen(std::uint8_t option) const noexcept { return m_opt[option].frozen; }

    struct Stats {
        std::uint64_t commands = 0;        // negotiation and other commands received
        std::uint64_t refused = 0;         // requests answered with DONT / WONT
        std::uint64_t loopsPrevented = 0;  // negotiation ignored because the option was frozen
        std::uint64_t subnegotiations = 0;
        std::uint64_t subnegotiationBytesDropped = 0;
        std::uint64_t nawsSent = 0;
        std::uint64_t ttypeSent = 0;
    };
    [[nodiscard]] const Stats& stats() const noexcept { return m_stats; }

private:
    enum class Q : std::uint8_t { No, Yes, WantNo, WantYes };
    struct Option {
        Q us = Q::No;
        Q him = Q::No;
        bool usOpposite = false;   // RFC 1143 queue bit
        bool himOpposite = false;
        int changes = 0;
        bool frozen = false;
    };
    enum class State { Data, Iac, Will, Wont, Do, Dont, Sb, SbIac, Cr };

    [[nodiscard]] bool acceptsUs(std::uint8_t option) const noexcept;
    [[nodiscard]] bool acceptsHim(std::uint8_t option) const noexcept;
    void negotiate(std::uint8_t verb, std::uint8_t option, std::string& reply);
    void request(Side side, std::uint8_t option, bool enable, std::string& reply);
    void changed(Side side, std::uint8_t option, bool on, std::string& reply);
    void subnegotiation(std::string& reply);
    void sendNaws(std::string& reply);
    static void command(std::string& out, std::uint8_t verb, std::uint8_t option);

    Settings m_settings;
    std::array<Option, 256> m_opt{};
    State m_state = State::Data;
    std::string m_sb;
    bool m_sbOverflow = false;
    bool m_lastSentCr = false;
    int m_columns = 80;
    int m_rows = 24;
    Stats m_stats;
};

}  // namespace st::conn::telnet

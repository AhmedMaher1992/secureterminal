#pragma once

// Runtime configuration of the Phase 10 connection types (Telnet, raw TCP, serial). Plain values, no secrets, no Qt:
// SessionLauncher builds them from saved sessions, Quick Connect builds them directly.

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace st::conn {

/// What the Enter key (a CR from the terminal) is sent as.
enum class NewlineMode { Cr, CrLf, Lf };

/// Byte mapping between the terminal and a raw byte stream (raw TCP, serial). Telnet does its own (RFC 854 CR rules).
struct LineOptions {
    bool localEcho = false;          // show typed bytes locally (the peer does not echo)
    NewlineMode sendNewline = NewlineMode::Cr;
    bool receiveLfAsCrLf = false;    // a bare LF from the peer also returns the cursor to column 0
};

struct TcpEndpoint {
    std::string host;  // name or IPv4/IPv6 literal (no brackets)
    std::uint16_t port = 0;
    std::chrono::milliseconds connectTimeout{15000};  // DNS + connect, in total
};

struct TelnetConfig {
    TcpEndpoint endpoint;
    std::string terminalType = "xterm-256color";  // TTYPE answer (upper-cased on the wire as RFC 1091 suggests)
};

struct RawTcpConfig {
    TcpEndpoint endpoint;
    LineOptions line;
};

enum class Parity { None, Odd, Even, Mark, Space };
enum class StopBits { One, OnePointFive, Two };
enum class FlowControl { None, RtsCts, XonXoff };

struct SerialConfig {
    std::string port;  // "COM3" (validated: COM1..COM256 only)
    std::uint32_t baudRate = 9600;
    int dataBits = 8;
    Parity parity = Parity::None;
    StopBits stopBits = StopBits::One;
    FlowControl flowControl = FlowControl::None;
    bool dtr = true;
    bool rts = true;
    LineOptions line;
};

/// "host:port" with brackets around IPv6 literals.
[[nodiscard]] std::string displayEndpoint(const TcpEndpoint& endpoint);
/// "COM3 9600 8N1".
[[nodiscard]] std::string displaySerial(const SerialConfig& config);
/// nullopt when valid, else a sentence for the user.
[[nodiscard]] std::optional<std::string> validate(const TcpEndpoint& endpoint);
[[nodiscard]] std::optional<std::string> validate(const SerialConfig& config);
/// "COM1".."COM256" (case-insensitive). The device path opened is always \\.\COMn built from this name.
[[nodiscard]] bool isValidComPortName(const std::string& name);

}  // namespace st::conn

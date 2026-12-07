#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "ssh/SshTypes.h"

namespace st::conn {

/// Errors use the connection error model shared with SSH (`st::ssh::SshError`): the reconnect policy classifies them
/// the same way for every transport (network and device failures are retried; configuration problems are not).
using ConnError = st::ssh::SshError;
using ConnErrorKind = st::ssh::SshErrorKind;

/// A byte stream the StreamTransport worker drives: a TCP socket or a serial port. Every call except wake() and
/// interrupt() is made on the worker thread.
class StreamDevice {
public:
    struct Events {
        bool readable = false;  // data, end of stream or an error is waiting
        bool writable = false;
        bool woken = false;
    };
    enum class Io { Ok, WouldBlock, Closed, Error };

    virtual ~StreamDevice() = default;

    /// Connects or opens. Must return promptly (well under a second) once `stop` is requested.
    [[nodiscard]] virtual std::optional<ConnError> open(std::stop_token stop) = 0;
    /// Waits until readable (if wantRead), writable (if wantWrite), woken or the timeout.
    [[nodiscard]] virtual Events wait(bool wantRead, bool wantWrite, std::chrono::milliseconds timeout) = 0;
    /// Non-blocking. Returns the bytes read (> 0) with Io::Ok; otherwise 0 and the status (Closed: orderly end).
    [[nodiscard]] virtual std::size_t read(char* buffer, std::size_t capacity, Io& status, ConnError& error) = 0;
    /// Non-blocking, may be partial.
    [[nodiscard]] virtual std::size_t write(const char* data, std::size_t size, Io& status, ConnError& error) = 0;
    /// Any thread: make a concurrent or later wait() return.
    virtual void wake() noexcept = 0;
    /// Any thread: abort whatever open() or the I/O is blocked in (the stop is already requested).
    virtual void interrupt() noexcept { wake(); }
    /// Releases the device (the worker's last call).
    virtual void close() noexcept = 0;
    /// Called once per loop turn: apply pending out-of-band requests (serial: DTR/RTS, break). Returns an error
    /// when the device is gone.
    [[nodiscard]] virtual std::optional<ConnError> service() { return std::nullopt; }
};

/// Protocol processing between the terminal and the device, on the worker thread. Raw streams map line ends; Telnet
/// negotiates options. A codec is created per connection.
class StreamCodec {
public:
    virtual ~StreamCodec() = default;
    /// Bytes to send right after the connection opened.
    virtual void opened(std::string& toPeer) { (void)toPeer; }
    /// Bytes from the peer: data for the terminal and protocol replies.
    virtual void fromPeer(std::string_view data, std::string& toTerminal, std::string& toPeer) = 0;
    /// Bytes typed or pasted in the terminal.
    virtual void fromTerminal(std::string_view data, std::string& toPeer) = 0;
    /// File-transfer bytes: no newline mapping (Telnet still doubles IAC).
    virtual void fromTerminalBinary(std::string_view data, std::string& toPeer) { toPeer.append(data); }
    /// Received bytes during a file transfer: no line mapping (protocol decoding still applies).
    virtual void fromPeerBinary(std::string_view data, std::string& toTerminal, std::string& toPeer) { fromPeer(data, toTerminal, toPeer); }
    /// The terminal size changed (Telnet: NAWS).
    virtual void resized(int columns, int rows, std::string& toPeer) {
        (void)columns;
        (void)rows;
        (void)toPeer;
    }
    /// Thread-safe snapshot: whether typed input should also be shown locally (Telnet: the server does not echo).
    [[nodiscard]] virtual bool wantsLocalEcho() const noexcept { return false; }
};

}  // namespace st::conn

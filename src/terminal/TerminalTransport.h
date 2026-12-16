#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <string_view>

#include "terminal/TerminalTypes.h"

namespace st::terminal {

enum class TransportState { Closed, Connecting, Open, Closing, Failed };

[[nodiscard]] std::string_view toString(TransportState state) noexcept;

/// Byte-stream boundary between the terminal engine and a data source
/// (SSH channel, ConPTY, Telnet, serial port, test fake).
///
/// The terminal engine depends only on this interface. Implementations live
/// on the thread that owns them, report results via signals, and must never
/// block the caller of open()/write()/resize().
class TerminalTransport : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    virtual void open() = 0;
    virtual void close() = 0;
    virtual void write(const QByteArray& data) = 0;
    virtual void resize(TerminalSize size) = 0;
    [[nodiscard]] virtual TransportState state() const = 0;

    // True while the transport is connecting or connected.
    [[nodiscard]] virtual bool isRunning() const {
        return state() == TransportState::Open || state() == TransportState::Connecting;
    }

    /// Flow control. The session calls this with `true` when its parse backlog is
    /// large and with `false` once it has drained. A transport should stop
    /// reading from its source while paused so that a fast producer is slowed
    /// down (by a full pipe/socket) instead of exhausting memory. The default
    /// ignores it, which is correct for transports with no producer to slow.
    virtual void setOutputPaused(bool paused) { Q_UNUSED(paused); }

    /// File transfers (Phase 10): bytes exactly as given, without newline mapping or local echo. Protocol framing that
    /// the connection itself needs (Telnet's IAC doubling) still applies. The default is write().
    virtual void writeBinary(const QByteArray& data) { write(data); }
    /// Bytes accepted by write()/writeBinary() but not yet sent (0 when unknown). A file transfer only produces more
    /// output while this stays small, so a slow connection throttles the sender instead of filling a queue.
    [[nodiscard]] virtual std::size_t pendingWrite() const { return 0; }
    /// Drops what was accepted but not sent yet (a cancelled file transfer: its remaining data must not reach the
    /// remote shell). Bytes already handed to the network or device cannot be recalled. Returns the bytes dropped.
    virtual std::size_t discardPendingWrite() { return 0; }
    /// The same for everything that waits, typed text included: the pane was locked, or the user cancelled a long text.
    virtual std::size_t discardPendingInput() { return discardPendingWrite(); }
    /// While a file transfer runs, received bytes must arrive exactly as sent: no line mapping (raw TCP and serial
    /// "received LF as CR LF"). Protocol decoding the connection needs (Telnet IAC) still applies. Default: no mapping.
    virtual void setBinaryMode(bool on) { Q_UNUSED(on); }

signals:
    void dataReceived(const QByteArray& data);
    void stateChanged(st::terminal::TransportState state);
    void errorOccurred(const QString& message);
};

}  // namespace st::terminal

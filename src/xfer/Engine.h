#pragma once

// File-transfer protocol engines (Phase 10): XMODEM (checksum, CRC, 1K), YMODEM batch and ZMODEM, as pure state
// machines. No I/O, no Qt, no clock of their own: bytes from the remote side and the current time go in; bytes for the
// remote side, progress and decisions come out. All file access goes through ReceiverSink / SenderSource, which the
// owner implements (on its worker thread). File names from the remote side are passed through unchanged: deciding
// whether and where a file may be written is the sink's job (see xfer/FileNames.h).

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace st::xfer {

using Clock = std::chrono::steady_clock;

enum class Kind { Xmodem, Ymodem, Zmodem };

/// A file as described by the sending side.
struct FileInfo {
    std::string name;                     // as sent (YMODEM/ZMODEM); the receiver's sink sanitises it
    std::optional<std::uint64_t> size;    // unknown for XMODEM
    std::optional<std::int64_t> modified; // seconds since the epoch
    std::uint32_t mode = 0;               // Unix mode bits as sent (informational)
};

/// The receiving owner's answer to an offered file.
struct Decision {
    enum class Action { Accept, Skip, Cancel };
    Action action = Action::Accept;
    std::uint64_t resumeFrom = 0;  // ZMODEM: continue at this verified offset (0 = from the start)
};

class ReceiverSink {
public:
    virtual ~ReceiverSink() = default;
    /// A file is offered. Return nullopt to decide later with Engine::decide() (e.g. after asking the user).
    [[nodiscard]] virtual std::optional<Decision> offer(const FileInfo& info) = 0;
    /// ZMODEM crash recovery: bytes of a kept partial of the file just offered (0 = none) and the CRC-32 of its first
    /// `length` bytes. The engine resumes only when the sender's CRC of the same range matches.
    [[nodiscard]] virtual std::uint64_t partialSize() { return 0; }
    [[nodiscard]] virtual std::uint32_t partialCrc32(std::uint64_t length) {
        (void)length;
        return 0;
    }
    /// The kept partial did not match the sender's CRC: start the file from the beginning.
    virtual void discardPartial() {}
    /// Data of the current file, in order. Returning false (disk full, write error) cancels the transfer.
    [[nodiscard]] virtual bool write(std::string_view data) = 0;
    /// The current file ended: complete, or interrupted/failed (the sink keeps or removes the partial).
    virtual void fileDone(bool complete) = 0;
};

class SenderSource {
public:
    virtual ~SenderSource() = default;
    /// Opens the next file of the batch; nullopt when there is none. Only files the user picked are ever offered.
    [[nodiscard]] virtual std::optional<FileInfo> nextFile() = 0;
    /// Reads from the current position; 0 at the end. A read error ends the transfer.
    [[nodiscard]] virtual std::size_t read(char* buffer, std::size_t capacity, bool& error) = 0;
    [[nodiscard]] virtual bool seek(std::uint64_t offset) = 0;
    /// CRC-32 of the first `length` bytes of the current file (ZMODEM ZCRC, used by a resuming receiver).
    [[nodiscard]] virtual std::uint32_t crc32(std::uint64_t length) = 0;
    virtual void fileDone(bool complete) = 0;
};

struct Timing {
    std::chrono::milliseconds startTimeout{60000};  // sender: waiting for the receiver; receiver: for the first block
    std::chrono::milliseconds blockTimeout{10000};  // between blocks / frames
    std::chrono::milliseconds startRetry{3000};     // receiver: repeat 'C' / NAK / ZRINIT while nothing arrives
    int maxRetries = 10;                            // consecutive errors on one block / position
};

struct Progress {
    std::string file;
    std::uint64_t done = 0;
    std::optional<std::uint64_t> total;
    int filesDone = 0;
    int filesSkipped = 0;
    int errors = 0;          // retransmissions, bad blocks, CRC errors
    std::uint64_t resumedFrom = 0;
    std::uint64_t bytesCompleted = 0;    // sum of `done` of the files that completed
    std::uint64_t resumedCompleted = 0;  // sum of `resumedFrom` of those files (bytes that did not travel)
};

class Engine {
public:
    enum class State { Running, AwaitingDecision, Done, Failed, Cancelled };

    virtual ~Engine() = default;
    virtual void start(Clock::time_point now) = 0;
    virtual void receive(std::string_view in, Clock::time_point now) = 0;
    virtual void tick(Clock::time_point now) = 0;
    /// The owner's decision for a file the sink did not decide at once.
    virtual void decide(const Decision& decision, Clock::time_point now) {
        (void)decision;
        (void)now;
    }
    /// A streaming sender that generates output only when the owner calls produce() (ZMODEM data phase).
    [[nodiscard]] virtual bool wantsToProduce() const noexcept { return false; }
    /// Local cancel: the cancel sequence (10 x CAN, 10 backspaces).
    void cancel();

    /// After the engine ended in any way but Done or a cancel from the remote side: the cancel sequence, unless it was
    /// already sent. Every way a transfer ends here therefore tells the remote program to stop.
    void ensureRemoteStopped() {
        if (!finished() || m_state == State::Done || m_remoteCancelled || m_cancelSent) return;
        sendCancel();
    }

    /// Bytes that arrived after the transfer completed (Done), in the chunk that completed it: they are no longer
    /// protocol data (the remote shell's prompt, typically) and belong to the terminal again. Bounded to 64 KiB.
    [[nodiscard]] std::string takeTrailing() {
        std::string t;
        t.swap(m_trailing);
        return t;
    }

    /// Bytes for the remote side, taken by the owner.
    [[nodiscard]] std::string takeOutput();
    [[nodiscard]] bool hasOutput() const noexcept { return !m_out.empty(); }
    [[nodiscard]] std::optional<Clock::time_point> deadline() const noexcept { return m_deadline; }
    [[nodiscard]] State state() const noexcept { return m_state; }
    [[nodiscard]] bool finished() const noexcept {
        return m_state == State::Done || m_state == State::Failed || m_state == State::Cancelled;
    }
    [[nodiscard]] const Progress& progress() const noexcept { return m_progress; }
    [[nodiscard]] const std::string& error() const noexcept { return m_error; }

    static constexpr char kCan = 0x18;
    static constexpr int kCancelCount = 5;   // CAN in a row that cancel (ZMODEM: 5; X/YMODEM accept 2)
    static constexpr int kCancelSend = 10;   // what we send, like lrzsz: a streaming sender may swallow the first ones

protected:
    void send(std::string_view bytes) { m_out.append(bytes); }
    void send(char byte) { m_out.push_back(byte); }
    /// The cancel sequence: kCancelSend x CAN, then as many backspaces (removing them from a shell's input line).
    void sendCancel() {
        m_out.append(static_cast<std::size_t>(kCancelSend), kCan);
        m_out.append(static_cast<std::size_t>(kCancelSend), '\b');
        m_cancelSent = true;
    }
    void fail(std::string message);
    void cancelledByRemote();
    /// The rest of a received chunk once the engine is Done (see takeTrailing()).
    void keepTrailing(std::string_view rest) {
        if (m_state != State::Done) return;
        const std::size_t room = kTrailingLimit > m_trailing.size() ? kTrailingLimit - m_trailing.size() : 0;
        m_trailing.append(rest.substr(0, room));
    }
    static constexpr std::size_t kTrailingLimit = 64 * 1024;
    /// The current file completed: counted, with its bytes, in the batch totals.
    void countFileDone() {
        ++m_progress.filesDone;
        m_progress.bytesCompleted += m_progress.done;
        m_progress.resumedCompleted += m_progress.resumedFrom;
    }
    void done() {
        m_state = State::Done;
        m_deadline.reset();
    }
    /// Counts consecutive CAN bytes; true once `needed` arrived in a row (the remote cancelled).
    bool countCancel(char byte, int needed);

    std::string m_out;
    std::optional<Clock::time_point> m_deadline;
    State m_state = State::Running;
    Progress m_progress;
    std::string m_error;
    int m_canRun = 0;
    std::string m_trailing;         // received after Done (see takeTrailing())
    bool m_cancelSent = false;      // the cancel sequence went out
    bool m_remoteCancelled = false; // the remote side cancelled (nothing left to tell it)
};

struct XmodemOptions {
    bool crc = true;      // receiver asks with 'C' (falls back to the checksum after 3 tries); sender follows the receiver
    bool block1k = false; // sender: 1024-byte blocks (STX) when the receiver uses CRC
    Timing timing;
};

[[nodiscard]] std::unique_ptr<Engine> makeXmodemReceiver(ReceiverSink& sink, XmodemOptions options = {});
[[nodiscard]] std::unique_ptr<Engine> makeXmodemSender(SenderSource& source, XmodemOptions options = {});
[[nodiscard]] std::unique_ptr<Engine> makeYmodemReceiver(ReceiverSink& sink, Timing timing = {});
[[nodiscard]] std::unique_ptr<Engine> makeYmodemSender(SenderSource& source, Timing timing = {});

}  // namespace st::xfer

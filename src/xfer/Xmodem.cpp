// XMODEM (checksum, CRC, 1K) and YMODEM batch, both directions. See xfer/Engine.h.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "xfer/Crc.h"
#include "xfer/Engine.h"
#include "xfer/FileHeader.h"

namespace st::xfer {

namespace {

constexpr char SOH = 0x01, STX = 0x02, EOT = 0x04, ACK = 0x06, NAK = 0x15, CAN = 0x18, SUB = 0x1A, CRC_REQUEST = 'C';
constexpr int kRemoteCancelCan = 2;  // XMODEM/YMODEM: two CAN in a row in place of a header

// --------------------------------------------------------------------------------------------- receiver

class XReceiver final : public Engine {
public:
    XReceiver(ReceiverSink& sink, bool ymodem, bool crc, Timing timing)
        : m_sink(sink), m_ymodem(ymodem), m_crc(ymodem || crc), m_timing(timing) {}

    void start(Clock::time_point now) override {
        m_expected = m_ymodem ? 0 : 1;
        if (!m_ymodem) {
            // XMODEM carries no file information; the owner decided before starting (destination chosen by the user).
            if (auto d = m_sink.offer(FileInfo{}); !d || d->action != Decision::Action::Accept) {
                fail("the destination was not accepted");
                return;
            }
            m_fileOpen = true;
        }
        poll(now);
        m_startDeadline = now + m_timing.startTimeout;
    }

    void receive(std::string_view in, Clock::time_point now) override {
        for (std::size_t i = 0; i < in.size(); ++i) {
            if (finished()) {
                keepTrailing(in.substr(i));
                return;
            }
            if (m_state == State::AwaitingDecision) continue;  // the sender repeats block 0 until we answer
            consume(in[i], now);
        }
        if (finished()) keepTrailing({});
    }

    void tick(Clock::time_point now) override {
        if (finished() || m_state == State::AwaitingDecision || !m_deadline || now < *m_deadline) return;
        if (m_started == false) {
            if (now >= m_startDeadline) {
                abortWith("the sender did not start within " + std::to_string(m_timing.startTimeout.count() / 1000) + " s");
                return;
            }
            // After three unanswered 'C' requests, fall back to the original checksum (some XMODEM senders know no CRC).
            if (!m_ymodem && m_crc && ++m_polls >= 3) m_crc = false;
            poll(now);
            return;
        }
        nak(now, "timeout");
    }

    void decide(const Decision& d, Clock::time_point now) override {
        if (m_state != State::AwaitingDecision) return;
        m_state = State::Running;
        acceptHeader(d, now);
    }

private:
    void poll(Clock::time_point now) {
        send(m_crc ? CRC_REQUEST : NAK);
        m_deadline = now + m_timing.startRetry;
    }

    void abortWith(std::string message) {
        if (m_fileOpen) m_sink.fileDone(false);
        m_fileOpen = false;
        sendCancel();
        fail(std::move(message));
    }

    void nak(Clock::time_point now, const char* why) {
        ++m_progress.errors;
        m_block.clear();
        m_need = 0;
        if (++m_retries > m_timing.maxRetries) {
            abortWith(std::string("too many errors on block ") + std::to_string(m_expected) + " (" + why + ")");
            return;
        }
        send(m_ymodem && m_expected == 0 && !m_started ? CRC_REQUEST : NAK);
        m_deadline = now + m_timing.blockTimeout;
    }

    void consume(char c, Clock::time_point now) {
        if (m_need == 0) {  // waiting for a header byte
            if (countCancel(c, kRemoteCancelCan)) {
                if (m_fileOpen) m_sink.fileDone(false);
                m_fileOpen = false;
                cancelledByRemote();
                return;
            }
            if (c == SOH || c == STX) {
                m_size = c == SOH ? 128 : 1024;
                m_need = 2 + m_size + (m_crc ? 2 : 1);
                m_block.clear();
                m_started = true;
                m_deadline = now + m_timing.blockTimeout;
            } else if (c == EOT) {
                m_started = true;
                endOfFile(now);
            }
            // Anything else between blocks is line noise and is ignored.
            return;
        }
        m_block += c;
        if (m_block.size() < m_need) return;
        const auto seq = static_cast<std::uint8_t>(m_block[0]);
        const auto inv = static_cast<std::uint8_t>(m_block[1]);
        const std::string_view data(m_block.data() + 2, m_size);
        bool ok = static_cast<std::uint8_t>(seq ^ inv) == 0xFF;
        if (ok && m_crc) {
            const std::uint16_t got = static_cast<std::uint16_t>((static_cast<std::uint8_t>(m_block[2 + m_size]) << 8) |
                                                                 static_cast<std::uint8_t>(m_block[3 + m_size]));
            ok = crc16(data) == got;
        } else if (ok) {
            ok = checksum8(data) == static_cast<std::uint8_t>(m_block[2 + m_size]);
        }
        m_need = 0;
        if (!ok) {
            nak(now, "bad block");
            return;
        }
        const auto expected = static_cast<std::uint8_t>(m_expected & 0xFF);
        if (seq == static_cast<std::uint8_t>(expected - 1) && !(m_ymodem && m_expected == 0)) {
            send(ACK);  // a repeat of the block we already have (our ACK was lost)
            m_deadline = now + m_timing.blockTimeout;
            return;
        }
        if (seq != expected) {
            abortWith("block sequence lost (got " + std::to_string(seq) + ", expected " + std::to_string(expected) + ")");
            return;
        }
        m_retries = 0;
        if (m_ymodem && m_expected == 0) {
            header(data, now);
            return;
        }
        if (!deliver(data)) return;
        ++m_expected;
        send(ACK);
        m_deadline = now + m_timing.blockTimeout;
    }

    bool deliver(std::string_view data) {
        if (m_skipping) return true;
        if (m_remaining) {
            data = data.substr(0, static_cast<std::size_t>(std::min<std::uint64_t>(*m_remaining, data.size())));
            *m_remaining -= data.size();
        }
        if (data.empty()) return true;  // YMODEM padding after the announced size
        if (!m_sink.write(data)) {
            abortWith("the local file could not be written");
            return false;
        }
        m_progress.done += data.size();
        return true;
    }

    void header(std::string_view data, Clock::time_point now) {
        FileInfo info = parseFileHeader(data);
        if (info.name.empty()) {  // end of batch
            send(ACK);
            done();
            return;
        }
        m_progress.file = info.name;
        m_progress.total = info.size;
        m_progress.done = 0;
        m_pendingInfo = info;
        if (auto d = m_sink.offer(info)) {
            acceptHeader(*d, now);
        } else {
            m_state = State::AwaitingDecision;
            m_deadline.reset();
        }
    }

    void acceptHeader(const Decision& d, Clock::time_point now) {
        if (d.action == Decision::Action::Cancel) {
            abortWith("the transfer was declined");
            return;
        }
        m_skipping = d.action == Decision::Action::Skip;
        if (m_skipping) ++m_progress.filesSkipped;
        m_fileOpen = !m_skipping;
        m_remaining = m_pendingInfo.size;
        m_expected = 1;
        send(ACK);
        send(CRC_REQUEST);  // start the data blocks
        m_deadline = now + m_timing.blockTimeout;
    }

    void endOfFile(Clock::time_point now) {
        send(ACK);
        if (m_fileOpen) {
            m_sink.fileDone(!m_remaining || *m_remaining == 0);
            countFileDone();
        }
        m_fileOpen = false;
        if (!m_ymodem) {
            done();
            return;
        }
        // YMODEM: ask for the next header (an empty one ends the batch).
        m_expected = 0;
        m_skipping = false;
        m_remaining.reset();
        send(CRC_REQUEST);
        m_deadline = now + m_timing.blockTimeout;
    }

    ReceiverSink& m_sink;
    bool m_ymodem;
    bool m_crc;
    Timing m_timing;
    bool m_started = false;
    int m_polls = 0;
    Clock::time_point m_startDeadline{};
    std::uint32_t m_expected = 1;
    std::size_t m_size = 128;
    std::size_t m_need = 0;
    std::string m_block;
    int m_retries = 0;
    bool m_fileOpen = false;
    bool m_skipping = false;
    std::optional<std::uint64_t> m_remaining;
    FileInfo m_pendingInfo;
};

// ----------------------------------------------------------------------------------------------- sender

class XSender final : public Engine {
public:
    XSender(SenderSource& source, bool ymodem, bool block1k, Timing timing)
        : m_source(source), m_ymodem(ymodem), m_1k(ymodem || block1k), m_timing(timing) {}

    void start(Clock::time_point now) override {
        if (!m_ymodem) {
            auto info = m_source.nextFile();
            if (!info) {
                fail("no file to send");
                return;
            }
            m_progress.file = info->name;
            m_progress.total = info->size;
            m_fileOpen = true;
        }
        m_phase = Phase::WaitStart;
        m_deadline = now + m_timing.startTimeout;
        // One NUL first. Receivers treat a byte before the first block as line noise, but some wait for input before
        // they ask: lrzsz 0.12.20's rb (as built on Alpine/musl) sends its first 'C' only after a byte arrived.
        send('\0');
    }

    void receive(std::string_view in, Clock::time_point now) override {
        bool purging = false;
        for (std::size_t i = 0; i < in.size(); ++i) {
            const char c = in[i];
            if (finished()) {
                keepTrailing(in.substr(i));
                return;
            }
            if (countCancel(c, kRemoteCancelCan)) {
                closeFile(false);
                cancelledByRemote();
                return;
            }
            // Whatever followed in this chunk was sent before the receiver saw what we just sent (a stale ACK or NAK
            // would otherwise advance or repeat a block twice): it is discarded, like the "purge" of classic senders.
            // Only a cancel is still honoured.
            if (purging) continue;
            const std::size_t before = m_transmits;
            onByte(c, now);
            purging = m_transmits != before;
        }
    }

    void tick(Clock::time_point now) override {
        if (finished() || !m_deadline || now < *m_deadline) return;
        if (m_phase == Phase::WaitStart || m_phase == Phase::WaitNextStart) {
            closeFile(false);
            sendCancel();
            fail("the receiver did not start within " + std::to_string(m_timing.startTimeout.count() / 1000) + " s");
            return;
        }
        retry(now, "no answer");
    }

private:
    enum class Phase { WaitStart, WaitAck, WaitEotAck, WaitNextStart, WaitHeaderAck, WaitDataStart, WaitEndAck };

    void closeFile(bool complete) {
        if (m_fileOpen) m_source.fileDone(complete);
        m_fileOpen = false;
    }

    void retry(Clock::time_point now, const char* why) {
        ++m_progress.errors;
        if (++m_retries > m_timing.maxRetries) {
            closeFile(false);
            sendCancel();
            fail(std::string("too many errors (") + why + ")");
            return;
        }
        send(m_last);  // repeat the block, header or EOT
        ++m_transmits;
        m_deadline = now + senderTimeout();
    }

    void transmit(std::string block, Clock::time_point now) {
        m_last = std::move(block);
        m_retries = 0;
        send(m_last);
        ++m_transmits;
        m_deadline = now + senderTimeout();
    }

    // The receiver NAKs after blockTimeout of silence; the sender repeats on its own only later, so a lost block or ACK
    // is normally recovered by exactly one retransmission instead of two crossing ones.
    [[nodiscard]] std::chrono::milliseconds senderTimeout() const { return m_timing.blockTimeout + m_timing.startRetry; }

    std::string frame(std::uint8_t seq, std::string data, char pad = SUB) {
        const std::size_t size = data.size() <= 128 ? 128 : 1024;
        data.resize(size, pad);
        std::string b;
        b.reserve(size + 5);
        b += size == 128 ? SOH : STX;
        b += static_cast<char>(seq);
        b += static_cast<char>(~seq);
        b += data;
        if (m_crc) {
            const std::uint16_t crc = crc16(data);
            b += static_cast<char>(crc >> 8);
            b += static_cast<char>(crc & 0xFF);
        } else {
            b += static_cast<char>(checksum8(data));
        }
        return b;
    }

    void sendNextBlock(Clock::time_point now) {
        std::string data(m_1k && m_crc ? 1024 : 128, '\0');
        bool error = false;
        std::size_t got = 0;
        while (got < data.size()) {  // fill the block (a source may return less than asked)
            const std::size_t n = m_source.read(data.data() + got, data.size() - got, error);
            if (error) {
                closeFile(false);
                sendCancel();
                fail("the local file could not be read");
                return;
            }
            if (n == 0) break;
            got += n;
        }
        data.resize(got);
        if (got == 0) {
            m_phase = Phase::WaitEotAck;
            transmit(std::string(1, EOT), now);
            return;
        }
        m_progress.done += got;
        m_phase = Phase::WaitAck;
        transmit(frame(static_cast<std::uint8_t>(m_seq & 0xFF), std::move(data)), now);
    }

    void sendHeader(Clock::time_point now) {
        auto info = m_source.nextFile();
        std::string data;
        if (info) {
            m_fileOpen = true;
            m_progress.file = info->name;
            m_progress.total = info->size;
            m_progress.done = 0;
            data = makeFileHeader(*info);
            m_phase = Phase::WaitHeaderAck;
        } else {
            m_phase = Phase::WaitEndAck;  // empty header: end of batch
        }
        transmit(frame(0, std::move(data), '\0'), now);  // header blocks are padded with NUL (an empty one ends the batch)
    }

    void onByte(char c, Clock::time_point now) {
        switch (m_phase) {
            case Phase::WaitStart:
            case Phase::WaitNextStart:
                if (c == CRC_REQUEST || c == NAK) {
                    m_crc = c == CRC_REQUEST;
                    if (!m_crc) m_1k = false;  // 1K blocks need CRC
                    m_seq = 1;
                    if (m_ymodem) {
                        sendHeader(now);
                    } else {
                        sendNextBlock(now);
                    }
                }
                break;
            case Phase::WaitHeaderAck:
                if (c == ACK) {
                    m_phase = Phase::WaitDataStart;
                    m_deadline = now + m_timing.blockTimeout;
                } else if (c == NAK || c == CRC_REQUEST) {
                    retry(now, "header refused");
                }
                break;
            case Phase::WaitDataStart:
                if (c == CRC_REQUEST || c == NAK) {
                    m_seq = 1;
                    sendNextBlock(now);
                }
                break;
            case Phase::WaitAck:
                if (c == ACK) {
                    ++m_seq;
                    sendNextBlock(now);
                } else if (c == NAK || (c == CRC_REQUEST && m_crc && m_seq == 1)) {
                    // A CRC receiver that lost block 1 (lrx purges its input after line noise such as the start-up
                    // NUL) asks again with 'C' instead of NAK: repeat the block now, not after the block timeout.
                    retry(now, "block refused");
                }
                break;
            case Phase::WaitEotAck:
                if (c == ACK) {
                    closeFile(true);
                    countFileDone();
                    if (!m_ymodem) {
                        done();
                    } else {
                        m_phase = Phase::WaitNextStart;
                        m_deadline = now + m_timing.blockTimeout;
                    }
                } else if (c == NAK) {
                    retry(now, "EOT refused");
                }
                break;
            case Phase::WaitEndAck:
                if (c == ACK) done();
                else if (c == NAK || c == CRC_REQUEST) retry(now, "end of batch refused");
                break;
        }
    }

    SenderSource& m_source;
    bool m_ymodem;
    bool m_1k;
    bool m_crc = true;
    Timing m_timing;
    Phase m_phase = Phase::WaitStart;
    std::uint32_t m_seq = 1;
    std::string m_last;
    int m_retries = 0;
    bool m_fileOpen = false;
    std::size_t m_transmits = 0;
};

}  // namespace

// --------------------------------------------------------------------------------------------- Engine

void Engine::cancel() {
    if (finished()) return;
    sendCancel();
    m_state = State::Cancelled;
    m_error = "cancelled";
    m_deadline.reset();
}

std::string Engine::takeOutput() {
    std::string out;
    out.swap(m_out);
    return out;
}

void Engine::fail(std::string message) {
    m_state = State::Failed;
    m_error = std::move(message);
    m_deadline.reset();
}

void Engine::cancelledByRemote() {
    m_remoteCancelled = true;
    m_state = State::Cancelled;
    m_error = "cancelled by the remote side";
    m_deadline.reset();
}

bool Engine::countCancel(char byte, int needed) {
    if (byte != kCan) {
        m_canRun = 0;
        return false;
    }
    return ++m_canRun >= needed;
}

std::unique_ptr<Engine> makeXmodemReceiver(ReceiverSink& sink, XmodemOptions o) {
    return std::make_unique<XReceiver>(sink, false, o.crc, o.timing);
}
std::unique_ptr<Engine> makeXmodemSender(SenderSource& source, XmodemOptions o) {
    return std::make_unique<XSender>(source, false, o.block1k, o.timing);
}
std::unique_ptr<Engine> makeYmodemReceiver(ReceiverSink& sink, Timing timing) {
    return std::make_unique<XReceiver>(sink, true, true, timing);
}
std::unique_ptr<Engine> makeYmodemSender(SenderSource& source, Timing timing) {
    return std::make_unique<XSender>(source, true, true, timing);
}

}  // namespace st::xfer

#pragma once

#include <memory>

#include "xfer/Engine.h"

namespace st::xfer {

struct ZmodemOptions {
    Timing timing;
    /// Escape every control character (ZMODEM "ESCCTL"). Needed when the path may translate CR or LF, e.g. Telnet
    /// without BINARY mode; the receiver also asks the sender to do the same.
    bool escapeControl = false;
    /// Sender: data subpacket size (lrzsz accepts up to 8192).
    std::size_t subpacket = 1024;
};

/// ZMODEM receiver: answers ZRQINIT with ZRINIT (CRC-32 capable), offers each ZFILE to the sink, resumes a kept partial
/// only after the sender's CRC-32 of the same range matched (ZCRC), and refuses ZCOMMAND by aborting the session.
[[nodiscard]] std::unique_ptr<Engine> makeZmodemReceiver(ReceiverSink& sink, ZmodemOptions options = {});
/// ZMODEM sender: offers the files of the source one by one, honours ZRPOS (resume or error recovery) and ZSKIP,
/// answers ZCRC, streams data subpackets (respecting the receiver's buffer size) and ends with ZFIN / "OO".
/// produce() must be called when the owner can take more output (it generates at most `budget` bytes).
class ZmodemSender;
[[nodiscard]] std::unique_ptr<Engine> makeZmodemSender(SenderSource& source, ZmodemOptions options = {});

/// Data to send for streaming senders: generates up to `budget` more output bytes (no-op for other engines).
void produce(Engine& engine, std::size_t budget, Clock::time_point now);

/// Auto-detection on terminal output: a ZMODEM sender's ZRQINIT (`**` ZDLE `B00`) or a receiver's ZRINIT (`B01`). Used
/// only to *offer* a transfer to the user; nothing starts on its own.
enum class Detected { None, RemoteSends, RemoteReceives };
class ZmodemDetector {
public:
    struct Result {
        Detected kind = Detected::None;
        /// Where the header starts in the chunk just fed (0 when it began in an earlier chunk). Bytes from here on
        /// belong to the transfer, not to the screen.
        std::size_t offset = 0;
    };
    [[nodiscard]] Result feed(std::string_view data);
    void reset() { m_tail.clear(); }

private:
    std::string m_tail;  // the last bytes of the previous chunk (a header may be split)
};

}  // namespace st::xfer

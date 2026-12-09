// ZMODEM (Forsberg 1988, as implemented by lrzsz): hex and binary (CRC-16 / CRC-32) headers, ZDLE escaping, streaming
// data subpackets, crash recovery verified with ZCRC, 5 x CAN abort. See xfer/Zmodem.h.
#include "xfer/Zmodem.h"

#include <algorithm>
#include <array>

#include "xfer/Crc.h"
#include "xfer/FileHeader.h"

namespace st::xfer {

namespace {

constexpr char ZPAD = '*', ZDLE = 0x18, ZBIN = 'A', ZHEX = 'B', ZBIN32 = 'C';
constexpr char ZCRCE = 'h', ZCRCG = 'i', ZCRCQ = 'j', ZCRCW = 'k', ZRUB0 = 'l', ZRUB1 = 'm';
constexpr char XON = 0x11;
enum Frame : std::uint8_t {
    ZRQINIT = 0, ZRINIT, ZSINIT, ZACK, ZFILE, ZSKIP, ZNAK, ZABORT, ZFIN, ZRPOS, ZDATA, ZEOF, ZFERR, ZCRC, ZCHALLENGE, ZCOMPL,
    ZCAN, ZFREECNT, ZCOMMAND, ZSTDERR
};
constexpr std::uint8_t CANFDX = 0x01, CANOVIO = 0x02, CANFC32 = 0x20, ESCCTL = 0x40;
constexpr std::uint8_t ZCBIN = 1;
constexpr std::size_t kMaxSubpacket = 8192 + 64;  // lrzsz uses at most 8 KiB; anything longer is garbage
constexpr int kRemoteCancel = 5;

struct Header {
    std::uint8_t type = 0;
    std::array<std::uint8_t, 4> p{};  // ZP0..ZP3; positions are little-endian, flags ZF0 = p[3]
    [[nodiscard]] std::uint32_t position() const {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) |
               (static_cast<std::uint32_t>(p[3]) << 24);
    }
    static Header make(std::uint8_t type, std::uint32_t position = 0) {
        Header h;
        h.type = type;
        h.p = {static_cast<std::uint8_t>(position), static_cast<std::uint8_t>(position >> 8), static_cast<std::uint8_t>(position >> 16),
               static_cast<std::uint8_t>(position >> 24)};
        return h;
    }
    static Header flags(std::uint8_t type, std::uint8_t zf0, std::uint8_t zf1 = 0, std::uint8_t zf2 = 0, std::uint8_t zf3 = 0) {
        Header h;
        h.type = type;
        h.p = {zf3, zf2, zf1, zf0};
        return h;
    }
};

// ------------------------------------------------------------------------------------------ encoding

class Encoder {
public:
    bool escapeControl = false;
    bool crc32 = false;

    void escaped(std::string& out, std::uint8_t c) const {
        bool esc = false;
        switch (c) {
            case 0x18: case 0x10: case 0x11: case 0x13: case 0x90: case 0x91: case 0x93: esc = true; break;
            default: esc = escapeControl && (c & 0x60) == 0; break;
        }
        if (esc) {
            out += ZDLE;
            out += static_cast<char>(c ^ 0x40);
        } else {
            out += static_cast<char>(c);
        }
    }

    void hexHeader(std::string& out, const Header& h) const {
        static const char* hex = "0123456789abcdef";
        out += ZPAD;
        out += ZPAD;
        out += ZDLE;
        out += ZHEX;
        std::uint16_t crc = 0;
        auto put = [&](std::uint8_t b) {
            out += hex[b >> 4];
            out += hex[b & 15];
        };
        put(h.type);
        crc = crc16Byte(h.type, crc);
        for (auto b : h.p) {
            put(b);
            crc = crc16Byte(b, crc);
        }
        put(static_cast<std::uint8_t>(crc >> 8));
        put(static_cast<std::uint8_t>(crc));
        out += '\r';
        out += static_cast<char>(0x8a);  // LF with the high bit, as lrzsz sends it
        if (h.type != ZFIN && h.type != ZACK) out += XON;
    }

    void binaryHeader(std::string& out, const Header& h) const {
        out += ZPAD;
        out += ZDLE;
        out += crc32 ? ZBIN32 : ZBIN;
        escaped(out, h.type);
        for (auto b : h.p) escaped(out, b);
        if (crc32) {
            std::uint32_t reg = crc32Byte(h.type, 0xFFFFFFFFu);
            for (auto b : h.p) reg = crc32Byte(b, reg);
            reg = ~reg;
            for (int i = 0; i < 4; ++i) escaped(out, static_cast<std::uint8_t>(reg >> (8 * i)));
        } else {
            std::uint16_t crc = crc16Byte(h.type, 0);
            for (auto b : h.p) crc = crc16Byte(b, crc);
            escaped(out, static_cast<std::uint8_t>(crc >> 8));
            escaped(out, static_cast<std::uint8_t>(crc));
        }
    }

    void subpacket(std::string& out, std::string_view data, char end) const {
        for (const char c : data) escaped(out, static_cast<std::uint8_t>(c));
        out += ZDLE;
        out += end;
        if (crc32) {
            std::uint32_t reg = crc32Update(data, 0xFFFFFFFFu);
            reg = ~crc32Byte(static_cast<std::uint8_t>(end), reg);
            for (int i = 0; i < 4; ++i) escaped(out, static_cast<std::uint8_t>(reg >> (8 * i)));
        } else {
            std::uint16_t crc = crc16Byte(static_cast<std::uint8_t>(end), crc16(data));
            escaped(out, static_cast<std::uint8_t>(crc >> 8));
            escaped(out, static_cast<std::uint8_t>(crc));
        }
        if (end == ZCRCW) out += XON;
    }
};

// ------------------------------------------------------------------------------------------ decoding

/// Streaming decoder for headers and data subpackets. It reports complete, CRC-checked units.
class Decoder {
public:
    struct Event {
        enum Kind { None, HeaderOk, HeaderBad, Data, DataBad, Cancel } kind = None;
        Header header;
        char end = 0;  // data subpacket end (ZCRCE/G/Q/W)
    };

    /// After a header that carries data (ZFILE, ZDATA, ZSINIT, ZCOMMAND), the following bytes are subpackets.
    void expectData(bool crc32) {
        m_mode = Mode::Data;
        m_data32 = crc32;
        m_data.clear();
        m_crcBytes.clear();
        m_end = 0;
    }
    void expectHeader() { m_mode = Mode::Idle; }
    /// Between frames (not inside a header or a data subpacket).
    [[nodiscard]] bool idle() const noexcept { return m_mode == Mode::Idle; }
    /// The byte just fed was the CR, LF or XON that ends a hex header.
    [[nodiscard]] bool trailerByte() const noexcept { return m_trailerByte; }
    [[nodiscard]] const std::string& data() const { return m_data; }

    /// Feeds one byte; returns an event when a unit completed.
    Event feed(char ch) {
        Event ev;
        // Five CAN (= ZDLE) in a row abort the session wherever they appear.
        if (ch == ZDLE) {
            if (++m_canRun >= kRemoteCancel) {
                ev.kind = Event::Cancel;
                return ev;
            }
        } else {
            m_canRun = 0;
        }
        // A hex header ends with CR, LF (often with the high bit set) and, for most types, XON. They are not data, even
        // when the header announced a data subpacket (a hex ZFILE or ZDATA): skip them before anything else.
        m_trailerByte = false;
        if (m_hexTrailer > 0) {
            const auto u = static_cast<std::uint8_t>(ch);
            // In order: CR (3), LF (2), XON (1); each with or without the high bit. Anything else ends the trailer.
            const std::uint8_t low = u & 0x7f;
            const bool expected = (m_hexTrailer == 3 && low == '\r') || (m_hexTrailer == 2 && low == '\n') || (m_hexTrailer == 1 && low == 0x11);
            if (expected) {
                --m_hexTrailer;
                m_trailerByte = true;
                return ev;
            }
            m_hexTrailer = 0;
        }
        switch (m_mode) {
            case Mode::Idle:
                if (ch == ZPAD) {
                    m_mode = Mode::Pad;
                }
                break;  // anything else between frames is ignored (the remote shell's text, XON/XOFF ...)
            case Mode::Pad:
                if (ch == ZPAD) break;
                if (ch == ZDLE) {
                    m_mode = Mode::Format;
                } else {
                    m_mode = Mode::Idle;
                }
                break;
            case Mode::Format:
                m_bytes.clear();
                m_escape = false;
                if (ch == ZHEX) {
                    m_mode = Mode::Hex;
                    m_hex.clear();
                } else if (ch == ZBIN) {
                    m_mode = Mode::Bin16;
                } else if (ch == ZBIN32) {
                    m_mode = Mode::Bin32;
                } else {
                    m_mode = Mode::Idle;
                }
                break;
            case Mode::Hex: {
                const int v = hexValue(ch);
                if (v < 0) {
                    m_mode = Mode::Idle;
                    ev.kind = Event::HeaderBad;
                    break;
                }
                m_hex.push_back(static_cast<char>(v));
                if (m_hex.size() == 14) {
                    std::string raw;
                    for (std::size_t i = 0; i < 14; i += 2) raw += static_cast<char>((m_hex[i] << 4) | m_hex[i + 1]);
                    m_mode = Mode::Idle;  // the trailing CR LF XON are skipped as idle noise
                    const std::uint16_t got = static_cast<std::uint16_t>((static_cast<std::uint8_t>(raw[5]) << 8) | static_cast<std::uint8_t>(raw[6]));
                    if (crc16(std::string_view(raw.data(), 5)) != got) {
                        ev.kind = Event::HeaderBad;
                        break;
                    }
                    ev.kind = Event::HeaderOk;
                    ev.header = toHeader(raw);
                    m_lastHeader32 = false;  // data after a hex header (ZFILE, ZDATA...) carries CRC-16
                    m_hexTrailer = 3;        // CR LF XON
                }
                break;
            }
            case Mode::Bin16:
            case Mode::Bin32: {
                std::uint8_t b = 0;
                const int r = unescape(ch, b);
                if (r < 0) {
                    m_mode = Mode::Idle;
                    ev.kind = Event::HeaderBad;
                    break;
                }
                if (r == 0) break;
                m_bytes += static_cast<char>(b);
                const bool wide = m_mode == Mode::Bin32;
                if (m_bytes.size() == (wide ? 9u : 7u)) {
                    m_mode = Mode::Idle;
                    bool ok = false;
                    if (wide) {
                        std::uint32_t reg = ~crc32Update(std::string_view(m_bytes.data(), 5), 0xFFFFFFFFu);
                        std::uint32_t got = 0;
                        for (int i = 0; i < 4; ++i) got |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(m_bytes[5 + i])) << (8 * i);
                        ok = reg == got;
                    } else {
                        const std::uint16_t got = static_cast<std::uint16_t>((static_cast<std::uint8_t>(m_bytes[5]) << 8) |
                                                                             static_cast<std::uint8_t>(m_bytes[6]));
                        ok = crc16(std::string_view(m_bytes.data(), 5)) == got;
                    }
                    ev.kind = ok ? Event::HeaderOk : Event::HeaderBad;
                    if (ok) {
                        ev.header = toHeader(m_bytes);
                        m_lastHeader32 = wide;
                    }
                }
                break;
            }
            case Mode::Data: {
                if (m_end != 0) {  // collecting the CRC after the end marker
                    std::uint8_t b = 0;
                    const int r = unescape(ch, b);
                    if (r < 0) {
                        m_mode = Mode::Idle;
                        ev.kind = Event::DataBad;
                        break;
                    }
                    if (r == 0) break;
                    m_crcBytes += static_cast<char>(b);
                    if (m_crcBytes.size() == (m_data32 ? 4u : 2u)) {
                        bool ok = false;
                        if (m_data32) {
                            std::uint32_t reg = crc32Update(m_data, 0xFFFFFFFFu);
                            reg = ~crc32Byte(static_cast<std::uint8_t>(m_end), reg);
                            std::uint32_t got = 0;
                            for (int i = 0; i < 4; ++i) got |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(m_crcBytes[static_cast<std::size_t>(i)])) << (8 * i);
                            ok = reg == got;
                        } else {
                            const std::uint16_t crc = crc16Byte(static_cast<std::uint8_t>(m_end), crc16(m_data));
                            ok = crc == static_cast<std::uint16_t>((static_cast<std::uint8_t>(m_crcBytes[0]) << 8) | static_cast<std::uint8_t>(m_crcBytes[1]));
                        }
                        ev.kind = ok ? Event::Data : Event::DataBad;
                        ev.end = m_end;
                        m_end = 0;
                        m_crcBytes.clear();
                        if (!ok || ev.end == ZCRCE || ev.end == ZCRCW) m_mode = Mode::Idle;  // a header comes next
                    }
                    break;
                }
                if (m_data.size() >= kMaxSubpacket) {  // no end marker in sight: garbage, resynchronise on a header
                    m_mode = Mode::Idle;
                    ev.kind = Event::DataBad;
                    break;
                }
                if (m_escape) {
                    m_escape = false;
                    if (ch == ZCRCE || ch == ZCRCG || ch == ZCRCQ || ch == ZCRCW) {
                        m_end = ch;
                        break;
                    }
                    std::uint8_t b = 0;
                    if (!decodeEscaped(ch, b)) {
                        m_mode = Mode::Idle;
                        ev.kind = Event::DataBad;
                        break;
                    }
                    m_data += static_cast<char>(b);
                    break;
                }
                if (ch == ZDLE) {
                    m_escape = true;
                    break;
                }
                if (ch == 0x11 || ch == 0x13 || ch == static_cast<char>(0x91) || ch == static_cast<char>(0x93)) break;  // flow control
                m_data += ch;
                break;
            }
        }
        return ev;
    }

    /// Clears the subpacket buffer after an event was handled (data stays available until then).
    void nextSubpacket() { m_data.clear(); }
    [[nodiscard]] bool lastHeader32() const { return m_lastHeader32; }

private:
    enum class Mode { Idle, Pad, Format, Hex, Bin16, Bin32, Data };

    static int hexValue(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    static bool decodeEscaped(char ch, std::uint8_t& b) {
        if (ch == ZRUB0) {
            b = 0x7F;
            return true;
        }
        if (ch == ZRUB1) {
            b = 0xFF;
            return true;
        }
        if ((static_cast<std::uint8_t>(ch) & 0x60) == 0x40) {
            b = static_cast<std::uint8_t>(ch ^ 0x40);
            return true;
        }
        return false;
    }
    // Header and CRC bytes: 1 = a byte decoded into `b`, 0 = need more, -1 = invalid.
    int unescape(char ch, std::uint8_t& b) {
        if (m_escape) {
            m_escape = false;
            return decodeEscaped(ch, b) ? 1 : -1;
        }
        if (ch == ZDLE) {
            m_escape = true;
            return 0;
        }
        if (ch == 0x11 || ch == 0x13 || ch == static_cast<char>(0x91) || ch == static_cast<char>(0x93)) return 0;
        b = static_cast<std::uint8_t>(ch);
        return 1;
    }
    static Header toHeader(const std::string& raw) {
        Header h;
        h.type = static_cast<std::uint8_t>(raw[0]);
        for (int i = 0; i < 4; ++i) h.p[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(raw[static_cast<std::size_t>(1 + i)]);
        return h;
    }

    Mode m_mode = Mode::Idle;
    std::string m_hex;
    std::string m_bytes;
    bool m_escape = false;
    bool m_data32 = false;
    std::string m_data;
    std::string m_crcBytes;
    char m_end = 0;
    int m_canRun = 0;
    bool m_lastHeader32 = false;
    int m_hexTrailer = 0;  // bytes of a hex header's CR LF XON trailer still to skip
    bool m_trailerByte = false;
};

// ------------------------------------------------------------------------------------------ receiver

class ZReceiver final : public Engine {
public:
    ZReceiver(ReceiverSink& sink, ZmodemOptions options) : m_sink(sink), m_opt(options) { m_enc.escapeControl = options.escapeControl; }

    void start(Clock::time_point now) override {
        m_startDeadline = now + m_opt.timing.startTimeout;
        sendZrinit(now);
    }

    void receive(std::string_view in, Clock::time_point now) override {
        for (std::size_t i = 0; i < in.size(); ++i) {
            const char ch = in[i];
            if (finished()) {
                keepTrailing(in.substr(i));
                return;
            }
            if (m_phase == Phase::Finishing) {
                // After our ZFIN the sender says "OO" and exits; lsz often exits without it. A repeated ZFIN is
                // answered again; the first byte that is neither ends the session at once: it is the remote shell's
                // output and belongs to the terminal.
                if (ch == 'O' && m_dec.idle()) {
                    if (++m_overAndOut >= 2) {
                        done();
                        keepTrailing(in.substr(i + 1));
                        return;
                    }
                    continue;
                }
                const Decoder::Event ev = m_dec.feed(ch);
                if (ev.kind == Decoder::Event::HeaderOk && ev.header.type == ZFIN) {
                    sendHeader(Header::make(ZFIN), now);
                    m_deadline = now + std::chrono::milliseconds(1000);
                    continue;
                }
                if (ev.kind == Decoder::Event::None && m_dec.idle() && !m_dec.trailerByte() && ch != ZPAD) {
                    done();
                    keepTrailing(in.substr(i));
                    return;
                }
                continue;
            }
            const Decoder::Event ev = m_dec.feed(ch);
            if (ev.kind == Decoder::Event::None) continue;
            if (ev.kind == Decoder::Event::Cancel) {
                closeFile(false);
                cancelledByRemote();
                return;
            }
            if (m_state == State::AwaitingDecision) continue;  // the sender repeats ZFILE until we answer
            handle(ev, now);
        }
    }

    void tick(Clock::time_point now) override {
        if (finished() || !m_deadline || now < *m_deadline || m_state == State::AwaitingDecision) return;
        if (m_phase == Phase::Finishing) {
            done();  // "OO" never came: the session is over anyway
            return;
        }
        if (m_phase == Phase::WaitFile && !m_sawFile) {
            if (now >= m_startDeadline) {
                abortWith("the sender did not start within " + std::to_string(m_opt.timing.startTimeout.count() / 1000) + " s");
                return;
            }
            sendZrinit(now);
            m_deadline = now + m_opt.timing.startRetry;
            return;
        }
        if (++m_retries > m_opt.timing.maxRetries) {
            abortWith("the sender stopped responding");
            return;
        }
        ++m_progress.errors;
        resend(now);
    }

    void decide(const Decision& d, Clock::time_point now) override {
        if (m_state != State::AwaitingDecision) return;
        m_state = State::Running;
        answerFile(d, now);
    }

private:
    enum class Phase { WaitFile, FileInfo, SinitData, WaitCrc, WaitData, Data, Finishing };

    void abortWith(std::string message) {
        closeFile(false);
        sendCancel();
        fail(std::move(message));
    }
    void closeFile(bool complete) {
        if (m_fileOpen) m_sink.fileDone(complete);
        m_fileOpen = false;
    }
    void sendHeader(const Header& h, Clock::time_point now, bool hex = true) {
        m_last = h;
        m_lastHex = hex;
        if (hex) m_enc.hexHeader(m_out, h);
        else m_enc.binaryHeader(m_out, h);
        m_deadline = now + m_opt.timing.blockTimeout;
    }
    void sendZrinit(Clock::time_point now) {
        m_phase = Phase::WaitFile;
        std::uint8_t zf0 = CANFDX | CANOVIO | CANFC32;
        if (m_opt.escapeControl) zf0 |= ESCCTL;
        sendHeader(Header::flags(ZRINIT, zf0), now);  // buffer size 0: the sender may stream
        m_dec.expectHeader();
    }
    void resend(Clock::time_point now) {
        if (m_phase == Phase::Data || m_phase == Phase::WaitData) {
            sendHeader(Header::make(ZRPOS, static_cast<std::uint32_t>(m_rxpos)), now);
            m_phase = Phase::WaitData;
            m_dec.expectHeader();
            return;
        }
        sendHeader(m_last, now, m_lastHex);
    }

    void handle(const Decoder::Event& ev, Clock::time_point now) {
        switch (ev.kind) {
            case Decoder::Event::HeaderBad:
                ++m_progress.errors;
                if (m_phase == Phase::Data || m_phase == Phase::WaitData) {
                    resend(now);
                } else {
                    sendHeader(Header::make(ZNAK), now);
                }
                return;
            case Decoder::Event::DataBad:
                ++m_progress.errors;
                if (++m_retries > m_opt.timing.maxRetries) {
                    abortWith("too many damaged data packets");
                    return;
                }
                if (m_phase == Phase::FileInfo || m_phase == Phase::SinitData) {
                    sendHeader(Header::make(ZNAK), now);
                } else {
                    resend(now);  // ZRPOS: continue at the last good position
                }
                return;
            case Decoder::Event::Data: onData(ev.end, now); return;
            case Decoder::Event::HeaderOk: onHeader(ev.header, now); return;
            default: return;
        }
    }

    void onHeader(const Header& h, Clock::time_point now) {
        switch (h.type) {
            case ZRQINIT:
                if (m_phase == Phase::WaitFile) sendZrinit(now);
                return;
            case ZSINIT:
                m_phase = Phase::SinitData;
                m_dec.expectData(m_dec.lastHeader32());
                return;
            case ZFILE:
                m_sawFile = true;
                // The sender may repeat ZFILE when our answer was slow or lost; the subpacket tells whether it is the same.
                m_repeatFrom = m_fileOpen && (m_phase == Phase::WaitData || m_phase == Phase::WaitCrc) ? std::optional<Phase>(m_phase) : std::nullopt;
                m_phase = Phase::FileInfo;
                m_dec.expectData(m_dec.lastHeader32());
                return;
            case ZCRC:
                if (m_phase == Phase::WaitCrc) verifyResume(h.position(), now);
                return;
            case ZDATA:
                if (m_phase != Phase::WaitData && m_phase != Phase::Data) return;
                if (h.position() != static_cast<std::uint32_t>(m_rxpos)) {
                    ++m_progress.errors;
                    resend(now);  // not where we are: ask again
                    return;
                }
                m_phase = Phase::Data;
                m_retries = 0;
                m_dec.expectData(m_dec.lastHeader32());
                m_deadline = now + m_opt.timing.blockTimeout;
                return;
            case ZEOF:
                if ((m_phase == Phase::Data || m_phase == Phase::WaitData) && h.position() == static_cast<std::uint32_t>(m_rxpos)) {
                    const bool complete = !m_expected || *m_expected == m_rxpos;
                    closeFile(complete);
                    if (complete) countFileDone();
                    sendZrinit(now);
                }
                return;  // a ZEOF for another position is ignored (spec)
            case ZFIN:
                closeFile(false);
                sendHeader(Header::make(ZFIN), now);
                m_phase = Phase::Finishing;
                m_deadline = now + std::chrono::milliseconds(1000);
                return;
            case ZCOMMAND:
                // A remote command for this machine: never executed, the session is aborted.
                abortWith("the remote side asked this computer to run a command (ZCOMMAND); refused");
                return;
            case ZFREECNT:
                sendHeader(Header::make(ZACK, 0), now);
                return;
            case ZCHALLENGE:
                sendHeader(Header::make(ZACK, h.position()), now);
                return;
            case ZNAK:
                resend(now);
                return;
            case ZABORT:
            case ZFERR:
            case ZCAN:
                closeFile(false);
                cancelledByRemote();
                return;
            default:
                return;  // ZACK, ZSKIP ... are not addressed to a receiver
        }
    }

    void onData(char end, Clock::time_point now) {
        if (m_phase == Phase::SinitData) {
            m_dec.nextSubpacket();
            sendHeader(Header::make(ZACK, 1), now);
            m_phase = Phase::WaitFile;
            return;
        }
        if (m_phase == Phase::FileInfo) {
            const FileInfo info = parseFileHeader(m_dec.data());
            m_dec.nextSubpacket();
            m_dec.expectHeader();
            if (info.name.empty()) {
                abortWith("the sender offered a file without a name");
                return;
            }
            if (m_repeatFrom && info.name == m_info.name) {  // the same offer again: repeat our answer
                m_phase = *m_repeatFrom;
                m_repeatFrom.reset();
                sendHeader(m_last, now, m_lastHex);
                return;
            }
            m_repeatFrom.reset();
            if (m_fileOpen) closeFile(false);  // a new offer while a file was open: the old one ended early
            m_info = info;
            m_progress.file = info.name;
            m_progress.total = info.size;
            m_progress.done = 0;
            m_progress.resumedFrom = 0;
            m_expected = info.size;
            if (auto d = m_sink.offer(info)) {
                answerFile(*d, now);
            } else {
                m_state = State::AwaitingDecision;
                m_deadline.reset();
            }
            return;
        }
        if (m_phase != Phase::Data) {
            m_dec.nextSubpacket();
            return;
        }
        const std::string& data = m_dec.data();
        if (!data.empty()) {
            if (!m_sink.write(data)) {
                abortWith("the local file could not be written");
                return;
            }
            m_rxpos += data.size();
            m_progress.done = m_rxpos;
        }
        m_dec.nextSubpacket();
        m_retries = 0;
        m_deadline = now + m_opt.timing.blockTimeout;
        if (end == ZCRCQ || end == ZCRCW) sendHeader(Header::make(ZACK, static_cast<std::uint32_t>(m_rxpos)), now);
        if (end == ZCRCE || end == ZCRCW) m_phase = Phase::WaitData;  // a header (ZDATA or ZEOF) follows
    }

    void answerFile(const Decision& d, Clock::time_point now) {
        if (d.action == Decision::Action::Cancel) {
            abortWith("the transfer was declined");
            return;
        }
        if (d.action == Decision::Action::Skip) {
            ++m_progress.filesSkipped;
            sendHeader(Header::make(ZSKIP), now);
            m_phase = Phase::WaitFile;
            return;
        }
        m_fileOpen = true;
        m_rxpos = 0;
        const std::uint64_t partial = m_sink.partialSize();
        if (partial > 0 && partial < 0xFFFFFFFFull && (!m_expected || partial <= *m_expected)) {
            // Crash recovery: resume only if the sender's CRC of the same range matches the kept bytes.
            m_partial = partial;
            m_phase = Phase::WaitCrc;
            sendHeader(Header::make(ZCRC, static_cast<std::uint32_t>(partial)), now);
            return;
        }
        if (partial > 0) m_sink.discardPartial();  // not verifiable (longer than the file): never continued
        m_phase = Phase::WaitData;
        sendHeader(Header::make(ZRPOS, 0), now);
    }

    void verifyResume(std::uint32_t senderCrc, Clock::time_point now) {
        if (m_sink.partialCrc32(m_partial) == senderCrc) {
            m_rxpos = m_partial;
            m_progress.resumedFrom = m_partial;
            m_progress.done = m_partial;
        } else {
            m_rxpos = 0;
            m_partial = 0;
            m_sink.discardPartial();
        }
        m_phase = Phase::WaitData;
        sendHeader(Header::make(ZRPOS, static_cast<std::uint32_t>(m_rxpos)), now);
    }

    ReceiverSink& m_sink;
    ZmodemOptions m_opt;
    Encoder m_enc;
    Decoder m_dec;
    Phase m_phase = Phase::WaitFile;
    Header m_last;
    bool m_lastHex = true;
    bool m_sawFile = false;
    bool m_fileOpen = false;
    FileInfo m_info;
    std::optional<std::uint64_t> m_expected;
    std::uint64_t m_rxpos = 0;
    std::uint64_t m_partial = 0;
    int m_retries = 0;
    int m_overAndOut = 0;
    Clock::time_point m_startDeadline{};
    std::optional<Phase> m_repeatFrom;  // a ZFILE arrived while this file was already accepted
};

}  // namespace

// ------------------------------------------------------------------------------------------ sender

class ZmodemSender final : public Engine {
public:
    ZmodemSender(SenderSource& source, ZmodemOptions options) : m_source(source), m_opt(options) {
        m_enc.escapeControl = options.escapeControl;
    }

    void start(Clock::time_point now) override {
        m_startDeadline = now + m_opt.timing.startTimeout;
        sendHex(Header::make(ZRQINIT), now);  // the receiver answers with ZRINIT (again, if it already sent one)
        m_phase = Phase::WaitInit;
    }

    void receive(std::string_view in, Clock::time_point now) override {
        for (std::size_t i = 0; i < in.size(); ++i) {
            const char ch = in[i];
            if (finished()) {
                keepTrailing(in.substr(i));
                return;
            }
            const auto ev = m_dec.feed(ch);
            if (ev.kind == Decoder::Event::Cancel) {
                closeFile(false);
                cancelledByRemote();
                return;
            }
            if (ev.kind == Decoder::Event::HeaderOk) onHeader(ev.header, now);
            else if (ev.kind == Decoder::Event::HeaderBad) ++m_progress.errors;
        }
    }

    void tick(Clock::time_point now) override {
        if (finished() || !m_deadline || now < *m_deadline) return;
        if (m_phase == Phase::WaitInit && now >= m_startDeadline) {
            abortWith("the receiver did not start within " + std::to_string(m_opt.timing.startTimeout.count() / 1000) + " s");
            return;
        }
        if (m_phase == Phase::Streaming) {
            // Nothing to wait for while streaming (the receiver answers only on errors, with ZRPOS). Repeating a header
            // here would put it into the middle of the data stream and damage it: this was the cause of every failed
            // long upload to lrz (a stale frame after 10 s, then a ZRPOS storm). A stalled connection is ended by the
            // transport or by the user.
            m_deadline = now + m_opt.timing.blockTimeout;
            return;
        }
        if (++m_retries > m_opt.timing.maxRetries) {
            abortWith("the receiver stopped responding");
            return;
        }
        ++m_progress.errors;
        m_out += m_lastFrame;  // repeat the last header (with its subpacket)
        // (m_fileOfferedAt keeps the first offer: an answer may belong to either copy, so the round trip is measured
        // from the first one, as Karn's rule does; this errs towards a longer copy window.)
        m_deadline = now + (m_phase == Phase::WaitInit ? m_opt.timing.startRetry : m_opt.timing.blockTimeout);
    }

    [[nodiscard]] bool wantsToProduce() const noexcept override { return !finished() && m_phase == Phase::Streaming; }

    /// Generates data subpackets while streaming, up to `budget` bytes of output.
    void produce(std::size_t budget, Clock::time_point now) {
        if (finished() || m_phase != Phase::Streaming) return;
        std::vector<char> buffer(m_opt.subpacket);
        while (m_out.size() < budget && m_phase == Phase::Streaming) {
            bool error = false;
            std::size_t got = 0;
            while (got < buffer.size()) {
                const std::size_t n = m_source.read(buffer.data() + got, buffer.size() - got, error);
                if (error || n == 0) break;
                got += n;
            }
            if (error) {
                abortWith("the local file could not be read");
                return;
            }
            const bool atEnd = got < buffer.size();
            m_txpos += got;
            m_progress.done = m_txpos;
            const bool window = m_rxBuffer > 0 && m_txpos - m_ackedPos >= m_rxBuffer;
            const char end = atEnd ? ZCRCE : (window ? ZCRCW : ZCRCG);
            m_enc.subpacket(m_out, std::string_view(buffer.data(), got), end);
            if (atEnd) {
                Header eof = Header::make(ZEOF, static_cast<std::uint32_t>(m_txpos));
                std::string frame;
                m_enc.binaryHeader(frame, eof);
                m_out += frame;
                m_lastFrame = frame;
                m_phase = Phase::WaitEofAck;
                m_retries = 0;
                m_deadline = now + m_opt.timing.blockTimeout;
            } else if (window) {
                m_phase = Phase::WaitAck;  // the receiver's buffer is full: wait for its ZACK
                m_deadline = now + m_opt.timing.blockTimeout;
            }
        }
    }

private:
    enum class Phase { WaitInit, WaitFilePos, Streaming, WaitAck, WaitEofAck, WaitFin };

    void abortWith(std::string message) {
        closeFile(false);
        sendCancel();
        fail(std::move(message));
    }
    void closeFile(bool complete) {
        if (m_fileOpen) m_source.fileDone(complete);
        m_fileOpen = false;
    }
    void sendHex(const Header& h, Clock::time_point now) {
        std::string frame;
        m_enc.hexHeader(frame, h);
        m_out += frame;
        m_lastFrame = frame;
        m_retries = 0;
        m_deadline = now + m_opt.timing.blockTimeout;
    }

    void offerNext(Clock::time_point now) {
        auto info = m_source.nextFile();
        if (!info) {
            sendHex(Header::make(ZFIN), now);
            m_phase = Phase::WaitFin;
            return;
        }
        if (info->size && *info->size >= 0xFFFFFFFFull) {
            m_source.fileDone(false);
            abortWith("\"" + info->name + "\" is 4 GiB or larger, which ZMODEM cannot address");
            return;
        }
        m_fileOpen = true;
        m_info = *info;
        m_progress.file = info->name;
        m_progress.total = info->size;
        m_progress.done = 0;
        m_progress.resumedFrom = 0;
        m_firstPos = true;
        std::string frame;
        m_enc.binaryHeader(frame, Header::flags(ZFILE, ZCBIN));
        m_enc.subpacket(frame, makeFileHeader(*info), ZCRCW);
        m_out += frame;
        m_lastFrame = frame;
        m_retries = 0;
        m_fileOfferedAt = now;
        m_phase = Phase::WaitFilePos;
        m_deadline = now + m_opt.timing.blockTimeout;
    }

    void startData(std::uint32_t position, Clock::time_point now) {
        if (!m_source.seek(position)) {
            abortWith("the local file cannot be positioned for the receiver");
            return;
        }
        if (m_firstPos && position > 0) m_progress.resumedFrom = position;
        m_firstPos = false;
        m_txpos = position;
        m_ackedPos = position;
        m_progress.done = position;
        std::string frame;
        m_enc.binaryHeader(frame, Header::make(ZDATA, position));
        m_out += frame;
        m_phase = Phase::Streaming;
        m_retries = 0;
        m_deadline = now + m_opt.timing.blockTimeout;
    }

    void onHeader(const Header& h, Clock::time_point now) {
        switch (h.type) {
            case ZRINIT:
                m_rxBuffer = static_cast<std::uint32_t>(h.p[0]) | (static_cast<std::uint32_t>(h.p[1]) << 8);
                m_enc.crc32 = (h.p[3] & CANFC32) != 0;
                if ((h.p[3] & ESCCTL) != 0) m_enc.escapeControl = true;
                if (m_phase == Phase::WaitInit) {
                    offerNext(now);
                } else if (m_phase == Phase::WaitFilePos) {
                    // Usually a duplicate (the receiver answered our ZRQINIT twice). Like sz, offer the same file again
                    // only if no answer to the ZFILE follows shortly.
                    const auto soon = now + std::chrono::milliseconds(500);
                    if (!m_deadline || soon < *m_deadline) m_deadline = soon;
                } else if (m_phase == Phase::WaitEofAck) {
                    closeFile(true);
                    countFileDone();
                    offerNext(now);
                }
                return;
            case ZRPOS:
                if (m_phase == Phase::WaitFilePos && m_fileOfferedAt) {
                    // The round trip of this connection: ZFILE out, its answer back (for the copy window below).
                    m_roundTrip = std::chrono::duration_cast<std::chrono::milliseconds>(now - *m_fileOfferedAt);
                }
                if (m_phase == Phase::WaitFilePos || m_phase == Phase::Streaming || m_phase == Phase::WaitAck || m_phase == Phase::WaitEofAck) {
                    if (m_phase != Phase::WaitFilePos) {
                        // Error recovery. A receiver that saw several damaged packets asks several times before our
                        // restart reaches it; restarting again for each copy would put a new ZDATA header into the
                        // middle of the previous restart and damage it in turn (a ZRPOS storm that ends in a cancel).
                        // Like sz's purge after a resync: a request for the position just restarted at, within the
                        // window, is a copy and is ignored. A real repeat after the window restarts again, a bounded
                        // number of times.
                        const auto window = std::max<std::chrono::milliseconds>(kRestartWindow, 3 * m_roundTrip);
                        const bool copy = m_lastRestart && h.position() == m_lastRestartPos && now - *m_lastRestart < window;
                        if (copy) return;
                        if (m_lastRestart && h.position() == m_lastRestartPos) {
                            if (++m_sameRestarts > m_opt.timing.maxRetries) {
                                abortWith("the receiver keeps asking for position " + std::to_string(h.position()));
                                return;
                            }
                        } else {
                            m_sameRestarts = 0;
                        }
                        ++m_progress.errors;
                    } else {
                        m_sameRestarts = 0;
                    }
                    // The first answer to ZFILE counts too: a receiver that got our ZFILE twice answers twice.
                    m_lastRestart = now;
                    m_lastRestartPos = h.position();
                    startData(h.position(), now);
                }
                return;
            case ZACK:
                if (m_phase == Phase::WaitAck) {
                    m_ackedPos = h.position();
                    m_phase = Phase::Streaming;
                    m_retries = 0;
                    m_deadline = now + m_opt.timing.blockTimeout;
                } else if (m_phase == Phase::Streaming) {
                    m_ackedPos = std::max<std::uint64_t>(m_ackedPos, h.position());
                }
                return;
            case ZSKIP:
                if (m_phase == Phase::WaitFilePos || m_phase == Phase::Streaming || m_phase == Phase::WaitAck) {
                    closeFile(false);
                    ++m_progress.filesSkipped;
                    offerNext(now);
                }
                return;
            case ZCRC: {
                // The receiver checks a kept partial: CRC-32 of our first `position` bytes (0 = the whole file).
                std::uint64_t length = h.position();
                if (length == 0) length = m_info.size.value_or(0);
                const std::uint32_t crc = m_source.crc32(length);
                std::string frame;
                m_enc.binaryHeader(frame, Header::make(ZCRC, crc));
                m_out += frame;
                m_deadline = now + m_opt.timing.blockTimeout;
                return;
            }
            case ZNAK:
                m_out += m_lastFrame;
                return;
            case ZFIN:
                if (m_phase == Phase::WaitFin) {
                    m_out += "OO";
                    done();
                }
                return;
            case ZABORT:
            case ZFERR:
            case ZCAN:
                closeFile(false);
                cancelledByRemote();
                return;
            default: return;
        }
    }

    SenderSource& m_source;
    ZmodemOptions m_opt;
    Encoder m_enc;
    Decoder m_dec;
    Phase m_phase = Phase::WaitInit;
    std::string m_lastFrame;
    FileInfo m_info;
    bool m_fileOpen = false;
    bool m_firstPos = true;
    std::uint64_t m_txpos = 0;
    std::uint64_t m_ackedPos = 0;
    std::uint32_t m_rxBuffer = 0;
    int m_retries = 0;
    Clock::time_point m_startDeadline{};
    static constexpr std::chrono::milliseconds kRestartWindow{1000};  // at least; 3 round trips on slow links
    std::optional<Clock::time_point> m_fileOfferedAt;
    std::chrono::milliseconds m_roundTrip{0};
    std::optional<Clock::time_point> m_lastRestart;  // the last restart requested by a ZRPOS (error recovery)
    std::uint32_t m_lastRestartPos = 0;
    int m_sameRestarts = 0;
};

std::unique_ptr<Engine> makeZmodemReceiver(ReceiverSink& sink, ZmodemOptions options) {
    return std::make_unique<ZReceiver>(sink, options);
}

std::unique_ptr<Engine> makeZmodemSender(SenderSource& source, ZmodemOptions options) {
    return std::make_unique<ZmodemSender>(source, options);
}

void produce(Engine& engine, std::size_t budget, Clock::time_point now) {
    if (auto* sender = dynamic_cast<ZmodemSender*>(&engine)) sender->produce(budget, now);
}

ZmodemDetector::Result ZmodemDetector::feed(std::string_view data) {
    static constexpr std::string_view kSignature("**\x18" "B0", 5);
    Result r;
    std::string window = m_tail;
    window.append(data);
    const std::size_t at = window.find(kSignature);
    if (at == std::string::npos || at + kSignature.size() >= window.size()) {
        // Keep enough for a signature split across chunks (incomplete one included).
        const std::size_t keep = std::min<std::size_t>(window.size(), kSignature.size() + 1);
        m_tail = window.substr(window.size() - keep);
        return r;
    }
    const char t = window[at + kSignature.size()];
    const std::size_t carried = window.size() - data.size();  // bytes that came from the previous chunk
    r.offset = at >= carried ? at - carried : 0;
    m_tail.clear();
    if (t == '0') r.kind = Detected::RemoteSends;
    else if (t == '1') r.kind = Detected::RemoteReceives;
    return r;
}

}  // namespace st::xfer

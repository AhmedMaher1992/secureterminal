// Phase 10 part 5: the X/Y/ZMODEM engines as pure state machines. Pairs of engines talk through an in-memory link that
// can corrupt, drop and delay bytes, under a simulated clock: checksum/CRC/1K XMODEM, YMODEM batches, ZMODEM with
// CRC-16 and CRC-32, ZDLE escaping (with and without escaping control characters), error recovery, crash recovery verified
// by ZCRC, cancel (5 x CAN) from either side, timeouts, hostile headers (ZCOMMAND, oversized subpackets, bad CRC) and a
// deterministic fuzz of every receiver and sender.
#include <QRandomGenerator>
#include <QtTest>

#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTimer>

#include <deque>
#include <fstream>
#include <iterator>
#include <map>

#include "sftp/SftpTypes.h"
#include "xfer/Crc.h"
#include "xfer/Engine.h"
#include "xfer/FileHeader.h"
#include "xfer/TransferFiles.h"
#include "xfer/TransferWorker.h"
#include "xfer/Zmodem.h"

using namespace st::xfer;
using namespace std::chrono_literals;

namespace {

struct MemFile {
    std::string name;
    std::string data;
};

/// Receiving side: keeps files in memory, answers offers from a policy, keeps a partial for crash recovery.
class MemSink final : public ReceiverSink {
public:
    std::map<std::string, std::string> files;
    std::map<std::string, bool> complete;
    std::function<std::optional<Decision>(const FileInfo&)> policy = [](const FileInfo&) { return Decision{}; };
    std::string partial;  // a kept partial for the next offered file (crash recovery)
    std::vector<FileInfo> offers;
    bool failWrites = false;
    int discarded = 0;

    std::optional<Decision> offer(const FileInfo& info) override {
        offers.push_back(info);
        current = info.name.empty() ? std::string("xmodem.bin") : info.name;
        auto d = policy(info);
        if (d && d->action == Decision::Action::Accept) files[current] = partial;
        return d;
    }
    std::uint64_t partialSize() override { return partial.size(); }
    std::uint32_t partialCrc32(std::uint64_t length) override { return crc32(std::string_view(partial).substr(0, length)); }
    void discardPartial() override {
        ++discarded;
        files[current].clear();
        partial.clear();
    }
    bool write(std::string_view data) override {
        if (failWrites) return false;
        files[current].append(data);
        return true;
    }
    void fileDone(bool ok) override {
        complete[current] = ok;
        partial.clear();
    }
    std::string current;
};

class MemSource final : public SenderSource {
public:
    std::vector<MemFile> batch;
    std::size_t next = 0;
    std::size_t pos = 0;
    int done = 0;
    int crcRequests = 0;
    std::optional<FileInfo> nextFile() override {
        if (next >= batch.size()) return std::nullopt;
        cur = &batch[next++];
        pos = 0;
        FileInfo info;
        info.name = cur->name;
        info.size = cur->data.size();
        info.modified = 1700000000;
        info.mode = 0100644;
        return info;
    }
    std::size_t read(char* buffer, std::size_t capacity, bool& error) override {
        error = false;
        const std::size_t n = std::min(capacity, cur->data.size() - pos);
        std::memcpy(buffer, cur->data.data() + pos, n);
        pos += n;
        return n;
    }
    bool seek(std::uint64_t offset) override {
        if (offset > cur->data.size()) return false;
        pos = static_cast<std::size_t>(offset);
        return true;
    }
    std::uint32_t crc32(std::uint64_t length) override {
        ++crcRequests;
        return st::xfer::crc32(std::string_view(cur->data).substr(0, length));
    }
    void fileDone(bool) override { ++done; }
    MemFile* cur = nullptr;
};

// A hex header as another ZMODEM implementation (or a hostile peer) may send it: "**" ZDLE 'B', 14 hex digits, CR LF XON.
std::string hexFrame(std::uint8_t type, std::uint32_t pos = 0, std::uint8_t zf0 = 0) {
    std::uint8_t b[5] = {type, static_cast<std::uint8_t>(pos), static_cast<std::uint8_t>(pos >> 8), static_cast<std::uint8_t>(pos >> 16),
                         static_cast<std::uint8_t>(pos >> 24)};
    if (zf0 != 0) b[4] = zf0;
    const std::uint16_t crc = crc16(std::string_view(reinterpret_cast<const char*>(b), 5));
    char hex[32];
    std::snprintf(hex, sizeof hex, "%02x%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], crc >> 8, crc & 0xFF);
    return std::string("**\x18" "B") + hex + "\r\x8a\x11";
}
// A CRC-16 data subpacket (ZDLE escaping of the always-escaped characters).
std::string crc16Subpacket(const std::string& data, char end) {
    std::string out;
    auto put = [&out](std::uint8_t c) {
        if (c == 0x18 || c == 0x10 || c == 0x11 || c == 0x13 || c == 0x90 || c == 0x91 || c == 0x93) {
            out += '\x18';
            out += static_cast<char>(c ^ 0x40);
        } else {
            out += static_cast<char>(c);
        }
    };
    for (char c : data) put(static_cast<std::uint8_t>(c));
    out += '\x18';
    out += end;
    const std::uint16_t crc = crc16(data + end);
    put(static_cast<std::uint8_t>(crc >> 8));
    put(static_cast<std::uint8_t>(crc & 0xFF));
    return out;
}

std::string randomBytes(QRandomGenerator& rng, std::size_t n) {
    std::string s(n, '\0');
    for (auto& c : s) c = static_cast<char>(rng.bounded(256));
    return s;
}

/// Runs two engines against each other. `damage` may alter the bytes in flight (per direction).
struct Link {
    Engine& a;  // sender
    Engine& b;  // receiver
    Clock::time_point now = Clock::time_point{} + 1000h;
    std::function<void(std::string&, bool toReceiver)> damage;
    std::size_t budget = 64 * 1024;
    std::uint64_t bytesAtoB = 0;
    bool started = false;  // set when the test started the engines itself

    bool run(std::chrono::seconds limit = 600s) {
        if (!started) {
            a.start(now);
            b.start(now);
            started = true;
        }
        const auto end = now + limit;
        while (now < end && !(a.finished() && b.finished())) {
            produce(a, budget, now);
            std::string ab = a.takeOutput();
            std::string ba = b.takeOutput();
            if (damage) {
                damage(ab, true);
                damage(ba, false);
            }
            if (qEnvironmentVariableIsSet("ST_XFER_TRACE")) {  // debugging aid: the first bytes of each direction
                auto show = [](const std::string& s) {
                    QByteArray b = QByteArray::fromStdString(s.substr(0, 48)).toHex(' ');
                    return QString::fromLatin1(b) + (s.size() > 48 ? QStringLiteral(" ... (%1)").arg(s.size()) : QString());
                };
                if (!ab.empty()) qDebug().noquote() << "t" << (now.time_since_epoch().count() / 1000000) % 100000 << "A>B" << show(ab);
                if (!ba.empty()) qDebug().noquote() << "t" << (now.time_since_epoch().count() / 1000000) % 100000 << "B>A" << show(ba);
            }
            bytesAtoB += ab.size();
            if (!ab.empty()) b.receive(ab, now);
            if (!ba.empty()) a.receive(ba, now);
            if (ab.empty() && ba.empty() && !a.hasOutput() && !b.hasOutput()) {
                // Nothing in flight: jump to the next deadline.
                std::optional<Clock::time_point> next;
                for (Engine* e : {&a, &b}) {
                    if (auto d = e->deadline(); d && (!next || *d < *next)) next = d;
                }
                now = next ? std::max(now + 1ms, *next) : now + 100ms;
            }
            a.tick(now);
            b.tick(now);
        }
        return a.finished() && b.finished();
    }
};

}  // namespace

class TestXfer : public QObject {
    Q_OBJECT
private slots:
    void crcsMatchKnownVectors() {
        QCOMPARE(crc16("123456789"), std::uint16_t(0x31C3));  // CRC-16/XMODEM check value
        QCOMPARE(crc32("123456789"), std::uint32_t(0xCBF43926));
        QCOMPARE(checksum8(std::string("\x01\x02\xff", 3)), std::uint8_t(0x02));
        const FileInfo h = parseFileHeader(std::string("a b.txt\0" "1234 14526000000 100644 0 3 9999", 41));
        QCOMPARE(QString::fromStdString(h.name), QString("a b.txt"));
        QCOMPARE(h.size.value_or(0), std::uint64_t(1234));
        QCOMPARE(h.modified.value_or(0), std::int64_t(01'4526'000'000));
        QCOMPARE(h.mode, std::uint32_t(0100644));
        QVERIFY(!parseFileHeader(std::string("x\0" "99999999999999999999999", 26)).size.has_value());  // overflow
        QVERIFY(!parseFileHeader("only-a-name").size.has_value());
    }

    void xmodemVariantsRoundTrip() {
        QRandomGenerator rng(1);
        for (const bool crc : {false, true}) {
            for (const bool k1 : {false, true}) {
                MemSource src;
                src.batch = {{"x.bin", randomBytes(rng, 5000)}};
                MemSink sink;
                XmodemOptions o;
                o.crc = crc;
                o.block1k = k1;
                auto tx = makeXmodemSender(src, o);
                auto rx = makeXmodemReceiver(sink, o);
                Link link{*tx, *rx};
                QVERIFY(link.run());
                QVERIFY2(tx->state() == Engine::State::Done, tx->error().c_str());
                QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
                // XMODEM pads the last block with SUB: the data is a prefix, the rest is padding.
                const std::string& got = sink.files["xmodem.bin"];
                QCOMPARE(QByteArray::fromStdString(got.substr(0, 5000)), QByteArray::fromStdString(src.batch[0].data));
                QVERIFY(std::all_of(got.begin() + 5000, got.end(), [](char c) { return c == 0x1A; }));
                QCOMPARE(got.size() % (k1 && crc ? 1024u : 128u) == 0 || got.size() % 128 == 0, true);
            }
        }
    }

    void xmodemRecoversFromCorruptionAndDrops() {
        QRandomGenerator rng(2);
        MemSource src;
        src.batch = {{"x.bin", randomBytes(rng, 40000)}};
        MemSink sink;
        auto tx = makeXmodemSender(src, {true, true, {}});
        auto rx = makeXmodemReceiver(sink, {true, true, {}});
        Link link{*tx, *rx};
        int hits = 0;
        link.damage = [&](std::string& bytes, bool toReceiver) {
            if (bytes.empty() || rng.bounded(6) != 0) return;
            ++hits;
            if (toReceiver && rng.bounded(2) == 0) bytes[static_cast<std::size_t>(rng.bounded(static_cast<int>(bytes.size())))] ^= 0x20;
            else bytes.clear();  // dropped (an ACK or a whole block)
        };
        QVERIFY(link.run());
        QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        QVERIFY(hits > 0 && rx->progress().errors + tx->progress().errors > 0);
        QCOMPARE(QByteArray::fromStdString(sink.files["xmodem.bin"].substr(0, 40000)), QByteArray::fromStdString(src.batch[0].data));
    }

    void ymodemBatchCarriesNamesSizesAndEndsCleanly() {
        QRandomGenerator rng(3);
        MemSource src;
        src.batch = {{"one.txt", randomBytes(rng, 3000)}, {"empty.dat", ""}, {"two.bin", randomBytes(rng, 70000)}};
        MemSink sink;
        auto tx = makeYmodemSender(src);
        auto rx = makeYmodemReceiver(sink);
        Link link{*tx, *rx};
        QVERIFY(link.run());
        QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        QVERIFY2(tx->state() == Engine::State::Done, tx->error().c_str());
        QCOMPARE(sink.offers.size(), std::size_t(3));
        for (const auto& f : src.batch) {
            QCOMPARE(QByteArray::fromStdString(sink.files[f.name]), QByteArray::fromStdString(f.data));  // exact size: no padding
            QVERIFY(sink.complete[f.name]);
        }
        QCOMPARE(rx->progress().filesDone, 3);
    }

    void zmodemRoundTripsWithCrc32AndCrc16AndEscaping() {
        QRandomGenerator rng(4);
        for (const bool escapeControl : {false, true}) {
            MemSource src;
            std::string tricky;
            for (int i = 0; i < 4096; ++i) tricky += static_cast<char>(i % 256);  // every byte value, ZDLE included
            src.batch = {{"all-bytes.bin", tricky}, {"big.bin", randomBytes(rng, 300000)}, {"zero.bin", ""}};
            MemSink sink;
            ZmodemOptions o;
            o.escapeControl = escapeControl;
            auto tx = makeZmodemSender(src, o);
            auto rx = makeZmodemReceiver(sink, o);
            Link link{*tx, *rx};
            QVERIFY(link.run());
            QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
            QVERIFY2(tx->state() == Engine::State::Done, tx->error().c_str());
            for (const auto& f : src.batch) {
                QCOMPARE(QByteArray::fromStdString(sink.files[f.name]), QByteArray::fromStdString(f.data));
                QVERIFY(sink.complete[f.name]);
            }
            if (escapeControl) {
                // With ESCCTL no raw control character may travel (paths that translate CR/LF survive).
                MemSource one;
                one.batch = {{"c.bin", tricky}};
                MemSink s2;
                auto t2 = makeZmodemSender(one, o);
                auto r2 = makeZmodemReceiver(s2, o);
                Link l2{*t2, *r2};
                bool clean = true;
                l2.damage = [&](std::string& bytes, bool toReceiver) {
                    if (!toReceiver) return;
                    for (char c : bytes) {
                        const auto u = static_cast<unsigned char>(c);
                        if ((u < 0x20 && u != 0x18 && u != '\r' && u != 0x11) || u == '\n') clean = false;
                    }
                };
                QVERIFY(l2.run());
                QVERIFY(clean);
                QCOMPARE(QByteArray::fromStdString(s2.files["c.bin"]), QByteArray::fromStdString(tricky));
            }
        }
    }

    void zmodemRecoversFromDamageWithZrpos() {
        QRandomGenerator rng(5);
        MemSource src;
        src.batch = {{"noisy.bin", randomBytes(rng, 500000)}};
        MemSink sink;
        auto tx = makeZmodemSender(src);
        auto rx = makeZmodemReceiver(sink);
        Link link{*tx, *rx};
        link.budget = 8192;
        int hits = 0;
        link.damage = [&](std::string& bytes, bool toReceiver) {
            if (!toReceiver || bytes.size() < 100 || rng.bounded(5) != 0) return;
            ++hits;
            bytes[static_cast<std::size_t>(rng.bounded(static_cast<int>(bytes.size())))] ^= 0x55;
        };
        QVERIFY(link.run());
        QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        QVERIFY(hits > 0 && rx->progress().errors > 0);
        QCOMPARE(QByteArray::fromStdString(sink.files["noisy.bin"]), QByteArray::fromStdString(src.batch[0].data));
    }

    // A slow stream that lasts much longer than the block timeout: the sender must not repeat a header into the data
    // (every long upload to lrz failed this way: after 10 s a stale frame landed in the stream).
    void longStreamingNeverInterruptsTheData() {
        QRandomGenerator rng(16);
        MemSource src;
        src.batch = {{"slow.bin", randomBytes(rng, 600'000)}};
        MemSink sink;
        auto tx = makeZmodemSender(src);
        auto rx = makeZmodemReceiver(sink);
        Clock::time_point now{};
        tx->start(now);
        rx->start(now);
        for (int i = 0; i < 5000 && !(tx->finished() && rx->finished()); ++i) {
            produce(*tx, 4096, now);  // about 4 KiB per simulated second: the file takes ~150 s
            const std::string ab = tx->takeOutput(), ba = rx->takeOutput();
            if (!ab.empty()) rx->receive(ab, now);
            if (!ba.empty()) tx->receive(ba, now);
            now += 1s;
            tx->tick(now);
            rx->tick(now);
        }
        QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        QCOMPARE(rx->progress().errors, 0);  // not one damaged packet: the data stream was never interrupted
        // On a link with a 1 s round trip the ZFILE is offered once more (the receiver's duplicate ZRINIT, then no answer
        // within 500 ms); that is the only repetition allowed.
        QVERIFY(tx->progress().errors <= 1);
        QCOMPARE(QByteArray::fromStdString(sink.files["slow.bin"]), QByteArray::fromStdString(src.batch[0].data));
    }

    // A receiver that saw several damaged packets asks to resume (ZRPOS) several times before the restart reaches it.
    // Copies of that request must not restart the stream again (each restart would damage the previous one: a ZRPOS
    // storm that ends with the receiver giving up, as lrz did at 28 MB of a 400 MiB upload before this was fixed).
    void duplicatedResumeRequestsDoNotCauseAStorm() {
        QRandomGenerator rng(15);
        MemSource src;
        src.batch = {{"storm.bin", randomBytes(rng, 3'000'000)}};
        MemSink sink;
        auto tx = makeZmodemSender(src);
        auto rx = makeZmodemReceiver(sink);
        Link link{*tx, *rx};
        link.budget = 16384;
        int damaged = 0;
        link.damage = [&](std::string& bytes, bool toReceiver) {
            if (toReceiver) {
                if (bytes.size() > 1000 && rng.bounded(12) == 0) {
                    ++damaged;
                    bytes[static_cast<std::size_t>(rng.bounded(static_cast<int>(bytes.size())))] ^= 0x41;
                }
            } else {
                bytes = bytes + bytes + bytes;  // every answer arrives three times
            }
        };
        QVERIFY(link.run());
        QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        QVERIFY2(tx->state() == Engine::State::Done, tx->error().c_str());
        QVERIFY(damaged > 0);
        QCOMPARE(QByteArray::fromStdString(sink.files["storm.bin"]), QByteArray::fromStdString(src.batch[0].data));
        // The sender restarted about once per damaged packet, not three times.
        QVERIFY2(tx->progress().errors <= damaged + 2, qPrintable(QString("%1 restarts for %2 damaged packets").arg(tx->progress().errors).arg(damaged)));
    }

    // Crash recovery: a kept partial is continued only when the sender's CRC of the same range matches.
    void zmodemResumesAVerifiedPartialAndRestartsAWrongOne() {
        QRandomGenerator rng(6);
        const std::string data = randomBytes(rng, 200000);
        {
            MemSource src;
            src.batch = {{"resume.bin", data}};
            MemSink sink;
            sink.partial = data.substr(0, 120000);
            auto tx = makeZmodemSender(src);
            auto rx = makeZmodemReceiver(sink);
            Link link{*tx, *rx};
            QVERIFY(link.run());
            QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
            QCOMPARE(rx->progress().resumedFrom, std::uint64_t(120000));
            QCOMPARE(tx->progress().resumedFrom, std::uint64_t(120000));
            QCOMPARE(src.crcRequests, 1);
            QVERIFY(link.bytesAtoB < 100000);  // only the rest travelled
            QCOMPARE(QByteArray::fromStdString(sink.files["resume.bin"]), QByteArray::fromStdString(data));
        }
        {
            MemSource src;
            src.batch = {{"resume.bin", data}};
            MemSink sink;
            sink.partial = data.substr(0, 120000);
            sink.partial[119999] ^= 1;  // damaged partial
            auto tx = makeZmodemSender(src);
            auto rx = makeZmodemReceiver(sink);
            Link link{*tx, *rx};
            QVERIFY(link.run());
            QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
            QCOMPARE(rx->progress().resumedFrom, std::uint64_t(0));
            QCOMPARE(sink.discarded, 1);
            QCOMPARE(QByteArray::fromStdString(sink.files["resume.bin"]), QByteArray::fromStdString(data));
        }
    }

    void skipDeclineAndLaterDecisions() {
        QRandomGenerator rng(7);
        MemSource src;
        src.batch = {{"keep.bin", randomBytes(rng, 9000)}, {"skip.bin", randomBytes(rng, 9000)}, {"later.bin", randomBytes(rng, 9000)}};
        MemSink sink;
        sink.policy = [](const FileInfo& f) -> std::optional<Decision> {
            if (f.name == "skip.bin") return Decision{Decision::Action::Skip, 0};
            if (f.name == "later.bin") return std::nullopt;  // asks the user
            return Decision{};
        };
        auto tx = makeZmodemSender(src);
        auto rx = makeZmodemReceiver(sink);
        Link link{*tx, *rx};
        tx->start(link.now);
        rx->start(link.now);
        // Drive until the receiver waits for the decision on later.bin, then decide after 5 s of simulated time.
        for (int i = 0; i < 10000 && rx->state() != Engine::State::AwaitingDecision; ++i) {
            produce(*tx, 65536, link.now);
            const std::string ab = tx->takeOutput(), ba = rx->takeOutput();
            if (!ab.empty()) rx->receive(ab, link.now);
            if (!ba.empty()) tx->receive(ba, link.now);
            link.now += 10ms;
            tx->tick(link.now);
            rx->tick(link.now);
        }
        QVERIFY(rx->state() == Engine::State::AwaitingDecision);
        link.now += 5s;
        rx->decide(Decision{}, link.now);
        link.started = true;
        QVERIFY(link.run());
        QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        QCOMPARE(QByteArray::fromStdString(sink.files["keep.bin"]), QByteArray::fromStdString(src.batch[0].data));
        QCOMPARE(QByteArray::fromStdString(sink.files["later.bin"]), QByteArray::fromStdString(src.batch[2].data));
        QVERIFY(sink.files.count("skip.bin") == 0);
        QCOMPARE(rx->progress().filesSkipped, 1);
    }

    void cancelFromEitherSide() {
        QRandomGenerator rng(8);
        for (const bool cancelSender : {true, false}) {
            for (int protocol = 0; protocol < 3; ++protocol) {
                MemSource src;
                src.batch = {{"c.bin", randomBytes(rng, 2'000'000)}};
                MemSink sink;
                std::unique_ptr<Engine> tx, rx;
                if (protocol == 0) {
                    tx = makeXmodemSender(src, {true, true, {}});
                    rx = makeXmodemReceiver(sink, {true, true, {}});
                } else if (protocol == 1) {
                    tx = makeYmodemSender(src);
                    rx = makeYmodemReceiver(sink);
                } else {
                    tx = makeZmodemSender(src);
                    rx = makeZmodemReceiver(sink);
                }
                Clock::time_point now{};
                tx->start(now);
                rx->start(now);
                for (int i = 0; i < 40; ++i) {
                    produce(*tx, 16384, now);
                    const std::string ab = tx->takeOutput(), ba = rx->takeOutput();
                    if (!ab.empty()) rx->receive(ab, now);
                    if (!ba.empty()) tx->receive(ba, now);
                }
                Engine& canceller = cancelSender ? *tx : *rx;
                Engine& other = cancelSender ? *rx : *tx;
                canceller.cancel();
                const std::string abort = canceller.takeOutput();
                QVERIFY(abort.find(std::string(5, '\x18')) != std::string::npos);  // 5 x CAN
                other.receive(abort, now);
                QVERIFY2(other.state() == Engine::State::Cancelled,
                         qPrintable(QString("protocol %1, sender cancelled %2, other's state %3: %4")
                                        .arg(protocol)
                                        .arg(cancelSender)
                                        .arg(static_cast<int>(other.state()))
                                        .arg(QString::fromStdString(other.error()))));
                QVERIFY(canceller.state() == Engine::State::Cancelled);
            }
        }
    }

    void timeoutsEndAnUnansweredTransfer() {
        MemSink sink;
        Timing t;
        t.startTimeout = 20s;
        t.startRetry = 3s;
        auto rx = makeZmodemReceiver(sink, ZmodemOptions{t, false, 1024});
        Clock::time_point now{};
        rx->start(now);
        int zrinits = 0;
        for (int s = 0; s <= 25 && !rx->finished(); ++s) {
            zrinits += static_cast<int>(rx->takeOutput().find("**\x18" "B01") != std::string::npos);
            now += 1s;
            rx->tick(now);
        }
        QVERIFY(rx->state() == Engine::State::Failed);
        QVERIFY(QString::fromStdString(rx->error()).contains("did not start"));
        QVERIFY(zrinits >= 5);  // ZRINIT repeated while waiting
        MemSource src;
        src.batch = {{"a", "b"}};
        auto tx = makeXmodemSender(src, {true, false, t});
        tx->start(now);
        now += 21s;
        tx->tick(now);
        QVERIFY(tx->state() == Engine::State::Failed);
    }

    // A CRC receiver that lost block 1 (lrx takes the sender's start-up NUL for line noise and purges what follows)
    // asks again with 'C': block 1 goes out again at once, not after the block timeout (13 s per upload against lrx).
    void xmodemResendsTheFirstBlockOnARepeatedRequest() {
        MemSource src;
        src.batch = {{"a.bin", std::string(3000, 'x')}};
        auto tx = makeXmodemSender(src, {true, true, Timing{}});
        Clock::time_point now{};
        tx->start(now);
        (void)tx->takeOutput();
        now += 1ms;
        tx->receive("C", now);
        const std::string first = tx->takeOutput();
        QVERIFY(first.size() >= 1029);
        const std::string block1 = first.substr(first.size() - 1029);
        QCOMPARE(int(block1[0]), 0x02);  // STX: 1K block
        QCOMPARE(int(block1[1]), 1);
        now += 2ms;
        tx->receive("C", now);
        QCOMPARE(tx->takeOutput(), block1);
        // Once block 1 was acknowledged, a stray 'C' is not a request to repeat anything.
        now += 1ms;
        tx->receive(std::string(1, char(0x06)), now);
        const std::string block2 = tx->takeOutput();
        QCOMPARE(block2.size(), std::size_t(1029));
        QCOMPARE(int(block2[1]), 2);
        now += 1ms;
        tx->receive("C", now);
        QVERIFY(tx->takeOutput().empty());
    }

    void hostileZmodemInputIsRefused() {
        // ZCOMMAND: never executed, the session is aborted.
        {
            MemSink sink;
            auto rx = makeZmodemReceiver(sink);
            Clock::time_point now{};
            rx->start(now);
            (void)rx->takeOutput();
            rx->receive(std::string("**\x18" "B12000000000000", 17), now);  // a hex ZCOMMAND header (CRC not checked yet)
            // Build a valid hex ZCOMMAND header.
            std::string h = "**\x18" "B";
            const char raw[5] = {18, 0, 0, 0, 0};
            const std::uint16_t c = crc16(std::string_view(raw, 5));
            char hex[32];
            std::snprintf(hex, sizeof hex, "%02x%02x%02x%02x%02x%02x%02x", 18, 0, 0, 0, 0, c >> 8, c & 0xFF);
            h += hex;
            h += "\r\n";
            rx->receive(h, now);
            QVERIFY(rx->state() == Engine::State::Failed);
            QVERIFY(QString::fromStdString(rx->error()).contains("ZCOMMAND"));
            QVERIFY(rx->takeOutput().find(std::string(5, '\x18')) != std::string::npos);  // the remote is told to stop
        }
        // Damaged headers and endless subpackets never crash and never write anything.
        {
            QRandomGenerator rng(9);
            MemSink sink;
            sink.policy = [](const FileInfo&) { return Decision{}; };
            auto rx = makeZmodemReceiver(sink);
            Clock::time_point now{};
            rx->start(now);
            std::string junk = "**\x18" "C";
            junk += randomBytes(rng, 200000);  // a "binary header" followed by garbage
            rx->receive(junk, now);
            rx->receive(std::string("*\x18" "A\x04\0\0\0\0\xff\xff", 10), now);  // ZFILE with a wrong CRC
            QVERIFY(!rx->finished() || rx->state() == Engine::State::Cancelled);
            QVERIFY(sink.offers.empty() || sink.files.empty() || sink.files.begin()->second.empty());
        }
    }

    // Deterministic fuzz: random and mutated streams into every receiver and sender, in random chunks, with random
    // time steps. Nothing crashes, output stays bounded, no engine writes more than the input could carry.
    void fuzzEveryEngine() {
        QRandomGenerator rng(20261207);
        const char interesting[] = {'*', '\x18', 'A', 'B', 'C', 'h', 'i', 'j', 'k', 'l', 'm', '\x01', '\x02', '\x04', '\x06', '\x15',
                                    'C', '0', '1', '4', '9', 'a', '\r', '\n', '\x11', '\x13', '\0'};
        for (int round = 0; round < 1500; ++round) {
            std::string in;
            const int len = rng.bounded(1, 4000);
            for (int i = 0; i < len; ++i) {
                in += rng.bounded(3) == 0 ? interesting[rng.bounded(static_cast<int>(sizeof interesting))] : static_cast<char>(rng.bounded(256));
            }
            MemSink sink;
            sink.policy = [&](const FileInfo&) -> std::optional<Decision> {
                switch (rng.bounded(3)) {
                    case 0: return Decision{};
                    case 1: return Decision{Decision::Action::Skip, 0};
                    default: return std::nullopt;
                }
            };
            MemSource src;
            src.batch = {{"f", "payload"}};
            std::vector<std::unique_ptr<Engine>> engines;
            engines.push_back(makeXmodemReceiver(sink));
            engines.push_back(makeYmodemReceiver(sink));
            engines.push_back(makeZmodemReceiver(sink, ZmodemOptions{{}, rng.bounded(2) == 0, 1024}));
            engines.push_back(makeXmodemSender(src));
            engines.push_back(makeYmodemSender(src));
            engines.push_back(makeZmodemSender(src));
            for (auto& e : engines) {
                Clock::time_point now{};
                e->start(now);
                std::size_t out = e->takeOutput().size();
                for (std::size_t pos = 0; pos < in.size();) {
                    const std::size_t n = std::min<std::size_t>(in.size() - pos, static_cast<std::size_t>(rng.bounded(1, 300)));
                    e->receive(std::string_view(in).substr(pos, n), now);
                    produce(*e, 4096, now);
                    out += e->takeOutput().size();
                    now += std::chrono::milliseconds(rng.bounded(0, 4000));
                    e->tick(now);
                    if (e->state() == Engine::State::AwaitingDecision && rng.bounded(2) == 0) e->decide(Decision{}, now);
                    pos += n;
                }
                QVERIFY(out < 64 * 1024 + 64 * in.size());
            }
            for (const auto& [name, data] : sink.files) QVERIFY(data.size() <= in.size());
        }
    }

    void autoDetectionFindsHeadersAcrossChunks() {
        ZmodemDetector d;
        QVERIFY(d.feed("plain text **").kind == Detected::None);
        const auto r = d.feed(std::string("\x18" "B00000000000000\r\x8a\x11", 19));
        QVERIFY(r.kind == Detected::RemoteSends);
        QCOMPARE(r.offset, std::size_t(0));  // the header began in the previous chunk
        const auto r2 = d.feed(std::string("rz waiting...**\x18" "B0100000023be50\r\x8a\x11", 34));
        QVERIFY(r2.kind == Detected::RemoteReceives);
        QCOMPARE(r2.offset, std::size_t(13));
        QVERIFY(d.feed("**B00 without ZDLE").kind == Detected::None);
    }

    // Hex headers before data subpackets (allowed by the protocol; lrzsz uses binary ones): the header's CR LF XON
    // trailer is not data. Data that itself begins with CR LF right after the trailer is kept.
    void hexHeadersBeforeDataAreAccepted() {
        for (const std::string& payload : {std::string("EVIL!"), std::string("\r\nstarts with a line end")}) {
            MemSink sink;
            auto rx = makeZmodemReceiver(sink);
            Clock::time_point now{};
            rx->start(now);
            std::string in = hexFrame(0) + hexFrame(4 /*ZFILE*/, 0, 1) +
                             crc16Subpacket(std::string("../../../evil.txt\0", 18) + std::to_string(payload.size()) + std::string(" 0 0\0", 5), 'k');
            rx->receive(in, now);
            QCOMPARE(sink.offers.size(), std::size_t(1));
            QCOMPARE(QString::fromStdString(sink.offers[0].name), QString("../../../evil.txt"));  // the sink sanitises
            rx->receive(hexFrame(10 /*ZDATA*/, 0) + crc16Subpacket(payload, 'h') + hexFrame(11 /*ZEOF*/, static_cast<std::uint32_t>(payload.size())), now);
            QVERIFY2(QByteArray::fromStdString(sink.files["../../../evil.txt"]) == QByteArray::fromStdString(payload),
                     sink.files["../../../evil.txt"].c_str());
            QVERIFY(sink.complete["../../../evil.txt"]);
            rx->receive(hexFrame(8 /*ZFIN*/) + "OO", now);
            QVERIFY(rx->state() == Engine::State::Done);
        }
    }

    // The end of a ZMODEM session: after our ZFIN, "OO" (or nothing: lsz often exits without it) and then the remote
    // shell's output. The session ends at the first byte that is not part of the protocol; that output is handed back
    // for the terminal, nothing is lost, and there is no wait for a timeout.
    void sessionEndHandsTheRestBackToTheTerminal() {
        const std::string zfin = hexFrame(8);                          // with XON (as some senders send it)
        const std::string zfinNoXon = zfin.substr(0, zfin.size() - 1);  // as lrzsz sends it
        struct Case {
            std::string in;
            std::string rest;
        };
        for (const Case& c : {Case{zfin + "OO" + "$ prompt", "$ prompt"}, Case{zfinNoXon + "OO\r\n$ ", "\r\n$ "},
                              Case{zfinNoXon + "\r\n$ ", "\r\n$ "}, Case{zfin + "$", "$"}, Case{zfinNoXon + "OO", ""}}) {
            MemSink sink;
            auto rx = makeZmodemReceiver(sink);
            Clock::time_point now{};
            rx->start(now);
            rx->receive(c.in, now);
            QVERIFY2(rx->state() == Engine::State::Done, c.in.c_str());
            QCOMPARE(QByteArray::fromStdString(rx->takeTrailing()), QByteArray::fromStdString(c.rest));
        }
        // Split across chunks: the end is found in the second one, and its rest is kept.
        MemSink sink;
        auto rx = makeZmodemReceiver(sink);
        Clock::time_point now{};
        rx->start(now);
        rx->receive(zfinNoXon, now);
        QVERIFY(!rx->finished());
        rx->receive("O", now);
        rx->receive("O$ x", now);
        QVERIFY(rx->state() == Engine::State::Done);
        QCOMPARE(QByteArray::fromStdString(rx->takeTrailing()), QByteArray("$ x"));
    }

    // Remote names go through the SFTP download rules: only the last component, never a device or reserved name.
    void remoteNamesAreSanitisedOrRefused() {
        QCOMPARE(QString::fromStdString(safeLocalName("report.txt").value_or("-")), QString("report.txt"));
        QCOMPARE(QString::fromStdString(safeLocalName("../../etc/passwd").value_or("-")), QString("passwd"));
        QCOMPARE(QString::fromStdString(safeLocalName("C:\\Windows\\win.ini").value_or("-")), QString("win.ini"));
        QCOMPARE(QString::fromStdString(safeLocalName("/tmp/dir/a b.c").value_or("-")), QString("a b.c"));
        for (const char* bad : {"", ".", "..", "dir/", "CON", "nul.txt", "COM1", "lpt9.log", "a:b", "x.", "y ", "a*b", "q?", "tab\there",
                                "C:", "..\\", "stream.txt:hidden"}) {
            QVERIFY2(!safeLocalName(bad).has_value(), bad);
        }
        QVERIFY(!safeLocalName(std::string(300, 'a')).has_value());
    }

    // The disk side: a partial name first, moved into place when complete; an existing file is never replaced unless the
    // decision says so; unsafe names are refused without asking; nothing outside the chosen folder is written.
    void folderSinkWritesOnlyWhatWasAllowed() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const std::filesystem::path folder = std::filesystem::path(dir.path().toStdWString());
        auto writeFile = [](const std::filesystem::path& p, const std::string& data) {
            std::ofstream(p, std::ios::binary) << data;
        };
        auto readFile = [](const std::filesystem::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        writeFile(folder / "exists.txt", "old");
        std::vector<std::tuple<std::string, bool>> asked;
        Disposition answer = Disposition::Write;
        FolderSink sink(folder, [&](const std::string& name, std::optional<std::uint64_t>, bool exists) -> std::optional<Disposition> {
            asked.emplace_back(name, exists);
            return answer;
        });
        auto receiveOne = [&](const std::string& remoteName, const std::string& data) -> std::optional<Decision> {
            FileInfo info;
            info.name = remoteName;
            info.size = data.size();
            const auto d = sink.offer(info);
            if (d && d->action == Decision::Action::Accept) {
                if (!sink.write(data)) return std::nullopt;
                sink.fileDone(true);
            }
            return d;
        };
        // A new file: asked (does not exist), written under its name, no partial left.
        QVERIFY(receiveOne("../new.bin", "fresh")->action == Decision::Action::Accept);
        QCOMPARE(QString::fromStdString(std::get<0>(asked.back())), QString("new.bin"));
        QVERIFY(!std::get<1>(asked.back()));
        QCOMPARE(QString::fromStdString(readFile(folder / "new.bin")), QString("fresh"));
        QVERIFY(!std::filesystem::exists(folder / ".new.bin.stpart"));
        QVERIFY(!std::filesystem::exists(folder.parent_path() / "new.bin"));
        // An existing file: the user is told; Skip leaves it, KeepBoth numbers the new one, Overwrite replaces it.
        answer = Disposition::Skip;
        QVERIFY(receiveOne("exists.txt", "new")->action == Decision::Action::Skip);
        QVERIFY(std::get<1>(asked.back()));
        QCOMPARE(QString::fromStdString(readFile(folder / "exists.txt")), QString("old"));
        answer = Disposition::KeepBoth;
        QVERIFY(receiveOne("exists.txt", "second")->action == Decision::Action::Accept);
        QCOMPARE(QString::fromStdString(readFile(folder / "exists (1).txt")), QString("second"));
        QCOMPARE(QString::fromStdString(readFile(folder / "exists.txt")), QString("old"));
        answer = Disposition::Overwrite;
        QVERIFY(receiveOne("exists.txt", "replaced")->action == Decision::Action::Accept);
        QCOMPARE(QString::fromStdString(readFile(folder / "exists.txt")), QString("replaced"));
        // Unsafe names: refused (skipped) without asking.
        const std::size_t before = asked.size();
        QVERIFY(receiveOne("CON", "x")->action == Decision::Action::Skip);
        QVERIFY(receiveOne("a:b", "x")->action == Decision::Action::Skip);
        QCOMPARE(asked.size(), before);
        QCOMPARE(sink.refused().size(), std::size_t(2));
        // Cancel: nothing is created.
        answer = Disposition::Cancel;
        QVERIFY(receiveOne("never.bin", "x")->action == Decision::Action::Cancel);
        QVERIFY(!std::filesystem::exists(folder / "never.bin"));
        QVERIFY(!std::filesystem::exists(folder / ".never.bin.stpart"));
        // Interrupted: the partial stays (hidden name). A sink that cannot verify it (X/YMODEM) starts empty next time;
        // a ZMODEM sink offers it for crash recovery (the engine checks the sender's CRC first).
        answer = Disposition::Write;
        {
            FolderSink plain(folder, [](const std::string&, std::optional<std::uint64_t>, bool) -> std::optional<Disposition> { return Disposition::Write; });
            FileInfo i2;
            i2.name = "plain.bin";
            QVERIFY(plain.offer(i2)->action == Decision::Action::Accept);
            QVERIFY(plain.write("part"));
            plain.fileDone(false);
            QVERIFY(plain.offer(i2)->action == Decision::Action::Accept);
            QCOMPARE(plain.partialSize(), std::uint64_t(0));
            plain.fileDone(false);
        }
        FolderSink zsink(folder, [&](const std::string& name, std::optional<std::uint64_t>, bool exists) -> std::optional<Disposition> {
            asked.emplace_back(name, exists);
            return answer;
        }, FolderSink::Resume::VerifiedOnly);
        FileInfo info;
        info.name = "big.iso";
        info.size = 100;
        QVERIFY(zsink.offer(info)->action == Decision::Action::Accept);
        QVERIFY(zsink.write(std::string(40, 'z')));
        zsink.fileDone(false);
        QVERIFY(!std::filesystem::exists(folder / "big.iso"));
        QCOMPARE(std::filesystem::file_size(folder / ".big.iso.stpart"), std::uintmax_t(40));
        QVERIFY(zsink.offer(info)->action == Decision::Action::Accept);
        QCOMPARE(zsink.partialSize(), std::uint64_t(40));
        QCOMPARE(zsink.partialCrc32(40), crc32(std::string(40, 'z')));
        QVERIFY(zsink.write(std::string(60, 'y')));
        zsink.fileDone(true);
        QCOMPARE(std::filesystem::file_size(folder / "big.iso"), std::uintmax_t(100));
        // The source reads exactly the picked files and sends their names only (never a local path).
        writeFile(folder / "pick.txt", "picked");
        PickedFilesSource source({folder / "pick.txt", folder / "vanished.txt"});
        const auto first = source.nextFile();
        QVERIFY(first.has_value());
        QCOMPARE(QString::fromStdString(first->name), QString("pick.txt"));
        QCOMPARE(first->size.value_or(0), std::uint64_t(6));
        char buffer[16];
        bool error = false;
        QCOMPARE(source.read(buffer, sizeof buffer, error), std::size_t(6));
        source.fileDone(true);
        QVERIFY(!source.nextFile().has_value());  // the vanished file is skipped
    }

    // Phase 11 review fix 1: a .stpart left by an interrupted transfer of the same name is never continued by X/YMODEM
    // (they have no way to verify it) nor by a ZMODEM receive that does not resume after a matching CRC. Every such
    // receive starts from an empty file.
    void leftoverPartialsAreOnlyKeptByAVerifiedZmodemResume() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const std::filesystem::path folder = std::filesystem::path(dir.path().toStdWString());
        auto readFile = [](const std::filesystem::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        auto leaveGarbage = [&](const std::string& name, const std::string& data) {
            std::ofstream(folder / ("." + name + ".stpart"), std::ios::binary) << data;
        };
        QRandomGenerator rng(21);
        const std::string data = randomBytes(rng, 5000);
        auto ask = [](const std::string&, std::optional<std::uint64_t>, bool) -> std::optional<Disposition> { return Disposition::Write; };

        // YMODEM: the leftover is not a prefix of the file and must not end up in it.
        leaveGarbage("y.bin", "LEFTOVER FROM AN INTERRUPTED TRANSFER");
        {
            MemSource src;
            src.batch = {{"y.bin", data}};
            FolderSink sink(folder, ask);
            auto tx = makeYmodemSender(src);
            auto rx = makeYmodemReceiver(sink);
            Link link{*tx, *rx};
            QVERIFY(link.run());
            QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        }
        QCOMPARE(QByteArray::fromStdString(readFile(folder / "y.bin")), QByteArray::fromStdString(data));

        // YMODEM again, with a leftover that IS a correct prefix: still not trusted (nothing verified it).
        leaveGarbage("p.bin", data.substr(0, 1000));
        {
            MemSource src;
            src.batch = {{"p.bin", data}};
            FolderSink sink(folder, ask);
            auto tx = makeYmodemSender(src);
            auto rx = makeYmodemReceiver(sink);
            Link link{*tx, *rx};
            QVERIFY(link.run());
            QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        }
        QCOMPARE(QByteArray::fromStdString(readFile(folder / "p.bin")), QByteArray::fromStdString(data));

        // XMODEM into a picked target with a leftover partial.
        leaveGarbage("x.bin", "OLD");
        {
            MemSource src;
            src.batch = {{"x.bin", data}};
            FolderSink sink(folder, ask);
            sink.setXmodemTarget(folder / "x.bin");
            auto tx = makeXmodemSender(src);
            auto rx = makeXmodemReceiver(sink);
            Link link{*tx, *rx};
            QVERIFY(link.run());
            QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
        }
        QVERIFY(readFile(folder / "x.bin").substr(0, data.size()) == data);  // XMODEM pads the last block

        // ZMODEM with a leftover longer than the offered file: no CRC check is possible, so no resume and no append.
        leaveGarbage("z.bin", std::string(data.size() + 100, 'G'));
        {
            MemSource src;
            src.batch = {{"z.bin", data}};
            FolderSink sink(folder, ask, FolderSink::Resume::VerifiedOnly);
            auto tx = makeZmodemSender(src);
            auto rx = makeZmodemReceiver(sink);
            Link link{*tx, *rx};
            QVERIFY(link.run());
            QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
            QCOMPARE(rx->progress().resumedFrom, std::uint64_t(0));
        }
        QCOMPARE(QByteArray::fromStdString(readFile(folder / "z.bin")), QByteArray::fromStdString(data));

        // ZMODEM with a correct prefix: resumed after the CRC matched (the one case that keeps a partial).
        leaveGarbage("r.bin", data.substr(0, 3000));
        {
            MemSource src;
            src.batch = {{"r.bin", data}};
            FolderSink sink(folder, ask, FolderSink::Resume::VerifiedOnly);
            auto tx = makeZmodemSender(src);
            auto rx = makeZmodemReceiver(sink);
            Link link{*tx, *rx};
            QVERIFY(link.run());
            QVERIFY2(rx->state() == Engine::State::Done, rx->error().c_str());
            QCOMPARE(rx->progress().resumedFrom, std::uint64_t(3000));
        }
        QCOMPARE(QByteArray::fromStdString(readFile(folder / "r.bin")), QByteArray::fromStdString(data));
    }

    // Phase 11 review fix 5: "Keep both" with every numbered name taken skips the file; it never falls back to the
    // original name (which would replace the existing file). A numbered name that appears while the file is being
    // received is not replaced either.
    void keepBothNeverReplacesAFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const std::filesystem::path folder = std::filesystem::path(dir.path().toStdWString());
        auto readFile = [](const std::filesystem::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        std::ofstream(folder / "full.txt", std::ios::binary) << "original";
        for (int n = 1; n < 1000; ++n) {
            std::ofstream(folder / st::sftp::numberedName("full.txt", n), std::ios::binary) << "numbered " << n;
        }
        FolderSink sink(folder, [](const std::string&, std::optional<std::uint64_t>, bool) -> std::optional<Disposition> {
            return Disposition::KeepBoth;
        });
        FileInfo info;
        info.name = "full.txt";
        info.size = 3;
        const auto d = sink.offer(info);
        QVERIFY(d.has_value());
        if (d->action == Decision::Action::Accept) {
            QVERIFY(sink.write("new"));
            sink.fileDone(true);
        }
        QCOMPARE(QString::fromStdString(readFile(folder / "full.txt")), QString("original"));
        QCOMPARE(QString::fromStdString(readFile(folder / "full (999).txt")), QString("numbered 999"));
        QVERIFY(d->action == Decision::Action::Skip);
        QVERIFY(!std::filesystem::exists(folder / ".full.txt.stpart"));

        // A free number exists, but a file of that name appears before the transfer completes: it is kept, and the
        // received data stays in the partial.
        std::filesystem::remove(folder / "full (500).txt");
        FileInfo again = info;
        QVERIFY(sink.offer(again)->action == Decision::Action::Accept);
        QVERIFY(sink.write("new"));
        std::ofstream(folder / "full (500).txt", std::ios::binary) << "appeared meanwhile";
        sink.fileDone(true);
        QCOMPARE(QString::fromStdString(readFile(folder / "full (500).txt")), QString("appeared meanwhile"));
        QVERIFY(!sink.results().back().complete);
    }

    // One transfer per worker thread: a ZMODEM sender worker and a receiver worker connected through the event loop,
    // with credit-based output and the receive decision answered asynchronously, as the terminal does it.
    void workersTransferBetweenThreads() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const std::filesystem::path root = std::filesystem::path(dir.path().toStdWString());
        std::filesystem::create_directories(root / "in");
        std::filesystem::create_directories(root / "out");
        QRandomGenerator rng(11);
        const std::string data = randomBytes(rng, 3 * 1024 * 1024 + 17);
        std::ofstream(root / "out" / "data.bin", std::ios::binary) << data;
        std::ofstream(root / "out" / "small.txt", std::ios::binary) << "hello";

        st::xfer::TransferWorker::Request send;
        send.kind = Kind::Zmodem;
        send.direction = st::xfer::TransferWorker::Direction::Send;
        send.files = {root / "out" / "data.bin", root / "out" / "small.txt"};
        st::xfer::TransferWorker::Request recv;
        recv.kind = Kind::Zmodem;
        recv.direction = st::xfer::TransferWorker::Direction::Receive;
        recv.folder = root / "in";
        st::xfer::TransferWorker tx(send), rx(recv);
        QStringList offers;
        connect(&tx, &st::xfer::TransferWorker::output, &rx, [&](const QByteArray& b) { rx.feed(b); });
        connect(&rx, &st::xfer::TransferWorker::output, &tx, [&](const QByteArray& b) { tx.feed(b); });
        connect(&rx, &st::xfer::TransferWorker::offerPending, &rx, [&](const QString& name, qint64, bool exists) {
            offers << name;
            QTimer::singleShot(20, &rx, [&rx, exists] { rx.answer(exists ? Disposition::Skip : Disposition::Write); });
        });
        bool txEnded = false, rxEnded = false, txOk = false, rxOk = false;
        connect(&tx, &st::xfer::TransferWorker::ended, &tx, [&](bool ok, const QString&) { txEnded = true; txOk = ok; });
        connect(&rx, &st::xfer::TransferWorker::ended, &rx, [&](bool ok, const QString&) { rxEnded = true; rxOk = ok; });
        QTimer credit;
        connect(&credit, &QTimer::timeout, &tx, [&] {
            tx.grant(256 * 1024);
            rx.grant(256 * 1024);
        });
        credit.start(5);
        tx.start();
        rx.start();
        QTRY_VERIFY_WITH_TIMEOUT(txEnded && rxEnded, 60000);
        QVERIFY(txOk && rxOk);
        QCOMPARE(offers, QStringList({"data.bin", "small.txt"}));
        std::ifstream in(root / "in" / "data.bin", std::ios::binary);
        QVERIFY(std::string(std::istreambuf_iterator<char>(in), {}) == data);
        QCOMPARE(tx.status().progress.filesDone, 2);
        QVERIFY(rx.status().bytesPerSecond > 0);
        QVERIFY(tx.waitForStopped(1000) && rx.waitForStopped(1000));
    }

    // A worker destroyed in the middle of a transfer stops within its 100 ms wait ceiling and sends the cancel sequence.
    void destroyingARunningWorkerIsBounded() {
        QTemporaryDir dir;
        st::xfer::TransferWorker::Request recv;
        recv.kind = Kind::Zmodem;
        recv.folder = std::filesystem::path(dir.path().toStdWString());
        auto rx = std::make_unique<st::xfer::TransferWorker>(recv);
        rx->start();
        QTest::qWait(50);
        QElapsedTimer t;
        t.start();
        rx.reset();
        QVERIFY(t.elapsed() < 500);
    }
};

QTEST_GUILESS_MAIN(TestXfer)
#include "test_xfer.moc"

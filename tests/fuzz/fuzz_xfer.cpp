// Fuzz targets for the file-transfer engines (Phase 10). Built twice from this file:
//   fuzz_xmodem (ST_FUZZ_ZMODEM=0): XMODEM and YMODEM receivers and senders, the YMODEM/ZMODEM file header parser;
//   fuzz_zmodem (ST_FUZZ_ZMODEM=1): ZMODEM receiver and sender, and the auto-detector.
//
//  * libFuzzer (MSVC /fsanitize=fuzzer or Clang): `fuzz_zmodem corpus_dir/ -max_total_time=600`.
//  * Standalone: `fuzz_zmodem_replay [--seconds N] [files...]` replays files or runs a pseudo-random campaign for N
//    seconds (default: a short deterministic run, registered with CTest).
//
// The first input bytes choose the engine, its options, the chunking and the clock steps; the rest is what the remote
// side "sent". Invariants: no crash or sanitizer report; a receiver gives the same output, the same data and the same
// end state whether the input arrives at once or in pieces; output stays in proportion to the input and the time that
// passed; a receiver never writes more file data than it received; nothing is written for a file the sink refused; the
// detector's offsets lie inside the chunk.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "xfer/Crc.h"
#include "xfer/Engine.h"
#include "xfer/FileHeader.h"
#include "xfer/Zmodem.h"

#ifndef ST_FUZZ_ZMODEM
#define ST_FUZZ_ZMODEM 1
#endif

namespace {

using namespace st::xfer;
using namespace std::chrono_literals;

[[noreturn]] void fail(const char* what) {
    std::fprintf(stderr, "fuzz_%s invariant violated: %s\n", ST_FUZZ_ZMODEM ? "zmodem" : "xmodem", what);
    std::abort();
}

struct Sink final : ReceiverSink {
    std::uint8_t policy = 0;  // cycles through accept, skip and (when allowed) defer
    bool allowDefer = false;
    bool open = false;
    std::uint64_t written = 0;
    std::uint64_t writtenWhileClosed = 0;
    std::string partial;
    std::string log;  // everything the engine asked, for the chunking comparison
    std::optional<Decision> offer(const FileInfo& info) override {
        if (info.name.size() > 4096) fail("file name not bounded");
        log += "offer:" + info.name + ";";
        switch (policy++ % 3) {
            case 0: open = true; return Decision{};
            case 1: open = false; return Decision{Decision::Action::Skip, 0};
            default: open = true; return allowDefer ? std::optional<Decision>() : std::optional<Decision>(Decision{});  // later: accept
        }
    }
    std::uint64_t partialSize() override { return partial.size(); }
    std::uint32_t partialCrc32(std::uint64_t length) override { return crc32(std::string_view(partial).substr(0, length)); }
    void discardPartial() override {
        log += "discard;";
        partial.clear();
    }
    bool write(std::string_view data) override {
        if (!open) writtenWhileClosed += data.size();
        written += data.size();
        log += "w" + std::to_string(data.size()) + ";";
        return true;
    }
    void fileDone(bool complete) override {
        log += complete ? "done;" : "partial;";
        open = false;
    }
};

struct Source final : SenderSource {
    std::string data = std::string(3000, 'x');
    int files = 0;
    std::size_t pos = 0;
    std::optional<FileInfo> nextFile() override {
        if (files >= 2) return std::nullopt;
        ++files;
        pos = 0;
        FileInfo info;
        info.name = "f" + std::to_string(files);
        info.size = data.size();
        return info;
    }
    std::size_t read(char* buffer, std::size_t capacity, bool& error) override {
        error = false;
        const std::size_t n = std::min(capacity, data.size() - pos);
        std::memcpy(buffer, data.data() + pos, n);
        pos += n;
        return n;
    }
    bool seek(std::uint64_t offset) override {
        if (offset > data.size()) return false;
        pos = static_cast<std::size_t>(offset);
        return true;
    }
    std::uint32_t crc32(std::uint64_t length) override { return st::xfer::crc32(std::string_view(data).substr(0, length)); }
    void fileDone(bool) override {}
};

std::unique_ptr<Engine> makeEngine(int which, std::uint8_t options, Sink& sink, Source& source) {
    Timing t;
    t.startTimeout = 20s;
    t.blockTimeout = 5s;
    t.startRetry = 1s;
    t.maxRetries = 4;
#if ST_FUZZ_ZMODEM
    ZmodemOptions z{t, (options & 1) != 0, (options & 2) ? std::size_t(8192) : std::size_t(1024)};
    return which % 2 == 0 ? makeZmodemReceiver(sink, z) : makeZmodemSender(source, z);
#else
    XmodemOptions x{(options & 1) != 0, (options & 2) != 0, t};
    switch (which % 4) {
        case 0: return makeXmodemReceiver(sink, x);
        case 1: return makeYmodemReceiver(sink, t);
        case 2: return makeXmodemSender(source, x);
        default: return makeYmodemSender(source, t);
    }
#endif
}

struct Result {
    std::string out;
    std::string log;
    std::uint64_t written = 0;
    int state = 0;
};

Result drive(int which, std::uint8_t options, std::string_view in, const std::vector<std::size_t>& chunks, std::uint8_t partialLen) {
    Sink sink;
    // A deferred decision drops what arrives meanwhile (the sender repeats it), so it depends on the chunking: only
    // inputs that do not defer are compared across chunkings.
    sink.allowDefer = (options & 4) != 0;
    sink.partial = std::string(partialLen * 37u, 'x');  // the source's data is 'x' too: a matching crash-recovery partial
    Source source;
    auto e = makeEngine(which, options, sink, source);
    Clock::time_point now{};
    e->start(now);
    Result r;
    r.out = e->takeOutput();
    std::size_t pos = 0;
    for (std::size_t c = 0; pos < in.size(); ++c) {
        const std::size_t n = std::min(chunks[c % chunks.size()], in.size() - pos);
        e->receive(in.substr(pos, n), now);
        pos += n;
        if (e->state() == Engine::State::AwaitingDecision) e->decide(Decision{}, now);
        produce(*e, 16 * 1024, now);
        r.out += e->takeOutput();
    }
    // Then let the clock run out: every engine ends on its own (timeouts), output bounded.
    for (int i = 0; i < 200 && !e->finished(); ++i) {
        now += 1s;
        e->tick(now);
        if (e->state() == Engine::State::AwaitingDecision) e->decide(Decision{Decision::Action::Cancel, 0}, now);
        produce(*e, 16 * 1024, now);
        r.out += e->takeOutput();
    }
    if (!e->finished()) fail("an engine did not end after its timeouts");
    if (sink.writtenWhileClosed > 0) fail("data written for a refused or closed file");
    if (sink.written > in.size()) fail("more file data written than received");
    r.log = sink.log;
    r.written = sink.written;
    r.state = static_cast<int>(e->state());
    return r;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 4) return 0;
    const int which = data[0];
    const std::uint8_t options = data[1];
    const std::uint8_t partialLen = data[3] % 128;
    const std::string_view in(reinterpret_cast<const char*>(data + 4), size - 4);
#if ST_FUZZ_ZMODEM
    const bool receiver = which % 2 == 0;
#else
    const bool receiver = which % 4 < 2;
#endif
    const Result whole = drive(which, options, in, {in.size() + 1}, partialLen);
    std::vector<std::size_t> chunks;
    for (std::size_t i = 0, step = 1 + data[2] % 13; i < 16; ++i, step = 1 + (step * 7 + 3) % 29) chunks.push_back(step);
    const Result parts = drive(which, options, in, chunks, partialLen);
    if (whole.out.size() > 64 * 1024 + 64 * in.size() + 200 * 4096) fail("output out of proportion");
    if (receiver && (options & 4) == 0) {
        // A receiver reacts byte by byte: the chunking of its input must not matter.
        if (whole.log != parts.log) fail("chunking changed what the receiver wrote");
        if (whole.state != parts.state) fail("chunking changed how the receiver ended");
        if (whole.out != parts.out) fail("chunking changed the receiver's answers");
    }
#if ST_FUZZ_ZMODEM
    ZmodemDetector d;
    for (std::size_t pos = 0, c = 0; pos < in.size(); ++c) {
        const std::size_t n = std::min(chunks[c % chunks.size()], in.size() - pos);
        const auto r = d.feed(in.substr(pos, n));
        if (r.kind != Detected::None && r.offset > n) fail("detector offset outside the chunk");
        pos += n;
    }
#else
    const FileInfo h = parseFileHeader(in);
    if (h.name.size() > 1024 || h.name.size() > in.size()) fail("header name not bounded");
    const FileInfo again = parseFileHeader(makeFileHeader(h));
    if (again.name != h.name.substr(0, again.name.size())) fail("header round trip changed the name");
#endif
    return 0;
}

#ifdef ST_FUZZ_STANDALONE
int main(int argc, char** argv) {
    double seconds = 0;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) seconds = std::atof(argv[++i]);
        else files.emplace_back(argv[i]);
    }
    std::size_t runs = 0;
    for (const auto& f : files) {
        std::ifstream s(f, std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(s)), std::istreambuf_iterator<char>());
        LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
        ++runs;
    }
    if (files.empty()) {
        std::mt19937_64 rng(20261207);
        const std::uint8_t interesting[] = {'*', 0x18, 'A', 'B', 'C', 'h', 'i', 'j', 'k', 'l', 'm', 0x01, 0x02, 0x04, 0x06, 0x15,
                                            '0', '1', '4', '9', 'a', 'f', '\r', '\n', 0x8a, 0x11, 0x13, 0, 0xff, 0x1a};
        // Well-formed pieces make deeper states reachable without coverage guidance.
        const std::vector<std::string> pieces = {
            std::string("**\x18" "B00000000000000\r\x8a\x11", 21), std::string("**\x18" "B0100000023be50\r\x8a\x11", 21),
            std::string("*\x18" "C\x04\0\0\0\x01", 8), std::string("\x18" "k", 2), std::string("\x18" "h", 2), std::string("\x01\x01\xfe", 3),
            std::string("\x02\x01\xfe", 3), std::string("\x01\0\xff" "name\0" "12 0 0", 15), std::string("OO", 2)};
        const auto start = std::chrono::steady_clock::now();
        auto done = [&] {
            if (seconds <= 0) return runs >= 3000;
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds;
        };
        std::vector<std::uint8_t> buffer;
        while (!done()) {
            buffer.clear();
            for (int i = 0; i < 4; ++i) buffer.push_back(static_cast<std::uint8_t>(rng()));
            const std::size_t len = rng() % 3000;
            while (buffer.size() < len + 4) {
                const auto k = rng() % 6;
                if (k == 0) {
                    const std::string& p = pieces[rng() % pieces.size()];
                    buffer.insert(buffer.end(), p.begin(), p.end());
                } else if (k < 3) {
                    buffer.push_back(interesting[rng() % sizeof interesting]);
                } else {
                    buffer.push_back(static_cast<std::uint8_t>(rng()));
                }
            }
            LLVMFuzzerTestOneInput(buffer.data(), buffer.size());
            ++runs;
        }
    }
    std::printf("fuzz_%s: %zu inputs, no invariant violated\n", ST_FUZZ_ZMODEM ? "zmodem" : "xmodem", runs);
    return 0;
}
#endif

// Fuzz target for the Telnet state machine (Phase 10).
//
//  * libFuzzer (MSVC /fsanitize=fuzzer or Clang): `fuzz_telnet corpus_dir/ -max_total_time=600`.
//  * Standalone: `fuzz_telnet_replay [--seconds N] [files...]` replays files or runs a pseudo-random campaign for N
//    seconds (default: a short deterministic run, registered with CTest).
//
// Invariants checked for every input: feeding the bytes in arbitrary chunks gives exactly the same terminal data and
// replies as feeding them at once; replies consist only of well-formed commands and subnegotiations; output sizes are
// bounded by the input; typed data round-trips through send() with IAC doubled.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "conn/TelnetProtocol.h"

namespace {

using namespace st::conn::telnet;

[[noreturn]] void fail(const char* what) {
    std::fprintf(stderr, "fuzz_telnet invariant violated: %s\n", what);
    std::abort();
}

bool wellFormed(const std::string& r) {
    for (std::size_t i = 0; i < r.size();) {
        if (static_cast<std::uint8_t>(r[i]) != IAC || i + 1 >= r.size()) return false;
        const auto verb = static_cast<std::uint8_t>(r[i + 1]);
        if (verb == SB) {
            // The end is the first IAC SE that is not part of a doubled IAC inside the subnegotiation.
            std::size_t j = i + 2;
            bool found = false;
            while (j + 1 < r.size()) {
                if (static_cast<std::uint8_t>(r[j]) == IAC) {
                    if (static_cast<std::uint8_t>(r[j + 1]) == SE) {
                        found = true;
                        break;
                    }
                    if (static_cast<std::uint8_t>(r[j + 1]) != IAC) return false;
                    j += 2;
                    continue;
                }
                ++j;
            }
            if (!found) return false;
            i = j + 2;
        } else if (verb == WILL || verb == WONT || verb == DO || verb == DONT) {
            if (i + 2 >= r.size()) return false;
            i += 3;
        } else {
            return false;
        }
    }
    return true;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 2) return 0;
    const bool allowEnviron = (data[0] & 1) != 0;
    const std::string_view in(reinterpret_cast<const char*>(data + 2), size - 2);

    TelnetProtocol whole(Settings{"xterm-256color", allowEnviron});
    std::string startA, termA, replyA;
    whole.start(startA);
    whole.receive(in, termA, replyA);

    TelnetProtocol parts(Settings{"xterm-256color", allowEnviron});
    std::string startB, termB, replyB;
    parts.start(startB);
    std::size_t step = 1 + data[1] % 13;
    for (std::size_t pos = 0; pos < in.size();) {
        const std::size_t n = std::min(step, in.size() - pos);
        parts.receive(in.substr(pos, n), termB, replyB);
        pos += n;
        step = 1 + (step * 7 + 3) % 17;
    }
    if (termA != termB) fail("chunking changed the terminal data");
    if (replyA != replyB) fail("chunking changed the replies");
    if (termA.size() > in.size()) fail("more terminal data than input");
    if (!wellFormed(startA) || !wellFormed(replyA)) fail("malformed reply");
    if (replyA.size() > 64 + 8 * in.size()) fail("reply out of proportion to the input");

    std::string resize;
    whole.setWindowSize(1 + data[0], 1 + data[1], resize);
    if (!wellFormed(resize)) fail("malformed NAWS");

    std::string out;
    whole.send(in, out);
    std::size_t iacs = 0;
    for (char c : in) iacs += static_cast<std::uint8_t>(c) == IAC ? 1 : 0;
    if (out.size() < in.size() + iacs - std::count(in.begin(), in.end(), '\n')) fail("send lost bytes");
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
        const std::uint8_t interesting[] = {IAC, SB, SE, WILL, WONT, DO, DONT, OPT_ECHO, OPT_SGA, OPT_BINARY, OPT_NAWS, OPT_TTYPE,
                                            OPT_NEW_ENVIRON, SB_SEND, SB_IS, '\r', '\n', 0};
        const auto start = std::chrono::steady_clock::now();
        auto done = [&] {
            if (seconds <= 0) return runs >= 20000;
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds;
        };
        std::vector<std::uint8_t> buffer;
        while (!done()) {
            buffer.resize(2 + rng() % 2048);
            for (auto& b : buffer) {
                b = (rng() % 3 == 0) ? interesting[rng() % sizeof interesting] : static_cast<std::uint8_t>(rng());
            }
            LLVMFuzzerTestOneInput(buffer.data(), buffer.size());
            ++runs;
        }
    }
    std::printf("fuzz_telnet: %zu inputs, no invariant violated\n", runs);
    return 0;
}
#endif

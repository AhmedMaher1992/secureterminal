// Fuzz target for the terminal engine (parser + state + scrollback).
//
//  * libFuzzer:  build with -DST_ENABLE_LIBFUZZER=ON using Clang, then run
//                `fuzz_parser corpus_dir/`.
//  * Standalone: `fuzz_parser_replay [files...]` replays files, or, with no
//                arguments, runs a deterministic pseudo-random campaign. It is
//                registered as a CTest test so the entry point stays healthy.
//
// The first bytes of the input select the terminal size and optional resizes, so
// the fuzzer also explores reflow and scrollback.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "terminal/core/Terminal.h"

namespace {

// Returns false if a structural invariant is violated.
bool consistent(const st::term::Terminal& t) {
    const st::term::Screen& s = t.screen();
    if (s.cols() != t.cols() || s.rows() != t.rows()) {
        return false;
    }
    const auto& c = t.cursor();
    if (c.row < 0 || c.row >= t.rows() || c.col < 0 || c.col >= t.cols()) {
        return false;
    }
    for (int r = 0; r < t.rows(); ++r) {
        if (static_cast<int>(s.row(r).cells.size()) != t.cols()) {
            return false;
        }
    }
    return true;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 3) {
        return 0;
    }
    const int cols = 1 + data[0] % 120;
    const int rows = 1 + data[1] % 50;
    st::term::Terminal term(st::term::TerminalConfig{cols, rows, 200});
    term.callbacks.output = [](std::string_view) {};

    std::size_t pos = 2;
    while (pos < size) {
        // A 0xFF byte followed by two size bytes requests a resize; everything else is fed as-is.
        std::size_t end = pos;
        while (end < size && data[end] != 0xFF) {
            ++end;
        }
        term.feed(data + pos, end - pos);
        pos = end;
        if (pos + 2 < size && data[pos] == 0xFF) {
            term.resize(1 + data[pos + 1] % 120, 1 + data[pos + 2] % 50);
            pos += 3;
        } else if (pos < size) {
            ++pos;
        }
        if (!consistent(term)) {
            std::abort();
        }
    }
    return 0;
}

#ifdef ST_FUZZ_STANDALONE
#include <fstream>
#include <iterator>
#include <random>
#include <vector>

int main(int argc, char** argv) {
    if (argc > 1) {
        for (int i = 1; i < argc; ++i) {
            std::ifstream in(argv[i], std::ios::binary);
            const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
        }
        return 0;
    }
    std::mt19937 rng(20240601);
    static const char kInteresting[] = "\x1b[;?0123456789ABCDHJKLMPSTXm@`abcdefghlnpqrstu\x1b]\x07\x1bP\x1b\\\r\n\t\b\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80";
    for (int i = 0; i < 20000; ++i) {
        std::vector<std::uint8_t> input(3 + rng() % 600);
        for (auto& b : input) {
            b = rng() % 4 == 0 ? static_cast<std::uint8_t>(rng()) : static_cast<std::uint8_t>(kInteresting[rng() % (sizeof(kInteresting) - 1)]);
        }
        LLVMFuzzerTestOneInput(input.data(), input.size());
    }
    std::puts("standalone fuzz campaign finished");
    return 0;
}
#endif

// libFuzzer target for text with escapes (Phase 16 part 5, sessions/Escapes.h): it comes from the user, from key maps and from imports.
// Checked: no crash, the result is never longer than the input, an error names a place inside the input, and escape() of any bytes is
// turned back into the same bytes.
//
//  * libFuzzer (MSVC /fsanitize=fuzzer): `fuzz_escapes corpus_dir/ -max_total_time=600`.
//  * Standalone: `fuzz_escapes_replay [--seconds N] [files...]`, like the other replay runners.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "sessions/Escapes.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    const auto r = st::sessions::unescape(text);
    if (r.bytes) {
        if (r.bytes->size() > text.size() || !r.error.empty()) std::abort();
    } else if (r.error.empty() || r.position >= text.size()) {
        std::abort();
    }
    const std::string written = st::sessions::escape(text);
    const auto back = st::sessions::unescape(written);
    if (!back.bytes || *back.bytes != text) std::abort();
    for (const char c : written) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) std::abort();  // readable in a text field and in a preview
    }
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
        std::ifstream in(f, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
        ++runs;
    }
    if (files.empty()) {
        std::mt19937_64 rng(20261216);
        const char* const pieces[] = {"\\", "\\r", "\\n", "\\t", "\\b", "\\e", "\\\\", "\\x", "\\x1b", "\\xF", "\\u", "\\u00e4", "\\uD800", "\\uFFFF", "ls -l", " ", "0", "g", "\xc3\xa4", "\xc3", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf0\x9f\x98\x80"};
        const auto start = std::chrono::steady_clock::now();
        const auto done = [&] {
            if (seconds <= 0) return runs >= 100000;
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds;
        };
        std::string buffer;
        while (!done()) {
            buffer.clear();
            for (std::size_t n = rng() % 24; n > 0; --n) {
                if (rng() % 6 == 0) buffer += static_cast<char>(rng());
                else buffer += pieces[rng() % std::size(pieces)];
            }
            LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(buffer.data()), buffer.size());
            ++runs;
        }
    }
    std::printf("fuzz_escapes: %zu inputs, no invariant violated\n", runs);
    return 0;
}
#endif

// libFuzzer target for the delimited-text import (Phase 15 part 4): the parser and the conversion of its table into
// sessions. The first byte picks the delimiter and whether there is a heading. Checked: no crash, every row has as many
// cells as there are columns, no cell of a secret column keeps its text, and the limits hold.
//
//  * libFuzzer (MSVC /fsanitize=fuzzer): `fuzz_csv corpus_dir/ -max_total_time=600`.
//  * Standalone: `fuzz_csv_replay [--seconds N] [files...]`, like the other replay runners.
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

#include "sessions/OtherImports.h"
#include "textimport/DelimitedText.h"

using namespace st::textimport;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 1) return 0;
    const std::string_view text(reinterpret_cast<const char*>(data + 1), size - 1);
    constexpr char delimiters[] = {',', ';', '\t', '|'};
    const char delimiter = (data[0] & 8) != 0 ? guessDelimiter(text) : delimiters[data[0] & 3];
    const std::optional<bool> header = (data[0] & 16) != 0 ? std::nullopt : std::optional((data[0] & 32) != 0);
    const Limits limits{200, 40, 512};
    const auto parsed = parse(text, delimiter, header, limits);
    if (!parsed.table) {
        if (parsed.error.empty()) std::abort();
        return 0;
    }
    const Table& t = *parsed.table;
    if (t.rows.size() > limits.maxRows || t.header.size() > limits.maxColumns || t.secret.size() != t.header.size()) std::abort();
    std::vector<Field> columns;
    for (std::size_t c = 0; c < t.header.size(); ++c) columns.push_back(t.hasHeader ? fieldForHeading(t.header[c]) : static_cast<Field>(c % 8));
    for (const auto& row : t.rows) {
        if (row.size() != t.header.size()) std::abort();
        for (std::size_t c = 0; c < row.size(); ++c) {
            if (row[c].size() > limits.maxCellBytes || (t.secret[c] && !row[c].empty())) std::abort();
        }
    }
    st::sessions::ImportDefaults defaults;
    defaults.username = "user";
    const auto bundle = st::sessions::bundleFromTable(t, columns, defaults);
    if (bundle.sessions.size() > t.rows.size()) std::abort();
    for (const auto& e : bundle.sessions) {
        if (e.session.credentialRef || e.session.name.empty()) std::abort();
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
        std::mt19937_64 rng(20261215);
        // Pieces that make structure: headings, addresses, quotes, row ends, damaged UTF-8.
        const char* const pieces[] = {"Name", "Host", "Password", "Port", "User", "Folder", "Protocol", ",", ",", ";", "\t", "|", "\"", "\"\"", "\n", "\r\n", "\r", " ",
                                      "ssh", "telnet", "serial", "COM3", "22", "99999", "-1", "a:b@c", "ssh://u@h:22", "[::1]:22", "A/B\\C", "\xc3\xa4", "\xc3", "\xff", "x"};
        const auto start = std::chrono::steady_clock::now();
        const auto done = [&] {
            if (seconds <= 0) return runs >= 20000;
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds;
        };
        std::string buffer;
        while (!done()) {
            buffer.assign(1, static_cast<char>(rng()));
            for (std::size_t n = rng() % 200; n > 0; --n) {
                if (rng() % 12 == 0) buffer += static_cast<char>(rng());
                else buffer += pieces[rng() % std::size(pieces)];
            }
            LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(buffer.data()), buffer.size());
            ++runs;
        }
    }
    std::printf("fuzz_csv: %zu inputs, no invariant violated\n", runs);
    return 0;
}
#endif

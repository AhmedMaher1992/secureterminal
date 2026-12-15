#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Delimited text (CSV, semicolons, tabs, pipes) for the session import (Phase 15). Standard C++ only, no I/O, fuzzed
// (tests/fuzz/fuzz_csv.cpp): the input is a file from anywhere. Text is bytes in UTF-8; nothing here interprets a value.
namespace st::textimport {

struct Limits {
    std::size_t maxRows = 20000;
    std::size_t maxColumns = 200;
    std::size_t maxCellBytes = 8192;
};

struct Table {
    char delimiter = ',';
    std::vector<std::string> header;              // of the first row when hasHeader, else "Column 1", ...
    std::vector<std::vector<std::string>> rows;   // every row has header.size() cells
    bool hasHeader = false;
    std::vector<bool> secret;                     // per column: emptied by dropSecrets()
};

struct Parsed {
    std::optional<Table> table;
    std::string error;                            // why there is no table; names a row, never a cell's text
};

/// The delimiter that gives the most regular table in the first rows: one of , ; tab |
[[nodiscard]] char guessDelimiter(std::string_view text);

/// Quotes as in RFC 4180 ("" inside a quoted cell); CR LF, LF and CR end a row; blank rows are skipped; short rows are
/// filled up, longer ones are an error. A UTF-8 byte-order mark is ignored. NUL bytes and text that is not UTF-8 are
/// refused. `hasHeader`: nullopt guesses from the first row (isKnownHeading).
[[nodiscard]] Parsed parse(std::string_view text, char delimiter, std::optional<bool> hasHeader = std::nullopt, const Limits& limits = {});

/// What a column can be used for.
enum class Field { Ignore, Name, Folder, Protocol, Host, Port, Username, Description };
/// The field a heading names ("Hostname", "IP address", "User" ...); Ignore when it names none.
[[nodiscard]] Field fieldForHeading(std::string_view heading);
[[nodiscard]] bool isKnownHeading(std::string_view heading);
/// The heading names something that must not be imported: a password, passphrase, secret, token, PIN or private key.
[[nodiscard]] bool isSecretHeading(std::string_view heading);

/// Overwrites and empties every cell of columns whose heading isSecretHeading(), and marks the column. Called by parse()
/// itself, so no caller ever sees such a cell.
void dropSecrets(Table& table);

/// True when the address carries a password ("user:secret@host", also behind a scheme).
[[nodiscard]] bool addressHasPassword(std::string_view address);

}  // namespace st::textimport

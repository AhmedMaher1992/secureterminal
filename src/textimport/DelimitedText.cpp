#include "textimport/DelimitedText.h"

#include <algorithm>
#include <array>
#include <map>

namespace st::textimport {

namespace {

constexpr std::array<char, 4> kDelimiters = {',', ';', '\t', '|'};

std::string_view withoutBom(std::string_view text) {
    return text.substr(0, 3) == "\xEF\xBB\xBF" ? text.substr(3) : text;
}

bool isUtf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        std::size_t n = 0;
        unsigned value = 0;
        if (c < 0x80) {
            ++i;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) n = 1, value = c & 0x1F;
        else if (c >= 0xE0 && c <= 0xEF) n = 2, value = c & 0x0F;
        else if (c >= 0xF0 && c <= 0xF4) n = 3, value = c & 0x07;
        else return false;
        if (i + n >= s.size()) return false;
        for (std::size_t k = 1; k <= n; ++k) {
            const auto b = static_cast<unsigned char>(s[i + k]);
            if ((b & 0xC0) != 0x80) return false;
            value = (value << 6) | (b & 0x3F);
        }
        if ((n == 2 && (value < 0x800 || (value >= 0xD800 && value <= 0xDFFF))) || (n == 3 && (value < 0x10000 || value > 0x10FFFF))) return false;
        i += n + 1;
    }
    return true;
}

// Lower case, letters and digits only: "Host name" and "host_name" are the same heading.
std::string normalized(std::string_view heading) {
    std::string out;
    for (const char c : heading.substr(0, 128)) {
        if (c >= 'A' && c <= 'Z') out += static_cast<char>(c + 32);
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80) out += c;
    }
    return out;
}

void trimInPlace(std::string& s) {
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string::npos) {
        s.clear();
        return;
    }
    s.erase(s.find_last_not_of(" \t") + 1);
    s.erase(0, first);
}

// Splits into rows of cells. `limitRows`: stop after that many rows without an error (for guessing).
std::optional<std::string> split(std::string_view text, char delimiter, const Limits& limits, std::size_t limitRows, std::vector<std::vector<std::string>>& rows) {
    std::vector<std::string> row;
    std::string cell;
    bool quoted = false;     // inside quotes
    bool wasQuoted = false;  // the current cell began with a quote
    const auto where = [&rows] { return "row " + std::to_string(rows.size() + 1); };
    const auto endCell = [&] {
        if (!wasQuoted) trimInPlace(cell);
        row.push_back(std::move(cell));
        cell.clear();
        wasQuoted = false;
    };
    const auto endRow = [&] {
        endCell();
        if (row.size() > 1 || !row.front().empty()) rows.push_back(std::move(row));  // blank rows are skipped
        row.clear();
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\0') return where() + " contains a NUL byte: this is not a text file";
        if (cell.size() >= limits.maxCellBytes && c != delimiter && c != '\n' && c != '\r' && c != '"') return where() + " has a cell that is too long";
        if (quoted) {
            if (c != '"') {
                cell += c;
            } else if (i + 1 < text.size() && text[i + 1] == '"') {
                cell += '"';
                ++i;
            } else {
                quoted = false;
            }
            continue;
        }
        if (c == '"' && !wasQuoted && cell.find_first_not_of(" \t") == std::string::npos) {
            cell.clear();
            quoted = wasQuoted = true;
        } else if (c == delimiter) {
            endCell();
            if (row.size() >= limits.maxColumns) return where() + " has too many columns";
        } else if (c == '\n' || c == '\r') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            endRow();
            if (rows.size() >= limitRows) return std::nullopt;
            if (rows.size() > limits.maxRows) return "the file has more than " + std::to_string(limits.maxRows) + " rows";
        } else if (wasQuoted) {
            if (c != ' ' && c != '\t') return where() + " has text after a closing quotation mark";
        } else {
            cell += c;
        }
    }
    if (quoted) return where() + " has a quotation mark that is never closed";
    if (!cell.empty() || wasQuoted || !row.empty()) endRow();
    return std::nullopt;
}

}  // namespace

char guessDelimiter(std::string_view text) {
    text = withoutBom(text);
    text = text.substr(0, 64 * 1024);
    char best = ',';
    double bestScore = 0;
    for (const char d : kDelimiters) {
        std::vector<std::vector<std::string>> rows;
        (void)split(text, d, {}, 20, rows);
        if (rows.empty() || rows.front().size() < 2) continue;
        std::size_t same = 0;
        for (const auto& r : rows) same += r.size() == rows.front().size() ? 1 : 0;
        // Regularity first, then the number of columns.
        const double score = static_cast<double>(same) / static_cast<double>(rows.size()) * 100.0 + static_cast<double>(std::min<std::size_t>(rows.front().size(), 50));
        if (score > bestScore) {
            bestScore = score;
            best = d;
        }
    }
    return best;
}

Field fieldForHeading(std::string_view heading) {
    static const std::map<std::string, Field> names = {
        {"name", Field::Name}, {"session", Field::Name}, {"sessionname", Field::Name}, {"title", Field::Name}, {"label", Field::Name}, {"displayname", Field::Name},
        {"folder", Field::Folder}, {"group", Field::Folder}, {"path", Field::Folder}, {"folderpath", Field::Folder}, {"category", Field::Folder}, {"site", Field::Folder},
        {"protocol", Field::Protocol}, {"type", Field::Protocol}, {"connectiontype", Field::Protocol},
        {"host", Field::Host}, {"hostname", Field::Host}, {"address", Field::Host}, {"ip", Field::Host}, {"ipaddress", Field::Host}, {"server", Field::Host}, {"fqdn", Field::Host},
        {"port", Field::Port}, {"portnumber", Field::Port}, {"tcpport", Field::Port},
        {"user", Field::Username}, {"username", Field::Username}, {"login", Field::Username}, {"loginname", Field::Username}, {"account", Field::Username},
        {"description", Field::Description}, {"notes", Field::Description}, {"note", Field::Description}, {"comment", Field::Description}, {"comments", Field::Description},
        {"remark", Field::Description}, {"remarks", Field::Description}};
    const auto it = names.find(normalized(heading));
    return it != names.end() && !isSecretHeading(heading) ? it->second : Field::Ignore;
}

bool isSecretHeading(std::string_view heading) {
    const std::string h = normalized(heading);
    for (const char* word : {"pass", "pwd", "secret", "token", "credential", "privatekey", "kennwort", "motdepasse", "contrase", "senha", "wachtwoord", "parola", "haslo",
                             "has\xC5\x82o"}) {
        if (h.find(word) != std::string::npos) return true;
    }
    for (const char* whole : {"pw", "pin", "otp", "key", "mdp", "apikey", "keydata"}) {
        if (h == whole) return true;
    }
    return false;
}

bool isKnownHeading(std::string_view heading) { return fieldForHeading(heading) != Field::Ignore || isSecretHeading(heading); }

void dropSecrets(Table& table) {
    table.secret.assign(table.header.size(), false);
    // Also when the caller said that there is no heading although the first row plainly is one: what it calls a password
    // must not appear as a value.
    std::vector<std::string> headings = table.header;
    if (!table.hasHeader) {
        if (table.rows.empty()) return;
        const auto& first = table.rows.front();
        if (std::none_of(first.begin(), first.end(), [](const std::string& h) { return fieldForHeading(h) != Field::Ignore; })) return;
        headings = first;
    }
    for (std::size_t c = 0; c < table.header.size(); ++c) {
        if (!isSecretHeading(headings[c])) continue;
        table.secret[c] = true;
        for (auto& row : table.rows) {
            volatile char* p = row[c].data();  // not optimised away: the text must not stay in freed memory
            for (std::size_t i = 0; i < row[c].size(); ++i) p[i] = 0;
            row[c].clear();
        }
    }
}

bool addressHasPassword(std::string_view address) {
    if (const auto scheme = address.find("://"); scheme != std::string_view::npos) address = address.substr(scheme + 3);
    const auto at = address.rfind('@');
    return at != std::string_view::npos && address.substr(0, at).find(':') != std::string_view::npos;
}

Parsed parse(std::string_view text, char delimiter, std::optional<bool> hasHeader, const Limits& limits) {
    Parsed out;
    text = withoutBom(text);
    if (!isUtf8(text)) {
        out.error = "the text is not UTF-8";
        return out;
    }
    std::vector<std::vector<std::string>> rows;
    if (auto problem = split(text, delimiter, limits, limits.maxRows + 2, rows)) {
        out.error = std::move(*problem);
        return out;
    }
    if (rows.size() > limits.maxRows) {
        out.error = "the file has more than " + std::to_string(limits.maxRows) + " rows";
        return out;
    }
    if (rows.empty()) {
        out.error = "the file contains no rows";
        return out;
    }
    Table t;
    t.delimiter = delimiter;
    t.hasHeader = hasHeader.value_or(std::any_of(rows.front().begin(), rows.front().end(), [](const std::string& h) { return isKnownHeading(h); }));
    const std::size_t columns = t.hasHeader ? rows.front().size() : std::max_element(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.size() < b.size(); })->size();
    if (t.hasHeader) {
        t.header = std::move(rows.front());
        rows.erase(rows.begin());
    } else {
        for (std::size_t c = 0; c < columns; ++c) t.header.push_back("Column " + std::to_string(c + 1));
    }
    for (std::size_t r = 0; r < rows.size(); ++r) {
        if (rows[r].size() > columns) {
            out.error = "row " + std::to_string(r + 1 + (t.hasHeader ? 1 : 0)) + " has more columns than the heading";
            return out;
        }
        rows[r].resize(columns);
    }
    t.rows = std::move(rows);
    dropSecrets(t);
    out.table = std::move(t);
    return out;
}

}  // namespace st::textimport

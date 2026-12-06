#include "terminal/core/Harness.h"

#include <algorithm>

namespace st::term {

namespace {
int hexValue(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

std::string trimmedText(std::span<const Cell> cells, const ClusterTable& clusters) {
    std::size_t n = cells.size();
    while (n > 0 && cells[n - 1].isEmptyText() && !cells[n - 1].isContinuation()) {
        --n;
    }
    std::string out;
    for (std::size_t i = 0; i < n; ++i) {
        if (cells[i].isContinuation()) {
            continue;
        }
        appendCellText(out, cells[i], clusters);
    }
    return out;
}
}  // namespace

TerminalHarness::TerminalHarness(int cols, int rows, std::size_t scrollback)
    : m_terminal(TerminalConfig{cols, rows, scrollback}) {
    m_terminal.callbacks.output = [this](std::string_view bytes) { m_response.append(bytes); };
}

void TerminalHarness::feedChunked(std::string_view bytes, std::size_t chunk) {
    chunk = std::max<std::size_t>(chunk, 1);
    for (std::size_t i = 0; i < bytes.size(); i += chunk) {
        feed(bytes.substr(i, chunk));
    }
}

std::string TerminalHarness::decodeScript(std::string_view script) {
    std::string out;
    for (std::size_t i = 0; i < script.size(); ++i) {
        const char c = script[i];
        if (c != '\\' || i + 1 >= script.size()) {
            out.push_back(c);
            continue;
        }
        const char n = script[++i];
        switch (n) {
            case 'e': out.push_back('\x1b'); break;
            case 'r': out.push_back('\r'); break;
            case 'n': out.push_back('\n'); break;
            case 't': out.push_back('\t'); break;
            case 'a': out.push_back('\a'); break;
            case 'b': out.push_back('\b'); break;
            case '\\': out.push_back('\\'); break;
            case 'x':
                if (i + 2 < script.size() && hexValue(script[i + 1]) >= 0 && hexValue(script[i + 2]) >= 0) {
                    out.push_back(static_cast<char>(hexValue(script[i + 1]) * 16 + hexValue(script[i + 2])));
                    i += 2;
                } else {
                    out += "\\x";
                }
                break;
            default:
                out.push_back('\\');
                out.push_back(n);
                break;
        }
    }
    return out;
}

std::string TerminalHarness::rowText(int row) const {
    return trimmedText(m_terminal.screen().row(row).cells, m_terminal.clusters());
}

std::string TerminalHarness::screenText() const {
    std::string out;
    for (int r = 0; r < m_terminal.rows(); ++r) {
        if (r > 0) {
            out.push_back('\n');
        }
        out += rowText(r);
    }
    return out;
}

std::string TerminalHarness::lineText(std::int64_t id) const {
    std::vector<Cell> scratch;
    bool wrapped = false;
    const auto cells = m_terminal.line(id, scratch, wrapped);
    return trimmedText(cells, m_terminal.clusters());
}

}  // namespace st::term

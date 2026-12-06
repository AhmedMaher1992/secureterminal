#include "terminal/core/Scrollback.h"

#include <algorithm>
#include <cstring>

namespace st::term {

namespace {

// Record layout (little-endian host order, memcpy'd):
//   u16 cellCount | u16 textBytes | u16 runCount | u8 flags | u8 pad
//   text[textBytes] | run[runCount]
// run = u16 startCell | u16 attrs | u32 fg | u32 bg   (12 bytes)
constexpr std::size_t kHeaderBytes = 8;
constexpr std::size_t kRunBytes = 12;
constexpr std::uint8_t kFlagWrapped = 1;
constexpr std::size_t kMaxCells = 0xFFFF;

template <typename T>
void put(std::vector<std::uint8_t>& buf, T value) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&value);
    buf.insert(buf.end(), p, p + sizeof(T));
}

template <typename T>
T get(const std::uint8_t* p) noexcept {
    T value;
    std::memcpy(&value, p, sizeof(T));
    return value;
}

// Decodes one UTF-8 scalar from data produced by appendUtf8 (always valid).
char32_t decodeUtf8(const std::uint8_t*& p) noexcept {
    const std::uint8_t b = *p++;
    if (b < 0x80) {
        return b;
    }
    if (b < 0xE0) {
        const char32_t v = (static_cast<char32_t>(b & 0x1F) << 6) | (p[0] & 0x3F);
        p += 1;
        return v;
    }
    if (b < 0xF0) {
        const char32_t v = (static_cast<char32_t>(b & 0x0F) << 12) |
                           (static_cast<char32_t>(p[0] & 0x3F) << 6) | (p[1] & 0x3F);
        p += 2;
        return v;
    }
    const char32_t v = (static_cast<char32_t>(b & 0x07) << 18) |
                       (static_cast<char32_t>(p[0] & 0x3F) << 12) |
                       (static_cast<char32_t>(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    p += 3;
    return v;
}

}  // namespace

Scrollback::Scrollback(ClusterTable& clusters, std::size_t maxLines)
    : m_clusters(clusters), m_maxLines(maxLines) {}

std::size_t Scrollback::memoryBytes() const noexcept {
    return m_chunks.size() * kChunkBytes + m_lines.size() * sizeof(LineRef) +
           (m_spare ? kChunkBytes : 0);
}

void Scrollback::setMaxLines(std::size_t maxLines) {
    m_maxLines = maxLines;
    while (m_lines.size() > m_maxLines) {
        evictFront();
    }
}

Scrollback::Chunk Scrollback::newChunk() {
    Chunk c;
    if (m_spare) {
        c.data = std::move(m_spare);
    } else {
        c.data.reset(new std::uint8_t[kChunkBytes]);
    }
    return c;
}

void Scrollback::evictFront() {
    const LineRef ref = m_lines.front();
    m_lines.pop_front();
    ++m_evicted;
    Chunk& chunk = m_chunks[ref.chunk - m_firstChunkSeq];
    --chunk.live;
    while (m_chunks.size() > 1 && m_chunks.front().live == 0) {
        m_spare = std::move(m_chunks.front().data);
        m_chunks.pop_front();
        ++m_firstChunkSeq;
    }
    if (m_chunks.size() == 1 && m_chunks.front().live == 0) {
        m_chunks.front().used = 0;
    }
}

void Scrollback::push(std::span<const Cell> cells, bool wrapped) {
    if (m_maxLines == 0) {
        return;
    }
    std::size_t n = std::min(cells.size(), kMaxCells);
    while (n > 0 && cells[n - 1].isVisuallyBlank()) {
        --n;
    }

    m_text.clear();
    m_runs.clear();
    m_text.reserve(n + 16);
    std::uint16_t runCount = 0;
    Style previous{};
    std::string utf8;
    for (std::size_t col = 0; col < n; ++col) {
        const Cell& cell = cells[col];
        if (cell.isContinuation()) {
            continue;
        }
        const Style style = cell.style();
        if (!(style == previous)) {
            put<std::uint16_t>(m_runs, static_cast<std::uint16_t>(col));
            put<std::uint16_t>(m_runs, style.attrs);
            put<std::uint32_t>(m_runs, style.fg);
            put<std::uint32_t>(m_runs, style.bg);
            ++runCount;
            previous = style;
        }
        if (cell.cp < 0x80) {  // fast path: ASCII (and empty cells, stored as a space)
            m_text.push_back(cell.cp == 0 ? std::uint8_t{' '} : static_cast<std::uint8_t>(cell.cp));
            continue;
        }
        utf8.clear();
        appendCellText(utf8, cell, m_clusters);
        m_text.insert(m_text.end(), utf8.begin(), utf8.end());
    }

    m_scratch.clear();
    put<std::uint16_t>(m_scratch, static_cast<std::uint16_t>(n));
    put<std::uint16_t>(m_scratch, static_cast<std::uint16_t>(m_text.size()));
    put<std::uint16_t>(m_scratch, runCount);
    put<std::uint8_t>(m_scratch, wrapped ? kFlagWrapped : std::uint8_t{0});
    put<std::uint8_t>(m_scratch, std::uint8_t{0});
    m_scratch.insert(m_scratch.end(), m_text.begin(), m_text.end());
    m_scratch.insert(m_scratch.end(), m_runs.begin(), m_runs.end());

    if (m_scratch.size() > kChunkBytes || m_text.size() > 0xFFFF) {
        return;  // pathological line; cannot be represented
    }
    if (m_chunks.empty() || m_chunks.back().used + m_scratch.size() > kChunkBytes) {
        m_chunks.push_back(newChunk());
    }
    Chunk& chunk = m_chunks.back();
    const auto seq = static_cast<std::uint32_t>(m_firstChunkSeq + m_chunks.size() - 1);
    std::memcpy(chunk.data.get() + chunk.used, m_scratch.data(), m_scratch.size());
    m_lines.push_back(LineRef{seq, chunk.used});
    chunk.used += static_cast<std::uint32_t>(m_scratch.size());
    ++chunk.live;

    if (m_lines.size() > m_maxLines) {
        evictFront();
    }
}

void Scrollback::clear() {
    m_evicted += m_lines.size();
    m_lines.clear();
    m_chunks.clear();
    m_spare.reset();
    m_firstChunkSeq = 0;
}

std::size_t Scrollback::recordSize(const std::uint8_t* record) noexcept {
    return kHeaderBytes + get<std::uint16_t>(record + 2) +
           static_cast<std::size_t>(get<std::uint16_t>(record + 4)) * kRunBytes;
}

void Scrollback::decode(const std::uint8_t* record, std::vector<Cell>& out, bool& wrapped) const {
    const std::size_t cellCount = get<std::uint16_t>(record);
    const std::size_t textBytes = get<std::uint16_t>(record + 2);
    const std::size_t runCount = get<std::uint16_t>(record + 4);
    wrapped = (record[6] & kFlagWrapped) != 0;
    const std::uint8_t* text = record + kHeaderBytes;
    const std::uint8_t* textEnd = text + textBytes;
    const std::uint8_t* runs = textEnd;

    out.assign(cellCount, Cell{});
    std::size_t runIndex = 0;
    Style style{};
    std::size_t col = 0;
    std::size_t lastBase = static_cast<std::size_t>(-1);

    while (text < textEnd) {
        const char32_t cp = decodeUtf8(text);
        const int width = charWidth(cp);
        if (width == 0 && lastBase != static_cast<std::size_t>(-1)) {
            out[lastBase].cp = m_clusters.combine(out[lastBase].cp, cp);
            continue;
        }
        const std::size_t w = width == 2 ? 2 : 1;
        if (col + w > out.size()) {
            out.resize(col + w);
        }
        while (runIndex < runCount) {
            const std::uint8_t* run = runs + runIndex * kRunBytes;
            if (get<std::uint16_t>(run) > col) {
                break;
            }
            style.attrs = get<std::uint16_t>(run + 2);
            style.fg = get<std::uint32_t>(run + 4);
            style.bg = get<std::uint32_t>(run + 8);
            ++runIndex;
        }
        Cell& cell = out[col];
        cell.cp = cp;
        cell.fg = style.fg;
        cell.bg = style.bg;
        cell.attrs = style.attrs;
        if (w == 2) {
            cell.attrs = static_cast<std::uint16_t>(cell.attrs | attr::Wide);
            Cell& second = out[col + 1];
            second.cp = 0;
            second.fg = style.fg;
            second.bg = style.bg;
            second.attrs = static_cast<std::uint16_t>(style.attrs | attr::Continuation);
        }
        lastBase = col;
        col += w;
    }
}

bool Scrollback::read(std::size_t index, std::vector<Cell>& out, bool& wrapped) const {
    if (index >= m_lines.size()) {
        return false;
    }
    const LineRef ref = m_lines[index];
    const Chunk& chunk = m_chunks[ref.chunk - m_firstChunkSeq];
    decode(chunk.data.get() + ref.offset, out, wrapped);
    return true;
}

bool Scrollback::popBack(std::vector<Cell>& out, bool& wrapped) {
    if (m_lines.empty()) {
        return false;
    }
    const LineRef ref = m_lines.back();
    Chunk& chunk = m_chunks[ref.chunk - m_firstChunkSeq];
    const std::uint8_t* record = chunk.data.get() + ref.offset;
    decode(record, out, wrapped);
    chunk.used = ref.offset;
    --chunk.live;
    m_lines.pop_back();
    if (chunk.live == 0 && m_chunks.size() > 1) {
        m_chunks.pop_back();
    }
    return true;
}

}  // namespace st::term

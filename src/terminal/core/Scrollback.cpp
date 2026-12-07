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

// Hot path (every line that scrolls off the screen): the record is encoded with raw pointer writes into reusable
// buffers and copied once into the chunk, so no allocation or checked container operation happens per cell.
void Scrollback::push(std::span<const Cell> cells, bool wrapped) {
    if (m_maxLines == 0) {
        return;
    }
    const Cell* const data = cells.data();
    std::size_t n = std::min(cells.size(), kMaxCells);
    while (n > 0 && data[n - 1].isVisuallyBlank()) {
        --n;
    }

    if (m_runs.size() < (n + 1) * kRunBytes) {
        m_runs.resize((n + 1) * kRunBytes);
    }
    if (m_text.size() < n + 16) {
        m_text.resize(n + 16);
    }
    std::size_t textLen = 0;
    std::size_t runLen = 0;
    std::uint16_t runCount = 0;
    Style previous{};
    for (std::size_t col = 0; col < n; ++col) {
        const Cell& cell = data[col];
        if (cell.isContinuation()) {
            continue;
        }
        const Style style = cell.style();
        if (!(style == previous)) {
            std::uint8_t* run = m_runs.data() + runLen;
            const auto start = static_cast<std::uint16_t>(col);
            std::memcpy(run, &start, 2);
            std::memcpy(run + 2, &style.attrs, 2);
            std::memcpy(run + 4, &style.fg, 4);
            std::memcpy(run + 8, &style.bg, 4);
            runLen += kRunBytes;
            ++runCount;
            previous = style;
        }
        if (cell.cp < 0x80) {  // fast path: ASCII (and empty cells, stored as a space)
            if (textLen >= m_text.size()) {
                m_text.resize(m_text.size() * 2);
            }
            m_text.data()[textLen++] = cell.cp == 0 ? std::uint8_t{' '} : static_cast<std::uint8_t>(cell.cp);
            continue;
        }
        m_utf8.clear();
        appendCellText(m_utf8, cell, m_clusters);
        if (textLen + m_utf8.size() > m_text.size()) {
            m_text.resize(std::max(m_text.size() * 2, textLen + m_utf8.size()));
        }
        std::memcpy(m_text.data() + textLen, m_utf8.data(), m_utf8.size());
        textLen += m_utf8.size();
    }

    const std::size_t recordBytes = kHeaderBytes + textLen + runLen;
    if (recordBytes > kChunkBytes || textLen > 0xFFFF) {
        return;  // pathological line; cannot be represented
    }
    if (m_chunks.empty() || m_chunks.back().used + recordBytes > kChunkBytes) {
        m_chunks.push_back(newChunk());
    }
    Chunk& chunk = m_chunks.back();
    const auto seq = static_cast<std::uint32_t>(m_firstChunkSeq + m_chunks.size() - 1);
    std::uint8_t* out = chunk.data.get() + chunk.used;
    const std::uint16_t header[3] = {static_cast<std::uint16_t>(n), static_cast<std::uint16_t>(textLen), runCount};
    std::memcpy(out, header, sizeof header);
    out[6] = wrapped ? kFlagWrapped : std::uint8_t{0};
    out[7] = 0;
    std::memcpy(out + kHeaderBytes, m_text.data(), textLen);
    std::memcpy(out + kHeaderBytes + textLen, m_runs.data(), runLen);
    m_lines.push_back(LineRef{seq, chunk.used});
    chunk.used += static_cast<std::uint32_t>(recordBytes);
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

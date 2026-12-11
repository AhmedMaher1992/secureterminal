#include "terminal/core/Scrollback.h"

#include <algorithm>
#include <cstring>

namespace st::term {

namespace {

// Record layout (little-endian host order, memcpy'd):
//   u16 cellCount | u16 textBytes | u16 runCount | u8 flags | u8 pad
//   text[textBytes] | run[runCount] | [kFlagLinks: u16 linkRunCount | linkRun[linkRunCount]]
// run = u16 startCell | u16 attrs | u32 fg | u32 bg   (12 bytes)
// linkRun = u16 startCell | u16 linkId (4 bytes; id 0 ends a link). Lines without OSC 8 links carry no link bytes.
constexpr std::size_t kHeaderBytes = 8;
constexpr std::size_t kRunBytes = 12;
constexpr std::size_t kLinkRunBytes = 4;
constexpr std::uint8_t kFlagWrapped = 1;
constexpr std::uint8_t kFlagLinks = 2;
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
    : m_clusters(clusters), m_maxLines(maxLines) {
    m_lines.setLimit(maxLines);
}

std::size_t Scrollback::memoryBytes() const noexcept {
    return m_chunks.size() * kChunkBytes + m_lines.bytes() + (m_spare ? kChunkBytes : 0);
}

void Scrollback::setMaxLines(std::size_t maxLines) {
    m_maxLines = maxLines;
    while (m_lines.size() > m_maxLines) {
        evictFront();
    }
    m_lines.setLimit(m_maxLines);
}

void Scrollback::LineIndex::push_back(const LineRef& ref) {
    const std::size_t j = m_head + m_size;
    const std::size_t block = blockOf(j);
    if (block == m_blocks.size()) {
        m_blocks.push_back(m_spare ? std::move(m_spare) : std::make_unique_for_overwrite<LineRef[]>(m_blockLines));
    }
    m_blocks[block][j - block * m_blockLines] = ref;
    ++m_size;
}

void Scrollback::LineIndex::pop_front() {
    --m_size;
    if (++m_head == m_blockLines) {
        m_head = 0;
        if (m_blocks.size() > 1) {
            m_spare = std::move(m_blocks.front());  // reused for the next block at the back
            m_blocks.pop_front();
        }
    }
}

void Scrollback::LineIndex::pop_back() {
    --m_size;
    const std::size_t used = (m_head + m_size + m_blockLines - 1) / m_blockLines;  // blocks still holding lines
    while (m_blocks.size() > std::max<std::size_t>(used, 1)) {
        m_spare = std::move(m_blocks.back());
        m_blocks.pop_back();
    }
}

void Scrollback::LineIndex::setLimit(std::size_t maxLines) {
    const std::size_t lines = maxLines >= kMaxBlockLines - 1 ? kMaxBlockLines : maxLines + 1;
    if (lines == m_blockLines) return;
    LineIndex fresh;
    fresh.m_blockLines = lines;
    for (std::size_t i = 0; i < m_size; ++i) fresh.push_back((*this)[i]);
    *this = std::move(fresh);
}

Scrollback::Chunk Scrollback::newChunk() {
    // The chunk freed by the last eviction is reused (one spare): without it every new chunk was a fresh heap block
    // with fresh pages, and a scrolling flood with a 10,000-line history ran 6-8 % slower (Phase 13, measured).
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
    if (m_linkRuns.size() < (n + 1) * kLinkRunBytes + 2) {
        m_linkRuns.resize((n + 1) * kLinkRunBytes + 2);
    }
    std::size_t linkLen = 2;  // the count comes first
    std::uint16_t linkRunCount = 0;
    std::uint16_t previousLink = 0;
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
        if (cell.link != previousLink) {
            std::uint8_t* run = m_linkRuns.data() + linkLen;
            const auto start = static_cast<std::uint16_t>(col);
            std::memcpy(run, &start, 2);
            std::memcpy(run + 2, &cell.link, 2);
            linkLen += kLinkRunBytes;
            ++linkRunCount;
            previousLink = cell.link;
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

    if (linkRunCount > 0) {
        std::memcpy(m_linkRuns.data(), &linkRunCount, 2);
    } else {
        linkLen = 0;
    }
    const std::size_t recordBytes = kHeaderBytes + textLen + runLen + linkLen;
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
    out[6] = static_cast<std::uint8_t>((wrapped ? kFlagWrapped : 0) | (linkRunCount > 0 ? kFlagLinks : 0));
    out[7] = 0;
    std::memcpy(out + kHeaderBytes, m_text.data(), textLen);
    std::memcpy(out + kHeaderBytes + textLen, m_runs.data(), runLen);
    if (linkLen > 0) {
        std::memcpy(out + kHeaderBytes + textLen + runLen, m_linkRuns.data(), linkLen);
    }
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
    std::size_t size = kHeaderBytes + get<std::uint16_t>(record + 2) +
                       static_cast<std::size_t>(get<std::uint16_t>(record + 4)) * kRunBytes;
    if ((record[6] & kFlagLinks) != 0) {
        size += 2 + static_cast<std::size_t>(get<std::uint16_t>(record + size)) * kLinkRunBytes;
    }
    return size;
}

void Scrollback::collectLinkIds(std::vector<bool>& used) const {
    for (std::size_t line = 0; line < m_lines.size(); ++line) {
        const LineRef& ref = m_lines[line];
        const std::uint8_t* record = m_chunks[ref.chunk - m_firstChunkSeq].data.get() + ref.offset;
        if ((record[6] & kFlagLinks) == 0) {
            continue;
        }
        const std::uint8_t* links = record + kHeaderBytes + get<std::uint16_t>(record + 2) +
                                    static_cast<std::size_t>(get<std::uint16_t>(record + 4)) * kRunBytes;
        const std::size_t count = get<std::uint16_t>(links);
        for (std::size_t i = 0; i < count; ++i) {
            const auto id = get<std::uint16_t>(links + 2 + i * kLinkRunBytes + 2);
            if (id < used.size()) {
                used[id] = true;
            }
        }
    }
}

void Scrollback::decode(const std::uint8_t* record, std::vector<Cell>& out, bool& wrapped) const {
    const std::size_t cellCount = get<std::uint16_t>(record);
    const std::size_t textBytes = get<std::uint16_t>(record + 2);
    const std::size_t runCount = get<std::uint16_t>(record + 4);
    wrapped = (record[6] & kFlagWrapped) != 0;
    const std::uint8_t* text = record + kHeaderBytes;
    const std::uint8_t* textEnd = text + textBytes;
    const std::uint8_t* runs = textEnd;
    const std::uint8_t* links = nullptr;
    std::size_t linkCount = 0;
    if ((record[6] & kFlagLinks) != 0) {
        links = runs + runCount * kRunBytes;
        linkCount = get<std::uint16_t>(links);
        links += 2;
    }
    std::size_t linkIndex = 0;
    std::uint16_t link = 0;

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
        while (linkIndex < linkCount && get<std::uint16_t>(links + linkIndex * kLinkRunBytes) <= col) {
            link = get<std::uint16_t>(links + linkIndex * kLinkRunBytes + 2);
            ++linkIndex;
        }
        Cell& cell = out[col];
        cell.cp = cp;
        cell.fg = style.fg;
        cell.bg = style.bg;
        cell.attrs = style.attrs;
        cell.link = link;
        if (w == 2) {
            cell.attrs = static_cast<std::uint16_t>(cell.attrs | attr::Wide);
            Cell& second = out[col + 1];
            second.cp = 0;
            second.fg = style.fg;
            second.bg = style.bg;
            second.attrs = static_cast<std::uint16_t>(style.attrs | attr::Continuation);
            second.link = link;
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

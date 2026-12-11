#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "terminal/core/Cell.h"
#include "terminal/core/Unicode.h"

namespace st::term {

// History of lines that scrolled off the top of the primary screen.
//
// Lines are stored packed, not as Cell arrays: trailing blanks are dropped,
// text is kept as UTF-8, and styles are kept as sparse runs (a line in the
// default style costs no style bytes at all). Packed lines live back-to-back in
// fixed-size chunks, so appending is O(line length), there is no per-line heap
// allocation, and evicting the oldest line frees whole chunks as they empty.
// Typical cost is ~1 byte per character plus ~12 bytes of overhead per line. OSC 8 links are kept as link-id runs
// (Phase 10): 2 bytes per line that has links plus 4 bytes per link start or end; lines without links pay nothing.
class Scrollback {
public:
    // Phase 13: 128 KiB less the Windows heap's 16-byte block header, so an allocation is exactly 128 KiB (a 256 KiB
    // request cost 2 % more, measured). Smaller than before because the spare chunk (the
    // last one freed, kept for the next) is part of what a full history costs: 1.3 bytes per line of a 100,000-line
    // history now, 2.6 before. Every line the engine can hold fits: the widest (4,096 columns, a style
    // change and a link on every cell) is about 81 KB.
    static constexpr std::size_t kChunkBytes = 128U * 1024U - 16U;

    Scrollback(ClusterTable& clusters, std::size_t maxLines);

    [[nodiscard]] std::size_t size() const noexcept { return m_lines.size(); }
    [[nodiscard]] std::size_t maxLines() const noexcept { return m_maxLines; }
    // Total number of lines ever dropped from the front (eviction or clear).
    [[nodiscard]] std::uint64_t evicted() const noexcept { return m_evicted; }
    [[nodiscard]] std::size_t memoryBytes() const noexcept;
    /// The part of memoryBytes() that is the line index (Phase 13).
    [[nodiscard]] std::size_t indexBytes() const noexcept { return m_lines.bytes(); }

    void setMaxLines(std::size_t maxLines);
    void push(std::span<const Cell> cells, bool wrapped);
    void clear();

    // Decodes line `index` (0 = oldest) into `out`. Returns false if out of range.
    bool read(std::size_t index, std::vector<Cell>& out, bool& wrapped) const;
    // Removes and decodes the newest line.
    bool popBack(std::vector<Cell>& out, bool& wrapped);
    // Marks every OSC 8 link id referenced by a history line (`used` is indexed by id; ids beyond its size are ignored).
    void collectLinkIds(std::vector<bool>& used) const;

private:
    struct LineRef {
        std::uint32_t chunk;   // absolute chunk sequence number
        std::uint32_t offset;  // byte offset inside the chunk
    };
    struct Chunk {
        std::unique_ptr<std::uint8_t[]> data;
        std::uint32_t used = 0;
        std::uint32_t live = 0;
    };
    // Phase 13: the line index in fixed blocks of at most 4,094 LineRefs (32,752 bytes: with the Windows heap's 16-byte
    // header exactly 32 KiB, which the heap stores without overhead; 8 KiB and 16 KiB blocks cost 36 % more, measured).
    // A history with a lower limit uses blocks of limit + 1 lines. 8 bytes per line plus at most two partly used
    // blocks and one spare. std::deque<LineRef> cost 30-35 bytes per line at a full 100,000-line history in MSVC (one heap block per
    // two lines plus its map entry; bench_terminal scenario I).
    class LineIndex {
    public:
        static constexpr std::size_t kMaxBlockLines = 4094;
        [[nodiscard]] std::size_t size() const noexcept { return m_size; }
        [[nodiscard]] bool empty() const noexcept { return m_size == 0; }
        /// Bytes held by the blocks.
        [[nodiscard]] std::size_t bytes() const noexcept { return (m_blocks.size() + (m_spare ? 1 : 0)) * m_blockLines * sizeof(LineRef); }
        [[nodiscard]] const LineRef& operator[](std::size_t i) const noexcept {
            const std::size_t j = m_head + i;
            const std::size_t block = blockOf(j);
            return m_blocks[block][j - block * m_blockLines];
        }
        [[nodiscard]] const LineRef& front() const noexcept { return m_blocks.front()[m_head]; }
        [[nodiscard]] const LineRef& back() const noexcept { return (*this)[m_size - 1]; }
        void push_back(const LineRef& ref);
        void pop_front();
        void pop_back();
        void clear() noexcept {
            m_blocks.clear();
            m_spare.reset();
            m_head = m_size = 0;
        }
        /// The block size for a history of `maxLines` lines; the lines held are moved into new blocks when it changes.
        void setLimit(std::size_t maxLines);

    private:
        // Full-size blocks divide by a constant (a multiplication); only small histories pay a real division.
        [[nodiscard]] std::size_t blockOf(std::size_t j) const noexcept {
            return m_blockLines == kMaxBlockLines ? j / kMaxBlockLines : j / m_blockLines;
        }
        std::deque<std::unique_ptr<LineRef[]>> m_blocks;
        std::unique_ptr<LineRef[]> m_spare;  // the last block freed (resize pulls lines back and pushes them again)
        std::size_t m_blockLines = kMaxBlockLines;
        std::size_t m_head = 0;  // index of the first line inside m_blocks.front()
        std::size_t m_size = 0;
    };

    void evictFront();
    void decode(const std::uint8_t* record, std::vector<Cell>& out, bool& wrapped) const;
    static std::size_t recordSize(const std::uint8_t* record) noexcept;
    Chunk newChunk();

    ClusterTable& m_clusters;
    std::size_t m_maxLines;
    std::uint64_t m_evicted = 0;
    std::uint32_t m_firstChunkSeq = 0;
    std::deque<Chunk> m_chunks;
    LineIndex m_lines;
    std::unique_ptr<std::uint8_t[]> m_spare;  // the last chunk freed, reused by the next one
    // Reusable encode buffers for push(); their sizes are capacities, not contents.
    std::vector<std::uint8_t> m_runs;
    std::vector<std::uint8_t> m_text;
    std::vector<std::uint8_t> m_linkRuns;
    std::string m_utf8;
};

}  // namespace st::term

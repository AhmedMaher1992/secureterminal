#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "terminal/core/Cell.h"

namespace st::term {

// Terminal column width of a code point: 0 (combining/format), 1 or 2 (East
// Asian Wide/Fullwidth, emoji presentation). Control characters return 0.
[[nodiscard]] int charWidth(char32_t cp) noexcept;

void appendUtf8(std::string& out, char32_t cp);

// Interns "base + combining marks" sequences so a cell can reference a whole
// grapheme cluster with a single 32-bit value. Bounded: when full, extra marks
// are dropped rather than growing without limit.
class ClusterTable {
public:
    static constexpr std::size_t kMaxEntries = 1U << 16;
    static constexpr std::size_t kMaxClusterLength = 8;

    // Returns the cell value representing `base` followed by `mark`.
    [[nodiscard]] char32_t combine(char32_t base, char32_t mark);
    [[nodiscard]] std::u32string_view view(char32_t clusterCp) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return m_entries.size(); }

private:
    std::vector<std::u32string> m_entries;
    std::unordered_map<std::u32string, std::uint32_t> m_index;
};

// Appends the text of a cell as UTF-8 (an empty cell becomes a space).
void appendCellText(std::string& out, const Cell& cell, const ClusterTable& clusters);

}  // namespace st::term

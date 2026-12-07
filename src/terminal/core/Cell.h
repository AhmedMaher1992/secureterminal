#pragma once

#include <cstdint>
#include <type_traits>

namespace st::term {

// A color is a packed 32-bit value: the top byte is the kind, the low 24 bits
// the payload. Default colors resolve through the renderer's palette.
using Color = std::uint32_t;

enum class ColorKind : std::uint8_t { Default = 0, Indexed = 1, Rgb = 2 };

inline constexpr Color kDefaultColor = 0;

[[nodiscard]] constexpr Color indexedColor(std::uint8_t index) noexcept {
    return (1U << 24) | index;
}
[[nodiscard]] constexpr Color rgbColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
    return (2U << 24) | (static_cast<Color>(r) << 16) | (static_cast<Color>(g) << 8) | b;
}
[[nodiscard]] constexpr ColorKind colorKind(Color c) noexcept {
    return static_cast<ColorKind>(c >> 24);
}
[[nodiscard]] constexpr std::uint8_t colorIndex(Color c) noexcept {
    return static_cast<std::uint8_t>(c & 0xFFU);
}
[[nodiscard]] constexpr std::uint8_t colorR(Color c) noexcept {
    return static_cast<std::uint8_t>((c >> 16) & 0xFFU);
}
[[nodiscard]] constexpr std::uint8_t colorG(Color c) noexcept {
    return static_cast<std::uint8_t>((c >> 8) & 0xFFU);
}
[[nodiscard]] constexpr std::uint8_t colorB(Color c) noexcept {
    return static_cast<std::uint8_t>(c & 0xFFU);
}

namespace attr {
inline constexpr std::uint16_t Bold = 1U << 0;
inline constexpr std::uint16_t Dim = 1U << 1;
inline constexpr std::uint16_t Italic = 1U << 2;
inline constexpr std::uint16_t Underline = 1U << 3;
inline constexpr std::uint16_t Strike = 1U << 4;
inline constexpr std::uint16_t Inverse = 1U << 5;
inline constexpr std::uint16_t Blink = 1U << 6;
inline constexpr std::uint16_t Hidden = 1U << 7;
// Structural flags, set by the engine and never by SGR.
inline constexpr std::uint16_t Wide = 1U << 8;          // first cell of a 2-column character
inline constexpr std::uint16_t Continuation = 1U << 9;  // second cell of a 2-column character
inline constexpr std::uint16_t Spacer = 1U << 10;       // filler left when a wide char wraps
inline constexpr std::uint16_t kStructural = Wide | Continuation | Spacer;
}  // namespace attr

// Graphic rendition applied to newly written cells.
struct Style {
    Color fg = kDefaultColor;
    Color bg = kDefaultColor;
    std::uint16_t attrs = 0;

    friend bool operator==(const Style&, const Style&) = default;
};

// One terminal cell, 16 bytes, trivially copyable. `cp` is 0 for an empty cell,
// a Unicode scalar value, or (top bit set) an index into the ClusterTable for a
// base character followed by combining marks.
struct Cell {
    static constexpr char32_t kClusterBit = 0x80000000U;

    char32_t cp = 0;
    Color fg = kDefaultColor;
    Color bg = kDefaultColor;
    std::uint16_t attrs = 0;
    std::uint16_t link = 0;  // OSC 8 hyperlink id (0 = none), see Terminal::linkTarget(); kept in history (Phase 10)

    [[nodiscard]] bool isWide() const noexcept { return (attrs & attr::Wide) != 0; }
    [[nodiscard]] bool isContinuation() const noexcept { return (attrs & attr::Continuation) != 0; }
    [[nodiscard]] bool hasCluster() const noexcept { return (cp & kClusterBit) != 0; }
    [[nodiscard]] bool isEmptyText() const noexcept { return cp == 0 || cp == U' '; }

    // True when the cell would look identical to a default blank cell.
    [[nodiscard]] bool isVisuallyBlank() const noexcept {
        return isEmptyText() && bg == kDefaultColor &&
               (attrs & (attr::Inverse | attr::Underline | attr::Strike | attr::Wide |
                         attr::Continuation)) == 0;
    }

    [[nodiscard]] Style style() const noexcept {
        return Style{fg, bg, static_cast<std::uint16_t>(attrs & ~attr::kStructural)};
    }

    [[nodiscard]] static Cell blank(Color background) noexcept {
        Cell c;
        c.bg = background;
        return c;
    }
};

static_assert(sizeof(Cell) == 16, "Cell must stay compact");
static_assert(std::is_trivially_copyable_v<Cell>);

}  // namespace st::term

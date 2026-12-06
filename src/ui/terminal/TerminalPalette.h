#pragma once

#include <QColor>
#include <array>
#include <cstdint>

#include "terminal/core/Cell.h"

namespace st::ui {

// Colors used to draw a terminal: the 256-entry indexed palette plus the
// default foreground/background and cursor/selection colors. Colors are plain
// QRgb values (no QColor objects per cell).
struct TerminalPalette {
    QRgb foreground = 0xFFCCCCCC;
    QRgb background = 0xFF1E1E1E;
    QRgb cursor = 0xFFAEAFAD;
    QRgb selectionBackground = 0xFF264F78;
    QRgb searchBackground = 0xFF665B20;
    std::array<QRgb, 256> indexed{};

    [[nodiscard]] static TerminalPalette dark();
    [[nodiscard]] static TerminalPalette light();
    [[nodiscard]] static TerminalPalette solarizedDark();   // Ethan Schoonover's Solarized (MIT), standard ANSI mapping
    [[nodiscard]] static TerminalPalette solarizedLight();
    [[nodiscard]] static TerminalPalette highContrast();
    /// foreground, background, cursor, selection, ANSI 0-15 as 0xRRGGBB; colours 16-255 are the standard xterm cube.
    [[nodiscard]] static TerminalPalette fromCustom(const std::array<std::uint32_t, 20>& colors);
    /// The inverse of fromCustom() (only the 20 configurable colours).
    [[nodiscard]] std::array<std::uint32_t, 20> customColors() const;

    [[nodiscard]] QRgb resolve(st::term::Color color, bool asForeground) const noexcept;
};

// Linear blend of two colors; t = 0 gives `a`, t = 1 gives `b`.
[[nodiscard]] QRgb blend(QRgb a, QRgb b, int percentOfB) noexcept;

}  // namespace st::ui

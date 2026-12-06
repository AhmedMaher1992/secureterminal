#include "ui/terminal/TerminalPalette.h"

namespace st::ui {

namespace {

void fillExtendedColors(std::array<QRgb, 256>& table) {
    static constexpr int kLevels[6] = {0, 95, 135, 175, 215, 255};
    for (int i = 0; i < 216; ++i) {
        table[static_cast<std::size_t>(16 + i)] =
            qRgb(kLevels[(i / 36) % 6], kLevels[(i / 6) % 6], kLevels[i % 6]);
    }
    for (int i = 0; i < 24; ++i) {
        const int v = 8 + i * 10;
        table[static_cast<std::size_t>(232 + i)] = qRgb(v, v, v);
    }
}

}  // namespace

TerminalPalette TerminalPalette::dark() {
    TerminalPalette p;
    const QRgb ansi[16] = {
        qRgb(0x00, 0x00, 0x00), qRgb(0xCD, 0x31, 0x31), qRgb(0x0D, 0xBC, 0x79), qRgb(0xE5, 0xE5, 0x10),
        qRgb(0x24, 0x72, 0xC8), qRgb(0xBC, 0x3F, 0xBC), qRgb(0x11, 0xA8, 0xCD), qRgb(0xE5, 0xE5, 0xE5),
        qRgb(0x66, 0x66, 0x66), qRgb(0xF1, 0x4C, 0x4C), qRgb(0x23, 0xD1, 0x8B), qRgb(0xF5, 0xF5, 0x43),
        qRgb(0x3B, 0x8E, 0xEA), qRgb(0xD6, 0x70, 0xD6), qRgb(0x29, 0xB8, 0xDB), qRgb(0xFF, 0xFF, 0xFF),
    };
    for (std::size_t i = 0; i < 16; ++i) {
        p.indexed[i] = ansi[i];
    }
    fillExtendedColors(p.indexed);
    return p;
}

TerminalPalette TerminalPalette::light() {
    TerminalPalette p = dark();
    p.foreground = qRgb(0x33, 0x33, 0x33);
    p.background = qRgb(0xFF, 0xFF, 0xFF);
    p.cursor = qRgb(0x33, 0x33, 0x33);
    p.selectionBackground = qRgb(0xAD, 0xD6, 0xFF);
    p.indexed[7] = qRgb(0x55, 0x55, 0x55);
    p.indexed[15] = qRgb(0x22, 0x22, 0x22);
    return p;
}

QRgb TerminalPalette::resolve(st::term::Color color, bool asForeground) const noexcept {
    switch (st::term::colorKind(color)) {
        case st::term::ColorKind::Indexed: return indexed[st::term::colorIndex(color)];
        case st::term::ColorKind::Rgb:
            return qRgb(st::term::colorR(color), st::term::colorG(color), st::term::colorB(color));
        case st::term::ColorKind::Default: break;
    }
    return asForeground ? foreground : background;
}

QRgb blend(QRgb a, QRgb b, int percentOfB) noexcept {
    const int pa = 100 - percentOfB;
    return qRgb((qRed(a) * pa + qRed(b) * percentOfB) / 100, (qGreen(a) * pa + qGreen(b) * percentOfB) / 100,
                (qBlue(a) * pa + qBlue(b) * percentOfB) / 100);
}

}  // namespace st::ui

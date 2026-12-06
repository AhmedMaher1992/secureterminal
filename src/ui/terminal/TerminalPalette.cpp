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

namespace {
TerminalPalette withAnsi(QRgb fg, QRgb bg, QRgb cursor, QRgb selection, const QRgb (&ansi)[16]) {
    TerminalPalette p = TerminalPalette::dark();
    p.foreground = fg;
    p.background = bg;
    p.cursor = cursor;
    p.selectionBackground = selection;
    for (std::size_t i = 0; i < 16; ++i) p.indexed[i] = ansi[i];
    return p;
}

// Solarized base and accent colours.
constexpr QRgb kBase03 = 0xFF002B36, kBase02 = 0xFF073642, kBase01 = 0xFF586E75, kBase00 = 0xFF657B83, kBase0 = 0xFF839496,
               kBase1 = 0xFF93A1A1, kBase2 = 0xFFEEE8D5, kBase3 = 0xFFFDF6E3, kYellow = 0xFFB58900, kOrange = 0xFFCB4B16,
               kRed = 0xFFDC322F, kMagenta = 0xFFD33682, kViolet = 0xFF6C71C4, kBlue = 0xFF268BD2, kCyan = 0xFF2AA198,
               kGreen = 0xFF859900;
constexpr QRgb kSolarizedAnsi[16] = {kBase02, kRed,    kGreen, kYellow, kBlue,  kMagenta, kCyan,   kBase2,
                                     kBase03, kOrange, kBase01, kBase00, kBase0, kViolet,  kBase1, kBase3};
}  // namespace

TerminalPalette TerminalPalette::solarizedDark() { return withAnsi(kBase0, kBase03, kBase1, kBase02, kSolarizedAnsi); }

TerminalPalette TerminalPalette::solarizedLight() { return withAnsi(kBase00, kBase3, kBase01, kBase2, kSolarizedAnsi); }

TerminalPalette TerminalPalette::highContrast() {
    static constexpr QRgb ansi[16] = {0xFF000000, 0xFFFF5555, 0xFF55FF55, 0xFFFFFF55, 0xFF5C5CFF, 0xFFFF55FF, 0xFF55FFFF, 0xFFFFFFFF,
                                      0xFF7F7F7F, 0xFFFF8080, 0xFF80FF80, 0xFFFFFF80, 0xFF8080FF, 0xFFFF80FF, 0xFF80FFFF, 0xFFFFFFFF};
    return withAnsi(0xFFFFFFFF, 0xFF000000, 0xFFFFFF00, 0xFF1F4FBF, ansi);
}

TerminalPalette TerminalPalette::fromCustom(const std::array<std::uint32_t, 20>& c) {
    QRgb ansi[16];
    for (std::size_t i = 0; i < 16; ++i) ansi[i] = 0xFF000000u | (c[4 + i] & 0xFFFFFFu);
    return withAnsi(0xFF000000u | (c[0] & 0xFFFFFFu), 0xFF000000u | (c[1] & 0xFFFFFFu), 0xFF000000u | (c[2] & 0xFFFFFFu),
                    0xFF000000u | (c[3] & 0xFFFFFFu), ansi);
}

std::array<std::uint32_t, 20> TerminalPalette::customColors() const {
    std::array<std::uint32_t, 20> c{};
    c[0] = foreground & 0xFFFFFFu;
    c[1] = background & 0xFFFFFFu;
    c[2] = cursor & 0xFFFFFFu;
    c[3] = selectionBackground & 0xFFFFFFu;
    for (std::size_t i = 0; i < 16; ++i) c[4 + i] = indexed[i] & 0xFFFFFFu;
    return c;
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

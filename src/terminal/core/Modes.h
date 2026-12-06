#pragma once

#include <bitset>
#include <cstddef>
#include <cstdint>

namespace st::term {

// Terminal modes with independent boolean state. Adding a mode means adding an
// enumerator and a row to kModeTable; side effects, if any, go into
// Terminal::onModeChanged and nothing else needs to change.
enum class Mode : std::uint8_t {
    Insert,             // IRM   (ANSI 4)
    NewLine,            // LNM   (ANSI 20)
    AppCursorKeys,      // DECCKM (?1)
    ReverseVideo,       // DECSCNM (?5)
    Origin,             // DECOM (?6)
    AutoWrap,           // DECAWM (?7)
    CursorBlink,        // ATT610 (?12)
    CursorVisible,      // DECTCEM (?25)
    AppKeypad,          // DECNKM (?66) / DECKPAM
    MouseX10,           // ?9
    MouseNormal,        // ?1000
    MouseButton,        // ?1002
    MouseAny,           // ?1003
    FocusReporting,     // ?1004
    MouseSgr,           // ?1006
    AltScreen,          // ?1049 (state only; switching handled by Terminal)
    BracketedPaste,     // ?2004
    SynchronizedOutput, // ?2026
    kCount,
};

struct ModeDef {
    int number;
    bool isPrivate;
    Mode mode;
};

inline constexpr ModeDef kModeTable[] = {
    {4, false, Mode::Insert},
    {20, false, Mode::NewLine},
    {1, true, Mode::AppCursorKeys},
    {5, true, Mode::ReverseVideo},
    {6, true, Mode::Origin},
    {7, true, Mode::AutoWrap},
    {12, true, Mode::CursorBlink},
    {25, true, Mode::CursorVisible},
    {66, true, Mode::AppKeypad},
    {9, true, Mode::MouseX10},
    {1000, true, Mode::MouseNormal},
    {1002, true, Mode::MouseButton},
    {1003, true, Mode::MouseAny},
    {1004, true, Mode::FocusReporting},
    {1006, true, Mode::MouseSgr},
    {1049, true, Mode::AltScreen},
    {2004, true, Mode::BracketedPaste},
    {2026, true, Mode::SynchronizedOutput},
};

class ModeSet {
public:
    [[nodiscard]] bool test(Mode m) const noexcept { return m_bits.test(static_cast<std::size_t>(m)); }
    void set(Mode m, bool value) noexcept { m_bits.set(static_cast<std::size_t>(m), value); }
    void reset() noexcept { m_bits.reset(); }

private:
    std::bitset<static_cast<std::size_t>(Mode::kCount)> m_bits;
};

enum class MouseTracking : std::uint8_t { None, X10, Normal, Button, Any };

}  // namespace st::term

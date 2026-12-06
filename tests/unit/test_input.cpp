#include "TestSupport.h"

using namespace tt;

namespace {

std::string key(Key k, std::uint8_t mods = 0, const InputModes& modes = {}) {
    KeyEvent e;
    e.key = k;
    e.modifiers = mods;
    return encodeKey(e, modes);
}

std::string ch(char32_t c, std::uint8_t mods = 0, const InputModes& modes = {}) {
    KeyEvent e;
    e.key = Key::Character;
    e.ch = c;
    e.modifiers = mods;
    return encodeKey(e, modes);
}

InputModes appCursor() {
    InputModes m;
    m.appCursorKeys = true;
    return m;
}

#define COMPARE_BYTES(actual, expected) QCOMPARE(QString::fromLatin1(QByteArray::fromStdString(actual).toHex(' ')), \
                                                 QString::fromLatin1(QByteArray(expected).toHex(' ')))

}  // namespace

class TestInput : public QObject {
    Q_OBJECT
private slots:
    void printableCharacters() {
        COMPARE_BYTES(ch(U'a'), "a");
        COMPARE_BYTES(ch(U'Z'), "Z");
        COMPARE_BYTES(ch(U'é'), "\xC3\xA9");
        COMPARE_BYTES(ch(U'中'), "\xE4\xB8\xAD");
        COMPARE_BYTES(ch(0x1F600), "\xF0\x9F\x98\x80");
        COMPARE_BYTES(ch(0), "");
    }

    void controlCombinations() {
        COMPARE_BYTES(ch(U'a', mod::Ctrl), "\x01");
        COMPARE_BYTES(ch(U'C', mod::Ctrl), "\x03");
        COMPARE_BYTES(ch(U'z', mod::Ctrl), "\x1a");
        QVERIFY(ch(U' ', mod::Ctrl) == std::string(1, '\0'));
        COMPARE_BYTES(ch(U'[', mod::Ctrl), "\x1b");
        COMPARE_BYTES(ch(U'\\', mod::Ctrl), "\x1c");
        COMPARE_BYTES(ch(U']', mod::Ctrl), "\x1d");
        COMPARE_BYTES(ch(U'_', mod::Ctrl), "\x1f");
        COMPARE_BYTES(ch(U'?', mod::Ctrl), "\x7f");
    }

    void altCombinationsSendEscapePrefix() {
        COMPARE_BYTES(ch(U'x', mod::Alt), "\x1bx");
        COMPARE_BYTES(ch(U'b', mod::Alt | mod::Ctrl), "\x1b\x02");
        COMPARE_BYTES(ch(U'é', mod::Alt), "\x1b\xC3\xA9");
        COMPARE_BYTES(key(Key::Enter, mod::Alt), "\x1b\r");
        COMPARE_BYTES(key(Key::Backspace, mod::Alt), "\x1b\x7f");
    }

    void editingKeys() {
        COMPARE_BYTES(key(Key::Enter), "\r");
        COMPARE_BYTES(key(Key::Backspace), "\x7f");
        COMPARE_BYTES(key(Key::Backspace, mod::Ctrl), "\x08");
        COMPARE_BYTES(key(Key::Tab), "\t");
        COMPARE_BYTES(key(Key::BackTab), "\x1b[Z");
        COMPARE_BYTES(key(Key::Escape), "\x1b");
        InputModes nl;
        nl.newLine = true;
        COMPARE_BYTES(key(Key::Enter, 0, nl), "\r\n");
    }

    void arrowKeysDependOnApplicationCursorMode() {
        COMPARE_BYTES(key(Key::Up), "\x1b[A");
        COMPARE_BYTES(key(Key::Down), "\x1b[B");
        COMPARE_BYTES(key(Key::Right), "\x1b[C");
        COMPARE_BYTES(key(Key::Left), "\x1b[D");
        COMPARE_BYTES(key(Key::Up, 0, appCursor()), "\x1bOA");
        COMPARE_BYTES(key(Key::Down, 0, appCursor()), "\x1bOB");
        COMPARE_BYTES(key(Key::Right, 0, appCursor()), "\x1bOC");
        COMPARE_BYTES(key(Key::Left, 0, appCursor()), "\x1bOD");
    }

    void modifiedArrowsUseParameterForm() {
        COMPARE_BYTES(key(Key::Up, mod::Ctrl), "\x1b[1;5A");
        COMPARE_BYTES(key(Key::Left, mod::Shift), "\x1b[1;2D");
        COMPARE_BYTES(key(Key::Right, mod::Alt), "\x1b[1;3C");
        COMPARE_BYTES(key(Key::Down, mod::Ctrl | mod::Shift), "\x1b[1;6B");
        COMPARE_BYTES(key(Key::Up, mod::Ctrl, appCursor()), "\x1b[1;5A");  // modifiers win over DECCKM
    }

    void homeEndAndNavigation() {
        COMPARE_BYTES(key(Key::Home), "\x1b[H");
        COMPARE_BYTES(key(Key::End), "\x1b[F");
        COMPARE_BYTES(key(Key::Home, 0, appCursor()), "\x1bOH");
        COMPARE_BYTES(key(Key::End, 0, appCursor()), "\x1bOF");
        COMPARE_BYTES(key(Key::Insert), "\x1b[2~");
        COMPARE_BYTES(key(Key::Delete), "\x1b[3~");
        COMPARE_BYTES(key(Key::PageUp), "\x1b[5~");
        COMPARE_BYTES(key(Key::PageDown), "\x1b[6~");
        COMPARE_BYTES(key(Key::Delete, mod::Ctrl), "\x1b[3;5~");
        COMPARE_BYTES(key(Key::PageUp, mod::Shift), "\x1b[5;2~");
    }

    void functionKeys() {
        COMPARE_BYTES(key(Key::F1), "\x1bOP");
        COMPARE_BYTES(key(Key::F2), "\x1bOQ");
        COMPARE_BYTES(key(Key::F3), "\x1bOR");
        COMPARE_BYTES(key(Key::F4), "\x1bOS");
        COMPARE_BYTES(key(Key::F5), "\x1b[15~");
        COMPARE_BYTES(key(Key::F6), "\x1b[17~");
        COMPARE_BYTES(key(Key::F7), "\x1b[18~");
        COMPARE_BYTES(key(Key::F8), "\x1b[19~");
        COMPARE_BYTES(key(Key::F9), "\x1b[20~");
        COMPARE_BYTES(key(Key::F10), "\x1b[21~");
        COMPARE_BYTES(key(Key::F11), "\x1b[23~");
        COMPARE_BYTES(key(Key::F12), "\x1b[24~");
        COMPARE_BYTES(key(Key::F5, mod::Shift), "\x1b[15;2~");
        COMPARE_BYTES(key(Key::F1, mod::Ctrl), "\x1b[1;5P");
    }

    void keypadFollowsApplicationKeypadMode() {
        InputModes app;
        app.appKeypad = true;
        COMPARE_BYTES(key(Key::Keypad5), "5");
        COMPARE_BYTES(key(Key::Keypad5, 0, app), "\x1bOu");
        COMPARE_BYTES(key(Key::KeypadEnter), "\r");
        COMPARE_BYTES(key(Key::KeypadEnter, 0, app), "\x1bOM");
        COMPARE_BYTES(key(Key::KeypadPlus, 0, app), "\x1bOk");
        COMPARE_BYTES(key(Key::KeypadMinus), "-");
    }

    void pasteWithoutBracketing() {
        COMPARE_BYTES(encodePaste("a\r\nb\nc\rd", false), "a\rb\rc\rd");
    }

    void bracketedPasteFramesAndSanitizes() {
        COMPARE_BYTES(encodePaste("ls\n", true), "\x1b[200~ls\r\x1b[201~");
        // An embedded end marker must not terminate the bracket early.
        const std::string evil = encodePaste("a\x1b[201~rm -rf /", true);
        QCOMPARE(QString::fromStdString(evil).count(QString("\x1b[201~")), 1);
        QVERIFY(evil.ends_with("\x1b[201~"));
        const std::string nested = encodePaste("\x1b[2\x1b[201~01~tail", true);
        QCOMPARE(QString::fromStdString(nested).count(QString("\x1b[201~")), 1);
    }

    void focusReports() {
        InputModes m;
        COMPARE_BYTES(encodeFocus(true, m), "");
        m.focusReporting = true;
        COMPARE_BYTES(encodeFocus(true, m), "\x1b[I");
        COMPARE_BYTES(encodeFocus(false, m), "\x1b[O");
    }

    void sgrMouseReports() {
        InputModes m;
        m.mouse = MouseTracking::Normal;
        m.mouseSgr = true;
        MouseEvent e;
        e.col = 0;
        e.row = 0;
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[<0;1;1M");
        e.action = MouseAction::Release;
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[<0;1;1m");
        e.action = MouseAction::Press;
        e.button = 2;
        e.col = 9;
        e.row = 4;
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[<2;10;5M");
        e.button = 0;
        e.modifiers = mod::Ctrl | mod::Shift;
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[<20;10;5M");
        e.action = MouseAction::WheelUp;
        e.modifiers = 0;
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[<64;10;5M");
        e.action = MouseAction::WheelDown;
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[<65;10;5M");
        e.col = 500;  // SGR has no coordinate limit
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[<65;501;5M");
    }

    void legacyMouseReports() {
        InputModes m;
        m.mouse = MouseTracking::Normal;
        MouseEvent e;
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[M !!");
        e.action = MouseAction::Release;
        COMPARE_BYTES(encodeMouse(e, m), "\x1b[M#!!");  // release is button 3
        e.action = MouseAction::Press;
        e.col = 300;
        COMPARE_BYTES(encodeMouse(e, m), "");  // coordinates beyond the legacy range
    }

    void trackingLevelsFilterEvents() {
        MouseEvent motion;
        motion.action = MouseAction::Motion;
        motion.button = 0;
        MouseEvent hover = motion;
        hover.button = -1;
        MouseEvent release;
        release.action = MouseAction::Release;

        InputModes m;
        m.mouseSgr = true;
        QCOMPARE(QString::fromStdString(encodeMouse(motion, m)), QString());  // tracking off

        m.mouse = MouseTracking::X10;
        QVERIFY(encodeMouse(motion, m).empty());
        QVERIFY(encodeMouse(release, m).empty());

        m.mouse = MouseTracking::Normal;
        QVERIFY(encodeMouse(motion, m).empty());
        QVERIFY(!encodeMouse(release, m).empty());

        m.mouse = MouseTracking::Button;
        COMPARE_BYTES(encodeMouse(motion, m), "\x1b[<32;1;1M");
        QVERIFY(encodeMouse(hover, m).empty());

        m.mouse = MouseTracking::Any;
        COMPARE_BYTES(encodeMouse(hover, m), "\x1b[<35;1;1M");
    }

    void terminalModesDriveTheEncoder() {
        TerminalHarness h(20, 5);
        COMPARE_BYTES(key(Key::Up, 0, h.term().inputModes()), "\x1b[A");
        h.feedScript(R"(\e[?1h\e=)");
        COMPARE_BYTES(key(Key::Up, 0, h.term().inputModes()), "\x1bOA");
        COMPARE_BYTES(key(Key::Keypad1, 0, h.term().inputModes()), "\x1bOq");
        h.feedScript(R"(\e[?1l\e>)");
        COMPARE_BYTES(key(Key::Up, 0, h.term().inputModes()), "\x1b[A");
        h.feedScript(R"(\e[?2004h\e[?1004h)");
        QVERIFY(h.term().inputModes().bracketedPaste);
        QVERIFY(h.term().inputModes().focusReporting);
        h.feedScript(R"(\e[?1002h\e[?1006h)");
        MouseEvent e;
        COMPARE_BYTES(encodeMouse(e, h.term().inputModes()), "\x1b[<0;1;1M");
    }

    void unknownKeysProduceNothing() { QVERIFY(key(Key::Character).empty()); }
};

QTEST_APPLESS_MAIN(TestInput)
#include "test_input.moc"

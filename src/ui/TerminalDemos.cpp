#include "ui/TerminalDemos.h"

#include <string>

#include "terminal/core/Harness.h"

namespace st::ui::demos {

namespace {

QByteArray decode(const std::string& script) {
    const std::string bytes = st::term::TerminalHarness::decodeScript(script);
    return QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size()));
}

QByteArray hello() {
    return decode(R"(\e[2J\e[H\e[1mHello World\e[0m\r\n\r\n$ echo hello\r\nhello\r\n$ )");
}

QByteArray colors() {
    std::string s = R"(\e[2J\e[H\e[1mANSI colors\e[0m\r\n)";
    for (int i = 0; i < 8; ++i) {
        s += "\x1b[4" + std::to_string(i) + "m  \x1b[0m";
    }
    s += "  ";
    for (int i = 0; i < 8; ++i) {
        s += "\x1b[10" + std::to_string(i) + "m  \x1b[0m";
    }
    s += R"(\r\n\e[31mRed\e[0m \e[32mGreen\e[0m \e[34mBlue\e[0m \e[91mBright red\e[0m \e[92mBright green\e[0m \e[94mBright blue\e[0m\r\n)";
    s += R"(\r\n\e[1m256 colors\e[0m\r\n)";
    for (int row = 0; row < 16; ++row) {
        for (int col = 0; col < 16; ++col) {
            s += "\x1b[48;5;" + std::to_string(row * 16 + col) + "m  ";
        }
        s += R"(\e[0m\r\n)";
    }
    s += R"(\r\n\e[1mTrueColor\e[0m\r\n)";
    for (int i = 0; i < 64; ++i) {
        const int r = 255 - i * 4;
        const int g = i < 32 ? i * 8 : 255 - (i - 32) * 8;
        const int b = i * 4;
        s += "\x1b[48;2;" + std::to_string(r) + ";" + std::to_string(g) + ";" + std::to_string(b) + "m ";
    }
    s += R"(\e[0m\r\n\e[38;2;255;128;0mOrange text (38;2;255;128;0)\e[0m\r\n)";
    s += R"(\r\n\e[1mBold\e[0m \e[2mDim\e[0m \e[3mItalic\e[0m \e[4mUnderline\e[0m \e[7mInverse\e[0m \e[9mStrike\e[0m \e[8mHidden\e[0m(hidden) \e[5mBlink\e[0m\r\n)";
    return decode(s);
}

QByteArray cursorDemo() {
    return decode(
        R"(\e[2J\e[H\e[1mCursor movement, erase, insert/delete, scrolling\e[0m)"
        R"(\e[3;1HLine three: 0123456789)"
        R"(\e[4;1HLine four : abcdefghij)"
        R"(\e[5;1HLine five : ABCDEFGHIJ)"
        R"(\e[3;13H\e[2P\e[3;25H<- DCH deleted 2 chars at column 13)"
        R"(\e[4;13H\e[3@XXX\e[4;28H<- ICH inserted 3 blanks, typed XXX)"
        R"(\e[5;16H\e[K\e[5;28H<- EL erased from column 16 to end)"
        R"(\e[7;1H\e[44m\e[K  Blue bar (background-color erase)\e[0m)"
        R"(\e[9;1HScroll region demo (rows 10-13):)"
        R"(\e[10;13r\e[10;1Hregion A\r\nregion B\r\nregion C\r\nregion D\r\nregion E (scrolled)\r\nregion F (scrolled))"
        R"(\e[r\e[15;1HCursor styles: \e[1 q block \e[3 q underline \e[5 q bar \e[1 q)"
        R"(\e[17;1H\e[1;3;4;31mSaved/restored: \e7\e[20;5Hhere\e8back\e[0m\r\n)");
}

QByteArray unicode() {
    return decode(
        "\\e[2J\\e[H\\e[1mUnicode\\e[0m\\r\\n\\r\\n"
        "English : The quick brown fox jumps over the lazy dog\\r\\n"
        "Accents : caf\xC3\xA9 na\xC3\xAF" "ve \xC3\x9C" "ber \xC3\xB1" "o\xC3\xB1" "o\\r\\n"
        "Arabic  : \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xD8\xA8\xD8\xA7\xD9\x84\xD8\xB9\xD8\xA7\xD9\x84\xD9\x85\\r\\n"
        "Chinese : \xE4\xB8\xAD\xE6\x96\x87\xE6\xB5\x8B\xE8\xAF\x95 | \xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C\\r\\n"
        "Japanese: \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xE3\x81\x93\xE3\x82\x93\xE3\x81\xAB\xE3\x81\xA1\xE3\x81\xAF \xE3\x82\xAB\xE3\x82\xBF\xE3\x82\xAB\xE3\x83\x8A\\r\\n"
        "Korean  : \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4 \xEC\x95\x88\xEB\x85\x95\xED\x95\x98\xEC\x84\xB8\xEC\x9A\x94\\r\\n"
        "Combine : e\xCC\x81 a\xCC\x88 n\xCC\x83 o\xCC\x82 (decomposed accents)\\r\\n"
        "Emoji   : \xF0\x9F\x98\x80 \xF0\x9F\x9A\x80 \xF0\x9F\x8E\x89\\r\\n"
        "Boxes   : \\e(0lqqqqqqqqk\\r\\n          x        x\\r\\n          mqqqqqqqqj\\e(B\\r\\n"
        "Blocks  : \xE2\x96\x88\xE2\x96\x93\xE2\x96\x92\xE2\x96\x91 \xE2\x94\x8C\xE2\x94\x80\xE2\x94\x90\\r\\n"
        "Aligned : |\xE4\xB8\xAD|a|\xE4\xB8\xAD|b|  <- wide characters occupy two cells\\r\\n");
}

QByteArray altScreenEnter() {
    return decode(
        R"(\e[?1049h\e[2J\e[H\e[7m ALTERNATE SCREEN \e[0m  (like vim/less/top). Use the Demo menu to leave it.)"
        R"(\e[3;1HThe normal screen and its scrollback are preserved underneath.)"
        R"(\e[5;5H\e(0lqqqqqqqqqqqqqqqqqqqk\e[6;5Hx\e(B app output here  \e(0x\e[7;5Hmqqqqqqqqqqqqqqqqqqqj\e(B)");
}

QByteArray altScreenExit() { return decode(R"(\e[?1049l)"); }

QByteArray reset() { return decode(R"(\ec)"); }

}  // namespace

QStringList names() {
    return {"hello", "colors", "cursor", "unicode", "alt-enter", "alt-exit", "reset"};
}

QString title(const QString& name) {
    if (name == "hello") return QStringLiteral("Hello World");
    if (name == "colors") return QStringLiteral("Colors: ANSI / 256 / TrueColor / attributes");
    if (name == "cursor") return QStringLiteral("Cursor, erase, insert/delete, scroll region");
    if (name == "unicode") return QStringLiteral("Unicode: Arabic, CJK, combining, emoji");
    if (name == "alt-enter") return QStringLiteral("Alternate screen: enter");
    if (name == "alt-exit") return QStringLiteral("Alternate screen: exit");
    if (name == "reset") return QStringLiteral("Reset terminal (RIS)");
    return name;
}

QByteArray script(const QString& name) {
    if (name == "hello") return hello();
    if (name == "colors") return colors();
    if (name == "cursor") return cursorDemo();
    if (name == "unicode") return unicode();
    if (name == "alt-enter") return altScreenEnter();
    if (name == "alt-exit") return altScreenExit();
    if (name == "reset") return reset();
    return {};
}

QByteArray numberedLines(int first, int count) {
    QByteArray out;
    out.reserve(count * 80);
    for (int i = 0; i < count; ++i) {
        out += "line " + QByteArray::number(first + i) + ": the quick brown fox jumps over the lazy dog 0123456789\r\n";
    }
    return out;
}

QByteArray fullScreenFrame(int cols, int rows, int frame) {
    QByteArray out;
    out.reserve(rows * (cols + 24));
    out += "\x1b[H";
    for (int r = 0; r < rows; ++r) {
        out += "\x1b[" + QByteArray::number(r + 1) + ";1H\x1b[38;5;" + QByteArray::number((frame + r) % 216 + 16) + "m";
        QByteArray line;
        for (int c = 0; c < cols; ++c) {
            line.append(static_cast<char>('!' + (frame + r + c) % 90));
        }
        out += line;
    }
    out += "\x1b[0m";
    return out;
}

}  // namespace st::ui::demos

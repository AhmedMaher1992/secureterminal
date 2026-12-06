#include <QKeyEvent>
#include <QtTest>

#include "ui/terminal/KeyMapper.h"

using namespace st::ui;
using namespace st::term;

namespace {

std::string keyPress(int key, Qt::KeyboardModifiers mods = Qt::NoModifier, const QString& text = {},
                     const InputModes& modes = {}) {
    QKeyEvent e(QEvent::KeyPress, key, mods, text);
    return encodeQtKey(e, modes);
}

QString hex(const std::string& s) {
    return QString::fromLatin1(QByteArray::fromStdString(s).toHex(' '));
}

#define COMPARE_KEY(actual, expected) QCOMPARE(hex(actual), QString::fromLatin1(QByteArray(expected).toHex(' ')))

}  // namespace

class TestKeyMapper : public QObject {
    Q_OBJECT
private slots:
    void printableText() {
        COMPARE_KEY(keyPress(Qt::Key_A, Qt::NoModifier, "a"), "a");
        COMPARE_KEY(keyPress(Qt::Key_A, Qt::ShiftModifier, "A"), "A");
        COMPARE_KEY(keyPress(Qt::Key_unknown, Qt::NoModifier, QString::fromUtf8("中")), "\xE4\xB8\xAD");
        COMPARE_KEY(keyPress(Qt::Key_unknown, Qt::NoModifier, QString::fromUtf8("é")), "\xC3\xA9");
        COMPARE_KEY(keyPress(Qt::Key_Space, Qt::NoModifier, " "), " ");
    }

    void controlChords() {
        COMPARE_KEY(keyPress(Qt::Key_C, Qt::ControlModifier, QString(QChar(3))), "\x03");
        COMPARE_KEY(keyPress(Qt::Key_A, Qt::ControlModifier, QString(QChar(1))), "\x01");
        COMPARE_KEY(keyPress(Qt::Key_Z, Qt::ControlModifier), "\x1a");
        COMPARE_KEY(keyPress(Qt::Key_BracketLeft, Qt::ControlModifier), "\x1b");
        COMPARE_KEY(keyPress(Qt::Key_Backslash, Qt::ControlModifier), "\x1c");
        COMPARE_KEY(keyPress(Qt::Key_D, Qt::ControlModifier | Qt::ShiftModifier), "\x04");
    }

    void altChords() {
        COMPARE_KEY(keyPress(Qt::Key_X, Qt::AltModifier, "x"), "\x1bx");
        COMPARE_KEY(keyPress(Qt::Key_B, Qt::AltModifier | Qt::ShiftModifier, "B"), "\x1b" "B");
        COMPARE_KEY(keyPress(Qt::Key_F, Qt::AltModifier | Qt::ControlModifier), "\x1b\x06");  // no text: a real chord
    }

    void altGrProducesTextNotControlCodes() {
        // AltGr arrives as Ctrl+Alt with the composed character.
        COMPARE_KEY(keyPress(Qt::Key_Q, Qt::ControlModifier | Qt::AltModifier, "@"), "@");
        COMPARE_KEY(keyPress(Qt::Key_E, Qt::ControlModifier | Qt::AltModifier, QString::fromUtf8("€")), "\xE2\x82\xAC");
    }

    void editingKeys() {
        COMPARE_KEY(keyPress(Qt::Key_Return), "\r");
        COMPARE_KEY(keyPress(Qt::Key_Enter, Qt::KeypadModifier), "\r");
        COMPARE_KEY(keyPress(Qt::Key_Backspace), "\x7f");
        COMPARE_KEY(keyPress(Qt::Key_Tab), "\t");
        COMPARE_KEY(keyPress(Qt::Key_Backtab, Qt::ShiftModifier), "\x1b[Z");
        COMPARE_KEY(keyPress(Qt::Key_Escape), "\x1b");
        COMPARE_KEY(keyPress(Qt::Key_Delete), "\x1b[3~");
    }

    void arrowsFollowApplicationCursorMode() {
        InputModes app;
        app.appCursorKeys = true;
        COMPARE_KEY(keyPress(Qt::Key_Up), "\x1b[A");
        COMPARE_KEY(keyPress(Qt::Key_Up, Qt::NoModifier, {}, app), "\x1bOA");
        COMPARE_KEY(keyPress(Qt::Key_Left, Qt::ControlModifier), "\x1b[1;5D");
        COMPARE_KEY(keyPress(Qt::Key_Home), "\x1b[H");
        COMPARE_KEY(keyPress(Qt::Key_PageUp), "\x1b[5~");
    }

    void functionKeys() {
        COMPARE_KEY(keyPress(Qt::Key_F1), "\x1bOP");
        COMPARE_KEY(keyPress(Qt::Key_F5), "\x1b[15~");
        COMPARE_KEY(keyPress(Qt::Key_F12), "\x1b[24~");
        COMPARE_KEY(keyPress(Qt::Key_F5, Qt::ShiftModifier), "\x1b[15;2~");
    }

    void keypadFollowsApplicationKeypadMode() {
        InputModes app;
        app.appKeypad = true;
        COMPARE_KEY(keyPress(Qt::Key_5, Qt::KeypadModifier, "5"), "5");
        COMPARE_KEY(keyPress(Qt::Key_5, Qt::KeypadModifier, "5", app), "\x1bOu");
        COMPARE_KEY(keyPress(Qt::Key_Enter, Qt::KeypadModifier, {}, app), "\x1bOM");
    }

    void modifierOnlyKeysProduceNothing() {
        QVERIFY(keyPress(Qt::Key_Shift, Qt::ShiftModifier).empty());
        QVERIFY(keyPress(Qt::Key_Control, Qt::ControlModifier).empty());
        QVERIFY(keyPress(Qt::Key_Alt, Qt::AltModifier).empty());
    }
};

QTEST_APPLESS_MAIN(TestKeyMapper)
#include "test_keymapper.moc"

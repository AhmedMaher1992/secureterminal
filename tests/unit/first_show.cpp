// Phase 12 (test harness only): CTest starts every test through `cmake -P run_test.cmake`, whose execute_process
// gives the child a STARTUPINFO with a hidden show state. Qt's Windows platform applies that state to the first window
// a process shows, so on the windows platform (-DST_UI_TEST_QPA=windows) the first top-level window of each test stayed
// hidden and qWaitForWindowExposed() timed out after 5 s, while every later window was exposed in about 25 ms (measured
// with a probe started the same way). This
// startup function, linked into every test executable, spends it on a 1x1 Qt window right after QApplication is
// constructed. Nothing happens on other platforms.
#include <QCoreApplication>
#include <QGuiApplication>
#include <QWindow>

namespace {

void consumeFirstShow() {
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()) == nullptr) return;
    if (QGuiApplication::platformName() != QLatin1String("windows")) return;
    QWindow dummy;  // an ordinary window: a tool or popup window, or a Win32 window, does not consume the state
    dummy.setGeometry(-32000, -32000, 1, 1);
    dummy.show();
    dummy.hide();
}

}  // namespace

Q_COREAPP_STARTUP_FUNCTION(consumeFirstShow)

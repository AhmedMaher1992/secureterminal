#include <windows.h>

#include <QtTest>

#include "platform/windows/WinHandle.h"

using st::platform::win::WinHandle;

namespace {

HANDLE newEvent() { return ::CreateEventW(nullptr, TRUE, FALSE, nullptr); }

bool isOpen(HANDLE h) {
    DWORD flags = 0;
    return ::GetHandleInformation(h, &flags) != FALSE;
}

DWORD handleCount() {
    DWORD n = 0;
    ::GetProcessHandleCount(::GetCurrentProcess(), &n);
    return n;
}

}  // namespace

class TestWinHandle : public QObject {
    Q_OBJECT
private slots:
    void defaultConstructedIsInvalid() {
        WinHandle h;
        QVERIFY(!h.valid());
        QVERIFY(!h);
        QCOMPARE(h.get(), static_cast<HANDLE>(nullptr));
    }

    void bothInvalidSentinelsAreTreatedAsEmpty() {
        {
            WinHandle a(nullptr);
            WinHandle b(INVALID_HANDLE_VALUE);
            QVERIFY(!a.valid());
            QVERIFY(!b.valid());
        }  // destruction must not call CloseHandle on a sentinel (would raise a debugger exception)
        WinHandle c;
        c.reset(INVALID_HANDLE_VALUE);
        QVERIFY(!c.valid());
    }

    void destructorClosesTheHandle() {
        HANDLE raw = newEvent();
        QVERIFY(raw != nullptr);
        {
            WinHandle h(raw);
            QVERIFY(h.valid());
            QVERIFY(isOpen(raw));
        }
        QVERIFY(!isOpen(raw));
    }

    void moveConstructionTransfersOwnership() {
        HANDLE raw = newEvent();
        WinHandle a(raw);
        WinHandle b(std::move(a));
        QVERIFY(!a.valid());
        QCOMPARE(b.get(), raw);
        QVERIFY(isOpen(raw));
    }

    void moveAssignmentClosesThePreviousHandle() {
        HANDLE first = newEvent();
        HANDLE second = newEvent();
        WinHandle a(first);
        WinHandle b(second);
        a = std::move(b);
        QVERIFY(!isOpen(first));  // a's old handle was closed
        QCOMPARE(a.get(), second);
        QVERIFY(!b.valid());
        QVERIFY(isOpen(second));
    }

    void selfMoveAssignmentIsHarmless() {
        HANDLE raw = newEvent();
        WinHandle a(raw);
        WinHandle& alias = a;
        a = std::move(alias);
        QVERIFY(a.valid());
        QVERIFY(isOpen(raw));
    }

    void resetReplacesAndCloses() {
        HANDLE first = newEvent();
        HANDLE second = newEvent();
        WinHandle h(first);
        h.reset(second);
        QVERIFY(!isOpen(first));
        QCOMPARE(h.get(), second);
        h.reset();
        QVERIFY(!isOpen(second));
        QVERIFY(!h.valid());
    }

    void resettingToTheSameHandleDoesNotCloseIt() {
        HANDLE raw = newEvent();
        WinHandle h(raw);
        h.reset(raw);
        QVERIFY(h.valid());
        QVERIFY(isOpen(raw));
    }

    void releaseGivesUpOwnershipWithoutClosing() {
        HANDLE raw = newEvent();
        HANDLE released = nullptr;
        {
            WinHandle h(raw);
            released = h.release();
            QVERIFY(!h.valid());
        }
        QCOMPARE(released, raw);
        QVERIFY(isOpen(raw));
        ::CloseHandle(raw);
        QVERIFY(!isOpen(raw));
    }

    void noLeaksAcrossManyHandles() {
        const DWORD before = handleCount();
        for (int i = 0; i < 2000; ++i) {
            WinHandle h(newEvent());
            WinHandle moved(std::move(h));
            moved.reset(newEvent());
        }
        QCOMPARE(handleCount(), before);
    }
};

QTEST_APPLESS_MAIN(TestWinHandle)
#include "test_winhandle.moc"

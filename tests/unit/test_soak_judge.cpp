// Phase 15 part 1.4: the soak's judgement. A pane inside its planned reconnect gap is not "down", a pane that stays away
// longer is; the default judging window starts after the histories are full.
#include <QtTest>

#include "soak/Judge.h"

class SoakJudgeTest : public QObject {
    Q_OBJECT
private slots:
    void defaultWindowStartsAfterTheHistoriesAreFull() {
        // The Phase 13/14 setup: 100,000 lines at 50 a second were full at minute 35 and 36 (measured).
        QCOMPARE(soak::historyFullMinute(100000, 50), 37);
        const auto ninety = soak::defaultWindow(90, 100000, 50);
        QCOMPARE(ninety.from, 40);
        QVERIFY(ninety.historiesFull);
        // 60 minutes are just enough (minutes 40 to 60), 59 are not.
        QCOMPARE(soak::defaultWindow(60, 100000, 50).from, 40);
        QVERIFY(!soak::defaultWindow(59, 100000, 50).historiesFull);
        QCOMPARE(soak::defaultWindow(59, 100000, 50).from, 10);
        // One line a second never fills 100,000 lines in an hour; a small history is full before minute 10.
        QVERIFY(!soak::defaultWindow(60, 100000, 1).historiesFull);
        QCOMPARE(soak::defaultWindow(60, 1000, 50).from, 10);
        QVERIFY(soak::defaultWindow(60, 1000, 50).historiesFull);
    }

    void aPaneInItsPlannedGapIsNotDown() {
        soak::PlannedGaps gaps;
        QVERIFY(!gaps.inGap(7, false, 0));  // never planned: down is down
        gaps.begin(7, 1000);
        QVERIFY(!gaps.inGap(7, true, 1100));  // the old session is still running: nothing to excuse
        QVERIFY(gaps.inGap(7, false, 1500));
        QVERIFY(gaps.inGap(7, false, 4900));
        QVERIFY(gaps.inGap(7, false, 8000));  // connecting
        QVERIFY(!gaps.inGap(7, true, 9000));  // back: the gap is over ...
        QVERIFY(!gaps.inGap(7, false, 9500));  // ... and ending again is not planned
    }

    void aReconnectThatNeverCameIsDown() {
        soak::PlannedGaps gaps;
        gaps.begin(3, 0);
        QVERIFY(gaps.inGap(3, false, soak::PlannedGaps::kPauseMs + soak::PlannedGaps::kConnectMs));
        QVERIFY(!gaps.inGap(3, false, soak::PlannedGaps::kPauseMs + soak::PlannedGaps::kConnectMs + 1));
    }
};

QTEST_APPLESS_MAIN(SoakJudgeTest)
#include "test_soak_judge.moc"

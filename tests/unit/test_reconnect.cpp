// Phase 9 part 2: the reconnect policy (pure), the scheduler state machine and the countdown bar.
#include <QPushButton>
#include <QSignalSpy>
#include <QtTest>
#include <set>

#include "ssh/Reconnect.h"
#include "ui/ReconnectScheduler.h"

using namespace std::chrono_literals;
using st::ssh::ConnectionEnd;
using st::ssh::EndCause;
using st::ssh::ReconnectBackoff;
using st::ssh::ReconnectMode;
using st::ssh::ReconnectSettings;
using st::ssh::SshErrorKind;
using st::ui::ReconnectBar;
using st::ui::ReconnectScheduler;
using Phase = st::ui::ReconnectScheduler::Phase;

namespace {
ReconnectSettings fast(ReconnectMode mode, int attempts = 4) {
    ReconnectSettings s;
    s.mode = mode;
    s.maxAttempts = attempts;
    s.initialDelay = 40ms;
    s.maxDelay = 200ms;
    s.jitter = 0.0;
    return s;
}
ConnectionEnd lost() { return {EndCause::Failure, SshErrorKind::ConnectionLost}; }
}  // namespace

class TestReconnect : public QObject {
    Q_OBJECT
private slots:
    // ------------------------------------------------------------------------------------------- policy
    void retryableFailuresAreNetworkAndServerSide() {
        for (auto k : {SshErrorKind::DnsFailure, SshErrorKind::ConnectionRefused, SshErrorKind::NetworkUnreachable,
                       SshErrorKind::ConnectTimeout, SshErrorKind::HandshakeTimeout, SshErrorKind::ConnectionReset,
                       SshErrorKind::ConnectionLost, SshErrorKind::ServerDisconnected, SshErrorKind::HandshakeFailed}) {
            QVERIFY2(st::ssh::isRetryable(k), st::ssh::toString(k));
        }
    }

    void neverRetryAuthenticationHostKeysOrCancel() {
        for (auto k : {SshErrorKind::AuthenticationFailed, SshErrorKind::NoAuthMethods, SshErrorKind::AuthCancelled,
                       SshErrorKind::AuthTimeout, SshErrorKind::HostKeyChanged, SshErrorKind::HostKeyRevoked,
                       SshErrorKind::HostKeyRejected, SshErrorKind::Cancelled, SshErrorKind::KeyFileError,
                       SshErrorKind::InvalidConfiguration, SshErrorKind::Internal}) {
            QVERIFY2(!st::ssh::isRetryable(k), st::ssh::toString(k));
            QVERIFY(st::ssh::whyNotRetried({EndCause::Failure, k}).has_value());
        }
        QCOMPARE(QString::fromStdString(*st::ssh::whyNotRetried({EndCause::Failure, SshErrorKind::HostKeyChanged})),
                 QString("the server's host key changed"));
        QCOMPARE(QString::fromStdString(*st::ssh::whyNotRetried({EndCause::Failure, SshErrorKind::AuthenticationFailed})),
                 QString("authentication failed"));
    }

    void normalEndsAreNeverRetriedButUnexpectedEndsAre() {
        QVERIFY(st::ssh::whyNotRetried({EndCause::RemoteExit, SshErrorKind::None}).has_value());
        QVERIFY(st::ssh::whyNotRetried({EndCause::LocalRequest, SshErrorKind::None}).has_value());
        QVERIFY(!st::ssh::whyNotRetried({EndCause::UnexpectedEnd, SshErrorKind::None}).has_value());
    }

    void modeNamesRoundTrip() {
        for (auto m : {ReconnectMode::Off, ReconnectMode::Ask, ReconnectMode::Automatic}) {
            QCOMPARE(st::ssh::reconnectModeFromString(st::ssh::toString(m)), std::optional<ReconnectMode>(m));
        }
        QVERIFY(!st::ssh::reconnectModeFromString("always").has_value());
    }

    // ------------------------------------------------------------------------------------------ backoff
    void backoffGrowsExponentiallyUpToTheCap() {
        ReconnectSettings s;
        s.initialDelay = 1000ms;
        s.maxDelay = 60000ms;
        s.factor = 2.0;
        s.jitter = 0.0;
        s.maxAttempts = 9;
        ReconnectBackoff b(s, 1);
        const std::vector<long long> expected = {1000, 2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000};
        for (long long e : expected) {
            const auto d = b.next();
            QVERIFY(d.has_value());
            QCOMPARE(d->count(), e);
        }
        QVERIFY(!b.next().has_value());  // the cap
        QCOMPARE(b.attempts(), 9);
        b.reset();
        QCOMPARE(b.next()->count(), 1000ll);
    }

    void jitterStaysInItsBandAndSpreadsDifferentSeeds() {
        ReconnectSettings s;
        s.initialDelay = 1000ms;
        s.jitter = 0.25;
        s.maxAttempts = 1;
        std::set<long long> firstDelays;
        for (std::uint64_t seed = 1; seed <= 50; ++seed) {
            ReconnectBackoff b(s, seed);
            const long long d = b.next()->count();
            QVERIFY2(d >= 750 && d <= 1250, qPrintable(QString::number(d)));
            firstDelays.insert(d);
        }
        QVERIFY2(firstDelays.size() > 30, "10 sessions lost at once must not reconnect in lockstep");
        ReconnectBackoff a(s, 7), b(s, 7);
        QCOMPARE(a.next()->count(), b.next()->count());  // deterministic per seed
    }

    void settingsAreClampedToSaneValues() {
        ReconnectSettings s;
        s.maxAttempts = 0;
        s.jitter = 5.0;
        s.factor = 0.5;
        ReconnectBackoff b(s, 1);
        QCOMPARE(b.settings().maxAttempts, 1);
        QVERIFY(b.settings().jitter <= 0.9);
        QVERIFY(b.settings().factor >= 1.0);
    }

    // ---------------------------------------------------------------------------------------- scheduler
    void automaticModeCountsDownThenRequestsAnAttempt() {
        ReconnectScheduler s(fast(ReconnectMode::Automatic), nullptr, 1);
        QSignalSpy attempts(&s, &ReconnectScheduler::attemptRequested);
        s.connectionEnded(lost(), "Connection lost");
        QCOMPARE(s.phase(), Phase::Waiting);
        QCOMPARE(s.attempt(), 1);
        QVERIFY(s.statusText().contains("Reconnecting in"));
        QVERIFY(s.statusText().contains("attempt 1 of 4"));
        QTRY_COMPARE_WITH_TIMEOUT(attempts.count(), 1, 2000);
        QCOMPARE(s.phase(), Phase::Connecting);
        s.connectionEnded({EndCause::Failure, SshErrorKind::ConnectionRefused}, "refused");  // the attempt failed
        QCOMPARE(s.phase(), Phase::Waiting);
        QCOMPARE(s.attempt(), 2);
        QCOMPARE(s.scheduledDelayMs(), 80);  // 40 ms * 2, no jitter
        QTRY_COMPARE_WITH_TIMEOUT(attempts.count(), 2, 2000);
        s.connected();
        QCOMPARE(s.phase(), Phase::Idle);
        QCOMPARE(s.attempt(), 0);  // a working connection starts the count again
        QVERIFY(!s.wantsAttention());
    }

    void givesUpAfterTheCap() {
        ReconnectScheduler s(fast(ReconnectMode::Automatic, 2), nullptr, 1);
        QSignalSpy attempts(&s, &ReconnectScheduler::attemptRequested);
        for (int i = 0; i < 2; ++i) {
            s.connectionEnded(lost(), "lost");
            QTRY_COMPARE_WITH_TIMEOUT(attempts.count(), i + 1, 2000);
        }
        s.connectionEnded(lost(), "lost");
        QCOMPARE(s.phase(), Phase::Stopped);
        QVERIFY(s.statusText().contains("Gave up after 2 attempts"));
        QTest::qWait(300);
        QCOMPARE(attempts.count(), 2);
    }

    void authenticationFailureAndChangedHostKeyStopImmediately() {
        for (auto kind : {SshErrorKind::AuthenticationFailed, SshErrorKind::HostKeyChanged, SshErrorKind::AuthCancelled}) {
            ReconnectScheduler s(fast(ReconnectMode::Automatic), nullptr, 1);
            QSignalSpy attempts(&s, &ReconnectScheduler::attemptRequested);
            s.connectionEnded(lost(), "lost");
            QTRY_COMPARE_WITH_TIMEOUT(attempts.count(), 1, 2000);
            s.connectionEnded({EndCause::Failure, kind}, "x");
            QCOMPARE(s.phase(), Phase::Stopped);
            QVERIFY(s.statusText().contains("Not reconnecting"));
            QTest::qWait(200);
            QCOMPARE(attempts.count(), 1);
        }
    }

    void remoteExitAndLocalCloseAreQuiet() {
        ReconnectScheduler s(fast(ReconnectMode::Automatic), nullptr, 1);
        s.connectionEnded({EndCause::RemoteExit, SshErrorKind::None}, {});
        QCOMPARE(s.phase(), Phase::Idle);
        s.connectionEnded({EndCause::LocalRequest, SshErrorKind::None}, {});
        QCOMPARE(s.phase(), Phase::Idle);
    }

    void cancelStopsTheCountdownAndSurvivesTheAbortedAttempt() {
        ReconnectScheduler s(fast(ReconnectMode::Automatic), nullptr, 1);
        QSignalSpy attempts(&s, &ReconnectScheduler::attemptRequested);
        QSignalSpy cancelled(&s, &ReconnectScheduler::cancelled);
        s.connectionEnded(lost(), "lost");
        s.cancel();
        QCOMPARE(s.phase(), Phase::Stopped);
        QCOMPARE(cancelled.count(), 1);
        QTest::qWait(200);
        QCOMPARE(attempts.count(), 0);
        s.connectionEnded({EndCause::LocalRequest, SshErrorKind::None}, {});  // the owner aborted a running attempt
        QCOMPARE(s.phase(), Phase::Stopped);
        QVERIFY(s.statusText().contains("cancelled"));
    }

    void askModeWaitsForTheUser() {
        ReconnectScheduler s(fast(ReconnectMode::Ask), nullptr, 1);
        QSignalSpy attempts(&s, &ReconnectScheduler::attemptRequested);
        s.connectionEnded(lost(), "lost");
        QCOMPARE(s.phase(), Phase::Asking);
        QTest::qWait(200);
        QCOMPARE(attempts.count(), 0);
        s.reconnectNow();
        QCOMPARE(attempts.count(), 1);
        QCOMPARE(s.phase(), Phase::Connecting);
    }

    void offModeDoesNothing() {
        ReconnectScheduler s(fast(ReconnectMode::Off), nullptr, 1);
        QSignalSpy attempts(&s, &ReconnectScheduler::attemptRequested);
        s.connectionEnded(lost(), "lost");
        QCOMPARE(s.phase(), Phase::Idle);
        QTest::qWait(100);
        QCOMPARE(attempts.count(), 0);
    }

    void reconnectNowSkipsTheRemainingCountdown() {
        auto settings = fast(ReconnectMode::Automatic);
        settings.initialDelay = 10s;
        settings.maxDelay = 10s;
        ReconnectScheduler s(settings, nullptr, 1);
        QSignalSpy attempts(&s, &ReconnectScheduler::attemptRequested);
        s.connectionEnded(lost(), "lost");
        QVERIFY(s.remainingMs() > 9000);
        s.reconnectNow();
        QCOMPARE(attempts.count(), 1);
        QCOMPARE(s.attempt(), 1);  // the countdown's attempt, not an extra one
    }

    // ---------------------------------------------------------------------------------------------- bar
    void barShowsCountdownAndDrivesTheScheduler() {
        auto settings = fast(ReconnectMode::Automatic);
        settings.initialDelay = 5s;
        settings.maxDelay = 5s;
        ReconnectScheduler s(settings, nullptr, 1);
        ReconnectBar bar;
        bar.show();
        bar.setScheduler(&s);  // idle: hidden
        QVERIFY(!bar.isVisible());
        s.connectionEnded(lost(), "network unreachable");
        QVERIFY(bar.isVisible());
        QVERIFY2(bar.text().contains("network unreachable") && bar.text().contains("Reconnecting in 5 s"), qPrintable(bar.text()));
        QTRY_VERIFY_WITH_TIMEOUT(bar.text().contains("Reconnecting in 4 s"), 2500);  // the countdown ticks
        QSignalSpy attempts(&s, &ReconnectScheduler::attemptRequested);
        bar.reconnectButton()->click();
        QCOMPARE(attempts.count(), 1);
        QVERIFY(bar.text().contains("Reconnecting (attempt 1 of 4)"));
        QVERIFY(!bar.reconnectButton()->isVisible());
        bar.cancelButton()->click();
        QCOMPARE(s.phase(), Phase::Stopped);
        QVERIFY(bar.isVisible());
        QVERIFY(!bar.cancelButton()->isVisible());
        s.connected();
        QVERIFY(!bar.isVisible());
    }
};

QTEST_MAIN(TestReconnect)
#include "test_reconnect.moc"

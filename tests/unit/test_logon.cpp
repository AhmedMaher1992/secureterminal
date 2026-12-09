// Phase 9 part 4: logon actions (LogonRunner) without a server: escape stripping, literal and regex steps across
// split output, immediate steps, the saved secret, the first timeout stopping the script, cancel, and validation.
#include <QSignalSpy>
#include <QtTest>

#include "sessions/Pattern.h"
#include "sessions/Validation.h"
#include "ui/LogonRunner.h"

using st::sessions::LogonAction;
using st::sessions::LogonSendKind;
using st::ui::LogonRunner;
using namespace std::chrono_literals;

namespace {
LogonAction step(std::string expect, std::string send, bool regex = false, int timeoutMs = 2000) {
    LogonAction a;
    a.expect = std::move(expect);
    a.sendText = std::move(send);
    a.regex = regex;
    a.timeoutMs = timeoutMs;
    return a;
}
LogonAction secretStep(std::string expect) {
    LogonAction a;
    a.expect = std::move(expect);
    a.sendKind = LogonSendKind::SavedSecret;
    return a;
}
QByteArray all(const QSignalSpy& spy) {
    QByteArray out;
    for (const auto& args : spy) out += args.at(0).toByteArray();
    return out;
}
}  // namespace

class TestLogon : public QObject {
    Q_OBJECT
private slots:
    void escapeSequencesAndCarriageReturnsAreRemoved() {
        int state = 0;
        const QString t = LogonRunner::plainText("\x1b[1;31mPass\x1b[0mword:\r\n\x1b]0;title\x07ok\x1b]2;x\x1b\\!", state);
        QCOMPARE(t, QString("Password:\nok!"));
        // A sequence split across reads is still removed.
        int s2 = 0;
        QString a = LogonRunner::plainText("abc\x1b[3", s2);
        a += LogonRunner::plainText("1mdef", s2);
        QCOMPARE(a, QString("abcdef"));
    }

    void stepsRunInOrderAcrossSplitOutput() {
        LogonRunner r({step("login: ", "admin"), step("Pass", "s3cret-not-real", false), step(R"(\$\s*$)", "uptime", true)}, {});
        QSignalSpy sent(&r, &LogonRunner::sendRequested);
        QSignalSpy done(&r, &LogonRunner::finished);
        r.start();
        r.feed("Welcome\r\nlog");
        QCOMPARE(sent.count(), 0);
        r.feed("in: ");
        QCOMPARE(sent.count(), 1);
        QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("admin\r"));
        r.feed("\x1b[1mPassword:\x1b[0m ");
        QCOMPARE(sent.count(), 2);
        r.feed("\r\nhost:~ $ ");
        QCOMPARE(sent.count(), 3);
        QCOMPARE(all(sent), QByteArray("admin\rs3cret-not-real\ruptime\r"));
        QCOMPARE(done.count(), 1);
        QCOMPARE(r.state(), LogonRunner::State::Done);
    }

    void aMatchIsConsumedSoTheNextStepNeedsNewOutput() {
        LogonRunner r({step("> ", "one"), step("> ", "two")}, {});
        QSignalSpy sent(&r, &LogonRunner::sendRequested);
        r.start();
        r.feed("> ");
        QCOMPARE(sent.count(), 1);  // the same prompt must not satisfy step 2
        r.feed("> ");
        QCOMPARE(sent.count(), 2);
    }

    void emptyExpectSendsImmediatelyAndEnterIsOptional() {
        LogonAction a = step("", "stty -echo");
        a.appendEnter = false;
        LogonRunner r({a}, {});
        QSignalSpy sent(&r, &LogonRunner::sendRequested);
        r.start();
        QCOMPARE(sent.count(), 1);
        QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("stty -echo"));
    }

    void savedSecretIsFetchedOnlyWhenTheStepRuns() {
        int fetched = 0;
        LogonRunner r({step("user:", "bob"), secretStep("password:")}, [&]() -> std::optional<st::security::SecureString> {
            ++fetched;
            return st::security::SecureString("pw-ZX-41");
        });
        // The bytes are valid during the signal only (the runner wipes its copy of a secret afterwards): copy them.
        QByteArrayList sent;
        connect(&r, &LogonRunner::sendRequested, &r, [&](const QByteArray& b) { sent << QByteArray(b.constData(), b.size()); });
        r.start();
        r.feed("user:");
        QCOMPARE(fetched, 0);
        r.feed("password:");
        QCOMPARE(fetched, 1);
        QCOMPARE(sent.at(1), QByteArray("pw-ZX-41\r"));
        QVERIFY(!r.statusText().contains("pw-ZX-41"));
    }

    // Phase 11 review fix 6: the runner's own copy of the secret is wiped once the send returned.
    void theRunnersCopyOfTheSecretIsWiped() {
        LogonRunner r({secretStep("password:"), step("$", "ls")},
                      [] { return std::optional<st::security::SecureString>(st::security::SecureString("pw-ZX-41")); });
        QByteArrayList deep, shallow;
        connect(&r, &LogonRunner::sendRequested, &r, [&](const QByteArray& b) {
            deep << QByteArray(b.constData(), b.size());
            shallow << b;  // shares the runner's buffer
        });
        r.start();
        r.feed("password:");
        r.feed("$");
        QCOMPARE(deep, QByteArrayList({"pw-ZX-41\r", "ls\r"}));
        QCOMPARE(shallow.at(0).size(), qsizetype(9));
        QVERIFY2(shallow.at(0).count('\0') == shallow.at(0).size(), shallow.at(0).toHex().constData());
        QCOMPARE(shallow.at(1), QByteArray("ls\r"));  // ordinary text is left alone
    }

    void missingSecretStopsTheScript() {
        LogonRunner r({secretStep("password:"), step("$", "ls")}, [] { return std::optional<st::security::SecureString>{}; });
        QSignalSpy sent(&r, &LogonRunner::sendRequested);
        r.start();
        r.feed("password:");
        QCOMPARE(r.state(), LogonRunner::State::Failed);
        QCOMPARE(sent.count(), 0);
        QVERIFY(r.statusText().contains("no saved secret"));
    }

    void firstTimeoutStopsWithAVisibleMessage() {
        LogonRunner r({step("login:", "a", false, 300), step("never", "b")}, {});
        QSignalSpy sent(&r, &LogonRunner::sendRequested);
        QSignalSpy done(&r, &LogonRunner::finished);
        r.start();
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 3000);
        QCOMPARE(r.state(), LogonRunner::State::TimedOut);
        QVERIFY2(r.statusText().contains("1 of 2") && r.statusText().contains("login:") && r.statusText().contains("0.3 s"),
                 qPrintable(r.statusText()));
        r.feed("login:");  // too late: nothing is sent after a stop
        QCOMPARE(sent.count(), 0);
    }

    void cancelStopsEverything() {
        LogonRunner r({step("a", "1"), step("b", "2")}, {});
        QSignalSpy sent(&r, &LogonRunner::sendRequested);
        r.start();
        r.feed("a");
        r.cancel();
        r.feed("b");
        QCOMPARE(sent.count(), 1);
        QCOMPARE(r.state(), LogonRunner::State::Cancelled);
    }

    void validationRejectsBadStepsAndSecretText() {
        st::sessions::SavedSession s;
        s.name = "x";
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "h";
        s.ssh.username = "u";
        auto bad = step("(unclosed", "x", true);
        auto slow = step("(a+)+$", "x", true);
        auto secretWithText = secretStep("pw:");
        secretWithText.sendText = "should-not-be-here";
        auto tooFast = step("x", "y", false, 10);
        s.ssh.logonActions = {bad, slow, secretWithText, tooFast};
        const auto issues = st::sessions::validate(s);
        auto has = [&](const char* text) {
            return std::any_of(issues.begin(), issues.end(), [&](const auto& i) { return i.message.find(text) != std::string::npos; });
        };
        QVERIFY(has("invalid regular expression"));
        QVERIFY(has("too slow"));
        QVERIFY(has("cannot also hold text"));
        QVERIFY(has("timeout"));
        QVERIFY(has("no saved secret") || has("has none saved"));
    }
};

QTEST_MAIN(TestLogon)
#include "test_logon.moc"

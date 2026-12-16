// Phase 10 part 6: the macro runner and the recorder, without a connection. The runner sends only what its steps say,
// in order, waits for output (literal or regex, escape sequences removed, a match consumes), times out visibly, reads
// the saved secret only when a credential step runs and only after the unencrypted-connection gate, and stops when a
// file transfer owns the pane. The recorder turns typed input into steps and never keeps input typed at a password or
// verification-code prompt.
#include <QElapsedTimer>
#include <QtTest>

#include "sessions/Pattern.h"
#include "sessions/Validation.h"
#include "terminal/core/Input.h"
#include "ui/MacroRecorder.h"
#include "ui/MacroRunner.h"

using namespace st::ui;
using st::sessions::Macro;
using st::sessions::MacroStep;
using st::sessions::MacroStepKind;

namespace {

MacroStep text(const std::string& t, bool enter = true) {
    MacroStep s;
    s.kind = MacroStepKind::SendText;
    s.text = t;
    s.appendEnter = enter;
    return s;
}
MacroStep key(const std::string& k) {
    MacroStep s;
    s.kind = MacroStepKind::SendKey;
    s.text = k;
    return s;
}
MacroStep wait(const std::string& p, bool regex = false, int ms = 5000) {
    MacroStep s;
    s.kind = MacroStepKind::WaitFor;
    s.text = p;
    s.regex = regex;
    s.timeoutMs = ms;
    return s;
}
MacroStep of(MacroStepKind k, int ms = 10000) {
    MacroStep s;
    s.kind = k;
    s.timeoutMs = ms;
    s.appendEnter = k == MacroStepKind::SendCredential;
    return s;
}

/// What a runner sent: bytes and key events, in order ("<Up>" for a key).
struct Pane {
    QByteArrayList sent;
    QByteArrayList shallow;
    int secretReads = 0;
    int gateQuestions = 0;
    bool gateAnswer = true;
    bool hasSecret = true;
    bool blocked = false;
    MacroRunner::Sink sink(bool cleartext = false) {
        MacroRunner::Sink s;
        // A deep copy of what was sent, and the buffer itself as the runner passed it (shared): a runner wipes its
        // copy of a secret once the send returned, so `shallow` shows whether that happened.
        s.send = [this](const QByteArray& b) {
            sent << QByteArray(b.constData(), b.size());
            shallow << b;
        };
        s.key = [this](const st::term::KeyEvent& e) { sent << QByteArray("<key ") + QByteArray::number(static_cast<int>(e.key)) + ">"; };
        s.secret = [this]() -> std::optional<st::security::SecureString> {
            ++secretReads;
            if (!hasSecret) return std::nullopt;
            return st::security::SecureString("S3cret-Pane-41");
        };
        if (cleartext) {
            s.secretGate = [this] {
                ++gateQuestions;
                return gateAnswer;
            };
        }
        s.blocked = [this] { return blocked; };
        return s;
    }
    [[nodiscard]] QByteArray joined() const { return sent.join(); }
};

Macro macro(std::vector<MacroStep> steps) {
    Macro m;
    m.name = "t";
    m.steps = std::move(steps);
    return m;
}

}  // namespace

class TestMacroRunner : public QObject {
    Q_OBJECT
private slots:
    void stepsRunInOrderAndWaitForOutput() {
        Pane p;
        MacroRunner r(macro({text("ls -l"), wait("$ "), key("Ctrl+C"), key("Up"), of(MacroStepKind::Pause, 80), text("done", false)}), p.sink());
        r.start();
        QCOMPARE(p.sent, QByteArrayList({"ls -l\r"}));  // then it waits
        QVERIFY(r.running());
        QVERIFY(r.statusText().contains("waiting for \"$ \""));
        r.feed("total 0\r\n\x1b[1mprompt\x1b[0m");
        QCOMPARE(p.sent.size(), 1);
        r.feed("$ ");
        QCOMPARE(p.sent.size(), 3);  // Ctrl+C as its control byte, Up as a key event (the terminal encodes it)
        QCOMPARE(p.sent[1], QByteArray("\x03"));
        QCOMPARE(p.sent[2], QByteArray("<key ") + QByteArray::number(static_cast<int>(st::term::Key::Up)) + ">");
        QVERIFY(r.statusText().contains("pausing"));
        QTRY_COMPARE_WITH_TIMEOUT(r.state(), MacroRunner::State::Done, 2000);
        QCOMPARE(p.sent.last(), QByteArray("done"));
    }

    void waitsMatchOnceAndUseRegularExpressions() {
        Pane p;
        MacroRunner r(macro({wait("\\d+ files", true), text("a"), wait("OK"), text("b"), wait("OK"), text("c")}), p.sink());
        r.start();
        r.feed("found 12 fi");
        QVERIFY(p.sent.isEmpty());
        r.feed("les\r\nOK");  // the regex matches across feeds; the first OK is output after the match: it satisfies wait 2
        QCOMPARE(p.joined(), QByteArray("a\rb\r"));
        r.feed("\x1b[32mO\x1b[0mK");  // escape sequences inside the text do not hide it
        QCOMPARE(p.joined(), QByteArray("a\rb\rc\r"));
        QCOMPARE(r.state(), MacroRunner::State::Done);
    }

    // Phase 11 review fix 3: a valid but slow regular expression (accepted by the save-time check at about 700 us per
    // adversarial row) during an output flood stops the macro with a message once matching exceeds its runtime budget,
    // instead of slowing the terminal down.
    void aSlowPatternOverItsBudgetStopsTheMacro() {
        const std::string slow = ".*.*.*=.*[#~]";
        // Accepted by checkPattern in Release (bench_macros prints its time); the Debug build's PCRE2 is slower, so only
        // the time is shown here. The runner does not depend on it: patterns are checked when they are saved.
        qInfo("checkPattern: %.0f us per adversarial row", st::sessions::checkPattern(slow, true, true).worstMicros);
        Pane p;
        MacroRunner r(macro({wait(slow, true, 600000), text("never")}), p.sink());
        r.start();
        QByteArray chunk;
        for (int i = 0; chunk.size() < 64 * 1024; ++i) {
            chunk += "\x1b[32m2026-12-09 12:00:00\x1b[0m INFO worker-" + QByteArray::number(i % 64) + " handled id=" +
                     QByteArray::number(i * 7919) + " status=200 bytes=4512 in 3 ms\r\n";
        }
        QElapsedTimer total;
        total.start();
        for (int i = 0; i < 32 && r.running(); ++i) r.feed(chunk);
        QCOMPARE(r.state(), MacroRunner::State::Failed);
        QVERIFY2(r.statusText().contains("too slow"), qPrintable(r.statusText()));
        QVERIFY2(r.statusText().contains("step 1 of 2"), qPrintable(r.statusText()));
        QVERIFY(p.sent.isEmpty());
        qInfo("stopped after %lld ms of feeding", static_cast<long long>(total.elapsed()));
    }

    // Phase 11: output is searched incrementally. A literal is found across chunk boundaries, also inside a UTF-8
    // character split between two chunks; a regular expression finds a line delivered in pieces; a match at the start
    // of a burst larger than the window is not lost.
    void waitsSeeTextAcrossChunksAndInLargeBursts() {
        {
            Pane p;
            MacroRunner r(macro({wait("gr\xc3\xbc\xc3\x9f READY>"), text("a"), wait("^\\w+@\\w+:~\\$ $", true), text("b")}), p.sink());
            r.start();
            r.feed("noise gr\xc3");
            r.feed("\xbc\xc3\x9f REA");
            QVERIFY(p.sent.isEmpty());
            r.feed("DY> ");
            QCOMPARE(p.joined(), QByteArray("a\r"));
            r.feed("\r\nalice@");
            r.feed("host:~");
            QCOMPARE(p.joined(), QByteArray("a\r"));
            r.feed("$ ");
            QCOMPARE(p.joined(), QByteArray("a\rb\r"));
            QCOMPARE(r.state(), MacroRunner::State::Done);
        }
        {
            Pane p;
            MacroRunner r(macro({wait("FIRST-MARK"), text("one"), wait("SECOND-MARK"), text("two")}), p.sink());
            r.start();
            QByteArray burst = "FIRST-MARK\r\n";
            while (burst.size() < 300 * 1024) burst += "filler line of output that matches nothing at all\r\n";
            burst += "SECOND-MARK\r\n";
            r.feed(burst);
            QCOMPARE(p.joined(), QByteArray("one\rtwo\r"));
        }
    }

    // Phase 11 review fix 4, in depth: the runner itself refuses a credential step that does not directly follow a
    // wait step (a macro that bypassed validation), before reading the secret.
    void aCredentialStepWithoutAWaitBeforeItIsRefused() {
        for (const auto& steps : std::vector<std::vector<MacroStep>>{{of(MacroStepKind::SendCredential)},
                                                                     {text("su -"), of(MacroStepKind::SendCredential)},
                                                                     {wait("Password:"), of(MacroStepKind::Pause, 10), of(MacroStepKind::SendCredential)}}) {
            Pane p;
            MacroRunner r(macro(steps), p.sink());
            r.start();
            r.feed("Password:");
            QTRY_VERIFY_WITH_TIMEOUT(!r.running(), 2000);
            QCOMPARE(r.state(), MacroRunner::State::Failed);
            QVERIFY2(r.statusText().contains("directly follow a wait step"), qPrintable(r.statusText()));
            QCOMPARE(p.secretReads, 0);
            QVERIFY(!p.joined().contains("S3cret"));
        }
    }

    // Phase 11 review fix 6: the runner's own copy of the saved secret (the bytes it hands to the pane) is wiped as soon
    // as the send returned; the pane's transport has copied what it needs by then.
    void theRunnersCopyOfTheSecretIsWiped() {
        Pane p;
        MacroRunner r(macro({wait("Password:"), of(MacroStepKind::SendCredential), text("after")}), p.sink());
        r.start();
        r.feed("Password:");
        QCOMPARE(r.state(), MacroRunner::State::Done);
        QCOMPARE(p.sent, QByteArrayList({"S3cret-Pane-41\r", "after\r"}));
        QCOMPARE(p.shallow.size(), 2);
        QCOMPARE(p.shallow.at(0).size(), qsizetype(15));
        QVERIFY2(p.shallow.at(0).count('\0') == p.shallow.at(0).size(), p.shallow.at(0).toHex().constData());
        QCOMPARE(p.shallow.at(1), QByteArray("after\r"));  // ordinary text is left alone
    }

    void aWaitThatTimesOutStopsVisibly() {
        Pane p;
        MacroRunner r(macro({wait("never", false, 150), text("x")}), p.sink());
        int finished = 0;
        connect(&r, &MacroRunner::finished, this, [&finished] { ++finished; });
        r.start();
        QTRY_COMPARE_WITH_TIMEOUT(r.state(), MacroRunner::State::TimedOut, 2000);
        QVERIFY(r.statusText().contains("did not appear within 0.15 s"));
        QCOMPARE(finished, 1);
        QVERIFY(p.sent.isEmpty());
    }

    void stopAndCancelEndTheMacro() {
        Pane p;
        MacroRunner r(macro({text("a"), of(MacroStepKind::Stop), text("b")}), p.sink());
        r.start();
        QCOMPARE(r.state(), MacroRunner::State::Done);
        QCOMPARE(p.joined(), QByteArray("a\r"));
        QVERIFY(r.statusText().contains("stopped by step 2"));
        Pane q;
        MacroRunner c(macro({wait("x"), text("never")}), q.sink());
        c.start();
        c.cancel();
        QCOMPARE(c.state(), MacroRunner::State::Cancelled);
        c.feed("x");
        QVERIFY(q.sent.isEmpty());
    }

    // The saved secret is read only when its step runs, only after the gate (unencrypted connections), sent with
    // Enter, and never shown in the status text.
    void credentialStepsUseTheSavedSecretAfterTheGate() {
        {
            Pane p;
            p.gateAnswer = false;
            MacroRunner r(macro({text("user"), wait("Password:"), of(MacroStepKind::SendCredential), text("after")}), p.sink(true));
            r.start();
            QCOMPARE(p.secretReads, 0);
            r.feed("Password: ");
            QCOMPARE(p.gateQuestions, 0);  // Phase 16: asked from the event loop, never inside the delivery of output
            QTRY_COMPARE(r.state(), MacroRunner::State::Failed);
            QCOMPARE(p.gateQuestions, 1);
            QCOMPARE(p.secretReads, 0);  // declined: the secret was not even read
            QVERIFY(r.statusText().contains("not sent over the unencrypted connection"));
            QCOMPARE(p.joined(), QByteArray("user\r"));
        }
        {
            Pane p;
            MacroRunner r(macro({wait("Password:"), of(MacroStepKind::SendCredential), wait("Password:"), of(MacroStepKind::SendCredential)}),
                          p.sink(true));
            r.start();
            QCOMPARE(p.secretReads, 0);
            r.feed("Password: ");
            r.feed("Password: ");  // arrives before the answer, and belongs to the next wait
            QTRY_COMPARE(r.state(), MacroRunner::State::Done);
            QCOMPARE(p.gateQuestions, 1);  // asked once per run
            QCOMPARE(p.secretReads, 2);
            QCOMPARE(p.sent, QByteArrayList({"S3cret-Pane-41\r", "S3cret-Pane-41\r"}));
            QVERIFY(!r.statusText().contains("S3cret"));
        }
        {
            Pane p;
            p.hasSecret = false;
            MacroRunner r(macro({wait("Password:"), of(MacroStepKind::SendCredential), text("x")}), p.sink());
            r.start();
            r.feed("Password:");
            QCOMPARE(r.state(), MacroRunner::State::Failed);
            QVERIFY(r.statusText().contains("no saved secret"));
            QVERIFY(p.sent.isEmpty());
        }
    }

    // A file transfer owns the pane: the macro stops instead of sending (the controller also refuses to start one and
    // cancels a running one when a transfer starts).
    void aBlockedPaneStopsTheMacro() {
        Pane p;
        MacroRunner r(macro({text("a"), wait("go"), text("b")}), p.sink());
        r.start();
        p.blocked = true;
        r.feed("go");
        QCOMPARE(r.state(), MacroRunner::State::Failed);
        QVERIFY(r.statusText().contains("file transfer"));
        QCOMPARE(p.joined(), QByteArray("a\r"));
    }

    void everyKeyNameHasAnEncoding() {
        for (const auto& name : st::sessions::macroKeyNames()) {
            QVERIFY2(MacroRunner::controlByte(name).has_value() != MacroRunner::keyEvent(name).has_value(), name.c_str());
        }
        QCOMPARE(*MacroRunner::controlByte("Ctrl+A"), '\x01');
        QCOMPARE(*MacroRunner::controlByte("Ctrl+["), '\x1b');
        QVERIFY(!MacroRunner::controlByte("Ctrl+1"));
    }

    // ---------------------------------------------------------------------------------------------- recorder

    void typedInputBecomesSteps() {
        MacroRecorder rec;
        for (const char* key : {"l", "x", "\x7f", "s", " ", "-", "l", "\r"}) rec.typed(key, false);  // Backspace edits
        rec.typed("\x1b[A", false);   // Up
        rec.typed("\x1bOA", false);   // Up in application cursor mode
        rec.typed("\x1b[15~", false); // F5
        rec.typed("\x03", false);     // Ctrl+C
        rec.typed("\t", false);
        rec.typed("\x1b[1;5A", false);  // Ctrl+Up: no key name, left out
        rec.typed("\x1bx", false);      // Alt+x: left out
        rec.typed("\x1b", false);       // Escape
        rec.typed("\xc3\xa9t\xc3\xa9", false);  // UTF-8 text
        rec.typed("\r", false);
        rec.typed("\r", false);  // Enter on its own
        rec.pasted("echo one\necho two", false);
        const auto steps = rec.steps();
        std::vector<std::pair<MacroStepKind, std::string>> got;
        for (const auto& s : steps) got.emplace_back(s.kind, s.text + (s.appendEnter ? "<enter>" : ""));
        const std::vector<std::pair<MacroStepKind, std::string>> want = {
            {MacroStepKind::SendText, "ls -l<enter>"}, {MacroStepKind::SendKey, "Up"},     {MacroStepKind::SendKey, "Up"},
            {MacroStepKind::SendKey, "F5"},             {MacroStepKind::SendKey, "Ctrl+C"}, {MacroStepKind::SendKey, "Tab"},
            {MacroStepKind::SendKey, "Escape"},         {MacroStepKind::SendText, "\xc3\xa9t\xc3\xa9<enter>"},
            {MacroStepKind::SendKey, "Enter"},          {MacroStepKind::SendText, "echo one<enter>"}, {MacroStepKind::SendText, "echo two"},
        };
        QCOMPARE(got.size(), want.size());
        for (std::size_t i = 0; i < want.size(); ++i) {
            QVERIFY2(got[i] == want[i], (std::to_string(i) + ": " + got[i].second).c_str());
        }
        QCOMPARE(rec.unknownKeys(), 2);
        Macro m = macro(steps);
        QVERIFY(!st::sessions::hasErrors(st::sessions::validate(m)));  // a recording is always a valid macro
    }

    // Input typed while a password or code prompt shows is dropped before it is stored anywhere and only counted.
    void inputAtASecretPromptIsNeverRecorded() {
        MacroRecorder rec;
        rec.typed("ssh-copy-id host\r", false);
        for (const char* key : {"h", "u", "n", "t", "e", "r", "2", "\r"}) rec.typed(key, true);
        rec.typed("ls\r", false);
        rec.pasted("pasted-Secret-9", true);
        rec.typed("exit\r", false);
        const auto steps = rec.steps();
        QCOMPARE(steps.size(), std::size_t(3));
        QCOMPARE(steps[0].text, std::string("ssh-copy-id host"));
        QCOMPARE(steps[1].text, std::string("ls"));
        QCOMPARE(steps[2].text, std::string("exit"));
        for (const auto& s : steps) {
            QVERIFY(s.text.find("hunter") == std::string::npos);
            QVERIFY(s.text.find("Secret") == std::string::npos);
        }
        QCOMPARE(rec.skippedSecretInputs(), 2);  // one answer typed key by key, one paste
    }

    void aRecordingStopsAtTheStepLimit() {
        MacroRecorder rec;
        for (int i = 0; i < 300; ++i) rec.typed("\x03", false);
        QCOMPARE(rec.steps().size(), st::sessions::kMaxMacroSteps);
        QVERIFY(rec.full());
    }
};

QTEST_GUILESS_MAIN(TestMacroRunner)
#include "test_macro_runner.moc"

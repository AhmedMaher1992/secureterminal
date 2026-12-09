// Phase 11: the secret-prompt guard used by broadcast input and the macro recorder (terminal/SecretPrompt). The prompt
// patterns that are recognised and those that are not (docs/productivity/broadcast.md lists the same), and the sticky
// state that keeps a whole answer secret until Enter, Ctrl+C or Ctrl+D.
#include <QtTest>

#include "terminal/SecretPrompt.h"

using st::terminal::endsSecretAnswer;
using st::terminal::looksLikeSecretPrompt;
using st::terminal::SecretInput;

class TestSecretPrompt : public QObject {
    Q_OBJECT
private slots:
    void recognisedPrompts_data() {
        QTest::addColumn<QByteArray>("line");
        for (const char* p : {
                 "Password:", "password: ", "  Password:   ", "alice@host's password:", "[sudo] password for alice:",
                 "Enter passphrase for key '/home/a/.ssh/id_ed25519':", "Enter passphrase:", "Password for 'https://x@github.com':",
                 "Password for user postgres:", "Enter the password for Administrator:", "Retype new password:",
                 "(current) UNIX password:", "NewPassword:", "Verification code:", "One-time code:", "Enter one-time password:",
                 "Enter PIN for 'PIV Card Holder pin (PIV_II)':", "PIN:", "Enter PIN :", "OTP:", "Passcode:", "Security code:",
                 "Authentication code:", "Token code:", "Passwort:", "Kennwort:", "Mot de passe :", "Contrase\xc3\xb1" "a:",
                 "Senha:", "Wachtwoord:", "Parola:", "Has\xc5\x82o:", "PASSWORD:"}) {
            QTest::newRow(p) << QByteArray(p);
        }
    }
    void recognisedPrompts() {
        QFETCH(QByteArray, line);
        QVERIFY(looksLikeSecretPrompt(std::string_view(line.constData(), static_cast<std::size_t>(line.size()))));
    }

    // Documented as not recognised: wording without a known word before the final ':', prompts that do not end with
    // ':', echoes after the prompt (the sticky state covers those once the prompt was seen), and look-alikes.
    void notRecognised_data() {
        QTest::addColumn<QByteArray>("line");
        for (const char* p : {
                 "", "$ ", "user@host:~$ ", "Login:", "Username:", "spin:", "Shopping list:", "password", "Password> ",
                 "Password?", "Enter password", "Passcode or option (1-3):", "Response:", "Enter token:", "Secret:",
                 "[sudo] password for alice: ****", "Password: hunter2", "passwords are stored in /etc/shadow",
                 "Your password expires in 3 days.", "Geben Sie das Passwort ein", "Kopiere:"}) {
            QTest::newRow(p[0] != '\0' ? p : "(empty)") << QByteArray(p);
        }
    }
    void notRecognised() {
        QFETCH(QByteArray, line);
        QVERIFY(!looksLikeSecretPrompt(std::string_view(line.constData(), static_cast<std::size_t>(line.size()))));
    }

    void onlyTheEndOfALongLineIsExamined() {
        std::string line(100000, 'x');
        line += " password:";
        QVERIFY(looksLikeSecretPrompt(line));
        QVERIFY(!looksLikeSecretPrompt(std::string(100000, ':')));
    }

    void answersEndWithEnterCtrlCOrCtrlD() {
        for (const char* end : {"\r", "\n", "\r\n", "\x03", "\x04", "abc\r", "\x1bOM"}) QVERIFY2(endsSecretAnswer(end), end);
        for (const char* more : {"a", "*", "\x7f", "\t", "\x1b[A", "\x1bOA", "\x15"}) QVERIFY2(!endsSecretAnswer(more), more);
    }

    void theStateLastsUntilTheAnswerEnds() {
        SecretInput s;
        QVERIFY(!s.check(false));
        QVERIFY(s.check(true));  // a prompt was seen
        s.sent("h");
        QVERIFY(s.check(false));  // the echo changed the line: still secret
        s.sent("\x7f");
        QVERIFY(s.check(false));
        s.sent("\r");
        QVERIFY(!s.check(false));
        QVERIFY(s.check(true));
        s.sent("\x03");
        QVERIFY(!s.secret());
        QVERIFY(s.check(true));
        s.sent("\x04");
        QVERIFY(!s.secret());
        s.check(true);
        s.reset();
        QVERIFY(!s.secret());
    }
};

QTEST_GUILESS_MAIN(TestSecretPrompt)
#include "test_secret_prompt.moc"

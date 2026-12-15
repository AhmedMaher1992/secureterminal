// Phase 15 part 4: imports from other programs. The delimited-text parser, the conversion of its table and of PuTTY's
// registry values into sessions, and the reader of the registry. In every case: no password is read, kept or shown.
#include <windows.h>

#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QtTest>

#include "platform/windows/PuttyRegistry.h"
#include "sessions/OtherImports.h"
#include "sessions/SecureCrtImport.h"
#include "sessions/Validation.h"
#include "textimport/DelimitedText.h"

using namespace st::textimport;
using st::sessions::ImportDefaults;
using st::sessions::Protocol;

namespace {

QString S(const std::string& s) { return QString::fromStdString(s); }

std::vector<Field> guessed(const Table& t) {
    std::vector<Field> out;
    for (const auto& h : t.header) out.push_back(fieldForHeading(h));
    return out;
}

bool mentions(const st::sessions::ImportBundle& bundle, const std::string& text) {
    for (const auto& n : bundle.notes) {
        if (n.find(text) != std::string::npos) return true;
    }
    for (const auto& e : bundle.sessions) {
        const auto& s = e.session;
        for (const std::string* t : {&s.name, &s.description, &s.ssh.host, &s.ssh.username, &s.ssh.startupCommand, &s.telnet.host, &s.raw.host, &s.serial.port}) {
            if (t->find(text) != std::string::npos) return true;
        }
    }
    return false;
}

// A registry hive in a file of the test's own folder: nothing is written to the user's registry.
class TestHive {
public:
    explicit TestHive(const QString& file) { RegLoadAppKeyW(file.toStdWString().c_str(), &m_root, KEY_ALL_ACCESS, 0, 0); }
    ~TestHive() {
        if (m_root != nullptr) RegCloseKey(m_root);
    }
    [[nodiscard]] HKEY root() const { return m_root; }
    void session(const std::wstring& name, const std::vector<std::pair<std::wstring, std::wstring>>& texts, const std::vector<std::pair<std::wstring, DWORD>>& numbers) {
        HKEY key = nullptr;
        RegCreateKeyExW(m_root, (L"Sessions\\" + name).c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
        for (const auto& [n, v] : texts) RegSetValueExW(key, n.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), static_cast<DWORD>((v.size() + 1) * sizeof(wchar_t)));
        for (const auto& [n, v] : numbers) RegSetValueExW(key, n.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof v);
        RegCloseKey(key);
    }

private:
    HKEY m_root = nullptr;
};

}  // namespace

class TextImportTest : public QObject {
    Q_OBJECT
private slots:
    // -------------------------------------------------------------------------------------------- the parser

    void quotesAndLineEnds() {
        const auto p = parse("Name,Host,Notes\r\n\"web, first\",web1,\"say \"\"hi\"\"\"\n\n  db  , db1 ,\"two\nlines\"\rlast,h,", ',');
        QVERIFY2(p.table.has_value(), p.error.c_str());
        QVERIFY(p.table->hasHeader);
        QCOMPARE(p.table->rows.size(), size_t(3));  // the blank row is skipped
        QCOMPARE(S(p.table->rows[0][0]), QStringLiteral("web, first"));
        QCOMPARE(S(p.table->rows[0][2]), QStringLiteral("say \"hi\""));
        QCOMPARE(S(p.table->rows[1][0]), QStringLiteral("db"));
        QCOMPARE(S(p.table->rows[1][2]), QStringLiteral("two\nlines"));
        QCOMPARE(S(p.table->rows[2][2]), QString());
    }

    void shortRowsAreFilledAndLongOnesRefused() {
        auto p = parse("Name,Host,Port\na,b\n", ',');
        QVERIFY(p.table.has_value());
        QCOMPARE(p.table->rows[0].size(), size_t(3));
        p = parse("Name,Host\na,b,c\n", ',');
        QVERIFY(!p.table);
        QVERIFY2(S(p.error).startsWith(QStringLiteral("row 2")), p.error.c_str());
    }

    void damagedFilesAreRefusedWithTheRowAndWithoutItsText_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QString>("why");
        QTest::newRow("nul") << QByteArray("Name,Host\nhunter2,b\0c\n", 22) << QStringLiteral("NUL");
        QTest::newRow("open quote") << QByteArray("Name,Host\n\"hunter2,b\n") << QStringLiteral("never closed");
        QTest::newRow("after quote") << QByteArray("Name,Host\n\"a\"hunter2,b\n") << QStringLiteral("after a closing");
        QTest::newRow("not utf-8") << QByteArray("Name,Host\nhunter2\xff,b\n") << QStringLiteral("UTF-8");
        QTest::newRow("overlong") << QByteArray("Name,Host\nhunter2\xc0\xaf,b\n") << QStringLiteral("UTF-8");
        QTest::newRow("empty") << QByteArray(" \n\n") << QStringLiteral("no rows");
    }
    void damagedFilesAreRefusedWithTheRowAndWithoutItsText() {
        QFETCH(QByteArray, text);
        QFETCH(QString, why);
        const auto p = parse({text.constData(), static_cast<size_t>(text.size())}, ',');
        QVERIFY(!p.table);
        QVERIFY2(S(p.error).contains(why), p.error.c_str());
        QVERIFY(!S(p.error).contains(QStringLiteral("hunter2")));
    }

    void limitsHold() {
        const Limits tight{3, 3, 8};
        QVERIFY(!parse("a,b,c,d\n", ',', false, tight).table);
        QVERIFY(!parse("aaaaaaaaaaaa,b\n", ',', false, tight).table);
        QVERIFY(!parse("a\nb\nc\nd\n", ',', false, tight).table);
        QVERIFY(parse("a\nb\nc\n", ',', false, tight).table.has_value());
    }

    void theDelimiterIsGuessed_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<char>("delimiter");
        QTest::newRow("comma") << QStringLiteral("name,host\na,b\n") << ',';
        QTest::newRow("semicolon") << QStringLiteral("name;host;notes\na;b;x, y, z\nc;d;\n") << ';';
        QTest::newRow("tab") << QStringLiteral("name\thost\na, b\tc\n") << '\t';
        QTest::newRow("bar") << QStringLiteral("name|host\na|b\n") << '|';
        QTest::newRow("one column") << QStringLiteral("host\na\n") << ',';
    }
    void theDelimiterIsGuessed() {
        QFETCH(QString, text);
        QFETCH(char, delimiter);
        QCOMPARE(guessDelimiter(text.toStdString()), delimiter);
    }

    // ------------------------------------------------------------------------------------------ no passwords

    void secretColumnsAreEmptied_data() {
        QTest::addColumn<QString>("heading");
        for (const char* h : {"Password", "passwd", "PWD", "Pass", "user password", "Passphrase", "Secret", "API-Key", "Token", "PIN", "Private Key", "Kennwort", "Mot de passe", "Credentials"}) {
            QTest::newRow(h) << QString::fromLatin1(h);
        }
    }
    void secretColumnsAreEmptied() {
        QFETCH(QString, heading);
        const std::string text = "Name,Host," + heading.toStdString() + "\nweb,w1,hunter2\n";
        auto p = parse(text, ',');
        QVERIFY(p.table.has_value());
        QVERIFY(p.table->secret[2]);
        QCOMPARE(S(p.table->rows[0][2]), QString());
        QVERIFY(!p.table->secret[0] && !p.table->secret[1]);
        // Also when the user unticks "first row holds the headings".
        p = parse(text, ',', false);
        QVERIFY(p.table.has_value() && !p.table->hasHeader);
        QVERIFY(p.table->secret[2]);
        for (const auto& row : p.table->rows) QCOMPARE(S(row[2]), QString());
        // Chosen by force, it still brings nothing.
        const auto bundle = st::sessions::bundleFromTable(*p.table, {Field::Name, Field::Host, Field::Description}, {});
        QVERIFY(!mentions(bundle, "hunter2"));
    }

    void ordinaryNamesAreNotTakenForHeadings() {
        const auto p = parse("passau-gw,10.0.0.1\nberlin-gw,10.0.0.2\n", ',', false);
        QVERIFY(p.table.has_value());
        QVERIFY(!p.table->secret[0]);
        QCOMPARE(S(p.table->rows[0][0]), QStringLiteral("passau-gw"));
    }

    void anAddressWithAPasswordIsRefused() {
        const auto p = parse("Name,Host\nweb,deploy:hunter2@w1\nurl,ssh://deploy:hunter2@w2:22\nok,deploy@w3:2222\n", ',');
        QVERIFY(p.table.has_value());
        const auto bundle = st::sessions::bundleFromTable(*p.table, guessed(*p.table), {});
        QCOMPARE(bundle.sessions.size(), size_t(1));
        QCOMPARE(S(bundle.sessions[0].session.ssh.username), QStringLiteral("deploy"));
        QCOMPARE(bundle.sessions[0].session.ssh.port, 2222);
        QVERIFY(!mentions(bundle, "hunter2"));
        QVERIFY(mentions(bundle, "row 2"));
    }

    // ------------------------------------------------------------------------------------ table to sessions

    void aTableBecomesSessionsInFolders() {
        const auto p = parse("Session;Group;Type;Address;Port;Login;Comment\n"
                             "web;Prod/Web;SSH2;web1;;deploy;first\n"
                             "web;Prod/Web;ssh;web2;2200;;second\n"
                             "switch;Prod\\Net;telnet;10.0.0.1;;;\n"
                             "printer;;raw;10.0.0.9;9100;;\n"
                             "console;;serial;com3;115200;;\n"
                             "x;;gopher;h;;;\n"
                             "y;;ssh;h;99999;;\n"
                             ";;;;;;\n"
                             ";;;[2001:db8::1]:2022;;root;\n", ';');
        QVERIFY2(p.table.has_value(), p.error.c_str());
        ImportDefaults defaults;
        defaults.username = "ops";
        const auto b = st::sessions::bundleFromTable(*p.table, guessed(*p.table), defaults);
        QCOMPARE(b.folders.size(), size_t(3));  // Prod, Web, Net
        QCOMPARE(b.sessions.size(), size_t(6));
        QCOMPARE(S(b.sessions[0].session.ssh.username), QStringLiteral("deploy"));
        QCOMPARE(S(b.sessions[0].session.description), QStringLiteral("first"));
        QCOMPARE(S(b.sessions[1].session.name), QStringLiteral("web (2)"));  // unique in its folder
        QCOMPARE(S(b.sessions[1].session.ssh.username), QStringLiteral("ops"));
        QCOMPARE(b.sessions[1].session.ssh.port, 2200);
        QCOMPARE(b.sessions[2].session.protocol, Protocol::Telnet);
        QCOMPARE(b.sessions[2].session.telnet.port, 23);
        QCOMPARE(b.sessions[3].session.raw.port, 9100);
        QCOMPARE(b.sessions[4].session.protocol, Protocol::Serial);
        QCOMPARE(b.sessions[4].session.serial.baudRate, 115200);
        QCOMPARE(S(b.sessions[5].session.ssh.host), QStringLiteral("2001:db8::1"));
        QCOMPARE(b.sessions[5].session.ssh.port, 2022);
        QVERIFY(mentions(b, "unknown protocol"));
        QVERIFY(mentions(b, "invalid port"));
    }

    void defaultsFillWhatTheFileDoesNotSay() {
        ImportDefaults defaults;
        defaults.base.ssh.keepaliveEnabled = true;
        defaults.base.ssh.keepaliveIntervalSeconds = 45;
        defaults.base.credentialSetId = "0123";
        defaults.base.credentialRef = "must not be taken";
        defaults.username = "ops";
        const auto p = parse("Name,Host,Type\na,h,ssh\nb,h,telnet\n", ',');
        const auto b = st::sessions::bundleFromTable(*p.table, guessed(*p.table), defaults);
        QCOMPARE(b.sessions.size(), size_t(2));
        QCOMPARE(b.sessions[0].session.ssh.keepaliveIntervalSeconds, 45);
        QVERIFY(b.sessions[0].session.credentialSetId.has_value());
        QVERIFY(!b.sessions[1].session.credentialSetId);  // never by default over Telnet
        for (const auto& e : b.sessions) QVERIFY(!e.session.credentialRef);
    }

    // M3: 10,000 rows ready for the mapping step in 500 ms (Release).
    void aLargeFileIsFast() {
        std::string text = "Name,Folder,Protocol,Host,Port,User,Notes\n";
        for (int i = 0; i < 10000; ++i) {
            const std::string n = std::to_string(i);
            text += "host-" + n + ",Site " + std::to_string(i % 50) + "/Rack " + std::to_string(i % 7) + ",ssh,10.1." + std::to_string(i / 250) + "." + std::to_string(i % 250) + ",22,deploy,\"note, " + n + "\"\n";
        }
        QElapsedTimer t;
        t.start();
        const char d = guessDelimiter(text);
        const auto p = parse(text, d);
        const double ms = static_cast<double>(t.nsecsElapsed()) / 1e6;
        QVERIFY(p.table.has_value());
        QCOMPARE(p.table->rows.size(), size_t(10000));
        const auto b = st::sessions::bundleFromTable(*p.table, guessed(*p.table), {});
        QCOMPARE(b.sessions.size(), size_t(10000));
        qInfo("10,000 rows (%zu KB): parsed in %.1f ms, converted after %.1f ms", text.size() / 1024, ms, static_cast<double>(t.nsecsElapsed()) / 1e6);
#ifdef NDEBUG
        QVERIFY2(ms <= 500.0, qPrintable(QString::number(ms)));
#endif
    }

    // Found by the coverage-guided fuzzer: an address without a host gave a session without a name.
    void anAddressWithoutAHostIsNotImported() {
        for (const char* address : {"@", "user@", "ssh://", "ssh://user@", ":22", "[]", "/"}) {
            const auto p = parse(std::string("Host,Description\n") + address + ",x\nweb.example.com,y\n", ',');
            QVERIFY(p.table.has_value());
            const auto b = st::sessions::bundleFromTable(*p.table, guessed(*p.table), {});
            QVERIFY2(b.sessions.size() == 1 && b.sessions.front().session.name == "web.example.com", address);
            QVERIFY2(std::any_of(b.notes.begin(), b.notes.end(), [](const std::string& n) { return n.find("1 row(s) have an address without a host") == 0; }), address);
        }
    }

    // --------------------------------------------------------------------------------------------- SecureCRT

    // Invented data in the structure of real exports (docs/sessions/session-manager.md).
    static QByteArray secureCrt(const QByteArray& sessions) {
        return "\xef\xbb\xbf<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<VanDyke version=\"3.0\">\n<string name=\"Product Version\">Version 9.6.3</string>\n"
               "<key name=\"Global\"><string name=\"Hostname\">not-a-session</string></key>\n<key name=\"Sessions\">" + sessions + "</key>\n</VanDyke>\n";
    }
    static QByteArray crtSession(const QByteArray& name, const QByteArray& protocol, const QByteArray& values) {
        return "<key name=\"" + name + "\"><dword name=\"Is Session\">1</dword><string name=\"Protocol Name\">" + protocol + "</string>" + values + "</key>";
    }

    void aSecureCrtExportKeepsItsFolders() {
        const QByteArray password = "<string name=\"Password V2\">03:hunter2hunter2</string><string name=\"Monitor Password V2\">hunter2</string>"
                                    "<string name=\"Login Script V3\">hunter2</string><string name=\"Identity Filename V2\">hunter2.key</string>";
        const QByteArray xml = secureCrt(
            crtSession("Default", "SSH2", "<string name=\"Hostname\"></string>") +
            "<key name=\"Prod\"><key name=\"Web\">" +
                crtSession("web &amp; front", "SSH2", password + "<string name=\"Hostname\">web1</string><string name=\"Username\">deploy</string><dword name=\"[SSH2] Port\">2222</dword>"
                           "<string name=\"Firewall Name\">Session:jump</string><array name=\"Description\"><string>first line</string><string>second &lt;line&gt;</string></array>") +
            "</key>" + crtSession("switch", "Telnet", "<string name=\"Hostname\">10.0.0.1</string><dword name=\"Port\">2323</dword><dword name=\"[SSH2] Port\">22</dword>") + "</key>" +
            "<key name=\"Empty folder\"/>" +
            crtSession("printer", "Raw", "<string name=\"Hostname\">10.0.0.9</string><dword name=\"Port\">9100</dword>") +
            crtSession("console", "Serial", "<string name=\"Com Port\">COM4</string><dword name=\"Baud Rate\">115200</dword><dword name=\"Data Bits\">8</dword>"
                       "<dword name=\"Parity\">2</dword><dword name=\"Stop Bits\">0</dword><dword name=\"XON Flow\">1</dword><dword name=\"CTS Flow\">0</dword>") +
            crtSession("old", "SSH1", "<string name=\"Hostname\">h</string>") + crtSession("desktop", "RDP", "<string name=\"Hostname\">h</string>") +
            crtSession("no host", "SSH2", "<string name=\"Hostname\"></string>") +
            crtSession("leaky", "SSH2", "<string name=\"Hostname\">u:hunter2@h</string>") +
            crtSession("bad port", "SSH2", "<string name=\"Hostname\">h</string><dword name=\"[SSH2] Port\">99999</dword>"));
        ImportDefaults defaults;
        defaults.username = "ops";
        const auto r = st::sessions::bundleFromSecureCrt(xml, defaults);
        QVERIFY2(r.bundle.has_value(), r.error.c_str());
        const auto& b = *r.bundle;
        QCOMPARE(b.sessions.size(), size_t(4));
        QCOMPARE(b.folders.size(), size_t(2));  // an empty key is neither a folder nor a session
        QCOMPARE(S(b.folders[0].name), QStringLiteral("Prod"));
        QCOMPARE(S(b.folders[1].name), QStringLiteral("Web"));
        QCOMPARE(b.folders[1].parent, std::optional(b.folders[0].key));
        const auto& web = b.sessions[0].session;
        QCOMPARE(S(web.name), QStringLiteral("web & front"));
        QCOMPARE(b.sessions[0].folderKey, std::optional(b.folders[1].key));
        QCOMPARE(S(web.ssh.host), QStringLiteral("web1"));
        QCOMPARE(S(web.ssh.username), QStringLiteral("deploy"));
        QCOMPARE(web.ssh.port, 2222);
        QCOMPARE(S(web.description), QStringLiteral("first line\nsecond <line>"));
        QCOMPARE(b.sessions[1].session.protocol, Protocol::Telnet);
        QCOMPARE(b.sessions[1].session.telnet.port, 2323);  // not the SSH port that is there, too
        QCOMPARE(b.sessions[1].folderKey, std::optional(b.folders[0].key));
        QCOMPARE(b.sessions[2].session.raw.port, 9100);
        QCOMPARE(S(b.sessions[3].session.serial.port), QStringLiteral("COM4"));
        QCOMPARE(b.sessions[3].session.serial.flowControl, st::sessions::SerialFlowControl::XonXoff);
        QCOMPARE(b.sessions[3].session.serial.parity, st::sessions::SerialParity::None);
        for (const char* text : {"2 session(s) use a connection type", "1 session(s) have no host", "a password in the address", "invalid port", "through a firewall", "parity or stop bits"}) {
            QVERIFY2(mentions(b, text), text);
        }
        QVERIFY(!mentions(b, "hunter2"));
        for (const auto& name : st::sessions::secureCrtValueNames()) QVERIFY2(!isSecretHeading(name), name.c_str());
        for (const auto& e : b.sessions) QVERIFY2(!st::sessions::hasErrors(st::sessions::validate(e.session)), e.session.name.c_str());
    }

    void otherFilesAreNotTakenForAnExport_data() {
        QTest::addColumn<QByteArray>("xml");
        QTest::addColumn<QString>("why");
        QTest::newRow("another program") << QByteArray("<?xml version=\"1.0\"?><Settings><key name=\"Sessions\"/></Settings>") << QStringLiteral("not a settings export");
        QTest::newRow("no xml") << QByteArray("Name,Host\nhunter2,h\n") << QStringLiteral("not a settings export");
        QTest::newRow("empty") << QByteArray() << QStringLiteral("not a settings export");
        QTest::newRow("no sessions") << QByteArray("<VanDyke version=\"3.0\"><key name=\"Global\"/></VanDyke>") << QStringLiteral("no sessions");
        QTest::newRow("cut off") << secureCrt("<key name=\"a\">").left(230) << QStringLiteral("not valid XML");
        QTest::newRow("entities") << QByteArray("<!DOCTYPE VanDyke [<!ENTITY a \"hunter2\"><!ENTITY b \"&a;&a;&a;&a;\">]><VanDyke><key name=\"Sessions\"><key name=\"x\"><string name=\"Hostname\">&b;</string></key></key></VanDyke>")
                                  << QStringLiteral("document type");
        QTest::newRow("too deep") << secureCrt(QByteArray("<key name=\"a\">").repeated(60) + QByteArray("</key>").repeated(60)) << QStringLiteral("too deeply");
    }
    void otherFilesAreNotTakenForAnExport() {
        QFETCH(QByteArray, xml);
        QFETCH(QString, why);
        const auto r = st::sessions::bundleFromSecureCrt(xml, {});
        QVERIFY(!r.bundle);
        QVERIFY2(S(r.error).contains(why), r.error.c_str());
        QVERIFY(!S(r.error).contains(QStringLiteral("hunter2")));
    }

    // ------------------------------------------------------------------------------------------------- PuTTY

    void puttyNamesAreUnescaped() {
        QCOMPARE(S(st::sessions::unescapePuttyName("web%20server%2F1")), QStringLiteral("web server/1"));
        QCOMPARE(S(st::sessions::unescapePuttyName("100%")), QStringLiteral("100%"));
        QCOMPARE(S(st::sessions::unescapePuttyName("%zz%4")), QStringLiteral("%zz%4"));
    }

    void onlyTheListedRegistryValuesAreRead() {
        for (const auto& name : st::sessions::puttyValueNames()) {
            QVERIFY2(!isSecretHeading(name), name.c_str());
            QVERIFY2(!S(name).contains(QStringLiteral("Proxy")) && !S(name).contains(QStringLiteral("Command")), name.c_str());
        }
        QTemporaryDir dir;
        TestHive hive(dir.filePath(QStringLiteral("putty.hiv")));
        QVERIFY2(hive.root() != nullptr, "a private registry hive could not be created");
        hive.session(L"web%20server", {{L"HostName", L"deploy@web1"}, {L"Protocol", L"ssh"}, {L"TerminalType", L"xterm"}, {L"PublicKeyFile", L"C:\\keys\\web.ppk"},
                                       {L"ProxyPassword", L"hunter2"}, {L"RemoteCommand", L"rm -rf hunter2"}},
                     {{L"PortNumber", 2222}, {L"PingInterval", 1}, {L"PingIntervalSecs", 30}});
        hive.session(L"Default%20Settings", {{L"HostName", L""}, {L"Protocol", L"ssh"}}, {{L"PortNumber", 22}});
        hive.session(L"old%20router", {{L"HostName", L"10.0.0.1"}, {L"Protocol", L"telnet"}}, {{L"PortNumber", 23}});
        hive.session(L"console", {{L"Protocol", L"serial"}, {L"SerialLine", L"COM7"}},
                     {{L"SerialSpeed", 115200}, {L"SerialDataBits", 7}, {L"SerialStopHalfbits", 4}, {L"SerialParity", 2}, {L"SerialFlowControl", 2}});
        hive.session(L"supdup", {{L"HostName", L"h"}, {L"Protocol", L"supdup"}}, {{L"PortNumber", 95}});

        const auto found = st::platform::win::readRegistrySessions(hive.root(), L"Sessions", st::sessions::puttyValueNames());
        QCOMPARE(found.size(), size_t(5));
        std::vector<st::sessions::PuttySession> sessions;
        for (const auto& f : found) {
            for (const auto& [name, value] : f.values) {
                QVERIFY2(value.find("hunter2") == std::string::npos, name.c_str());
                QVERIFY(std::ranges::find(st::sessions::puttyValueNames(), name) != st::sessions::puttyValueNames().end());
            }
            sessions.push_back({st::sessions::unescapePuttyName(f.key), f.values});
        }
        const auto b = st::sessions::bundleFromPutty(sessions, {});
        QCOMPARE(b.sessions.size(), size_t(3));
        const auto byName = [&b](const char* name) {
            const auto it = std::ranges::find_if(b.sessions, [name](const auto& e) { return e.session.name == name; });
            return it != b.sessions.end() ? it->session : st::sessions::SavedSession{};
        };
        const auto web = byName("web server");
        QCOMPARE(S(web.ssh.host), QStringLiteral("web1"));
        QCOMPARE(S(web.ssh.username), QStringLiteral("deploy"));
        QCOMPARE(web.ssh.port, 2222);
        QCOMPARE(S(web.ssh.terminalType), QStringLiteral("xterm"));
        QCOMPARE(web.ssh.keepaliveIntervalSeconds, 90);
        QVERIFY(web.ssh.privateKeyPath.empty());  // a .ppk cannot be used yet; its path is in the notes
        QVERIFY(S(web.description).contains(QStringLiteral("web.ppk")));
        QCOMPARE(byName("old router").protocol, Protocol::Telnet);
        const auto console = byName("console");
        QCOMPARE(S(console.serial.port), QStringLiteral("COM7"));
        QCOMPARE(console.serial.baudRate, 115200);
        QCOMPARE(console.serial.dataBits, 7);
        QCOMPARE(console.serial.stopBits, st::sessions::SerialStopBits::Two);
        QCOMPARE(console.serial.parity, st::sessions::SerialParity::Even);
        QCOMPARE(console.serial.flowControl, st::sessions::SerialFlowControl::RtsCts);
        for (const auto& e : b.sessions) QVERIFY2(!st::sessions::hasErrors(st::sessions::validate(e.session)), e.session.name.c_str());
        QVERIFY(!mentions(b, "hunter2"));
        QVERIFY(mentions(b, ".ppk"));
        QVERIFY(mentions(b, "unknown connection type"));
        // A key that is not there is simply empty.
        QVERIFY(st::platform::win::readRegistrySessions(hive.root(), L"Nothing", st::sessions::puttyValueNames()).empty());
    }
};

QTEST_GUILESS_MAIN(TextImportTest)
#include "test_textimport.moc"

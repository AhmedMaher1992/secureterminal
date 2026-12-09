// Phase 9 part 5: session export/import as versioned JSON. Round trip, no secrets or credential references in exports,
// preview with conflicts that never overwrite, imported forwarding rules and agent forwarding switched off, strict
// parsing of hostile files, and a mutation fuzz of the importer.
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/Portability.h"
#include "sessions/SessionManager.h"

using namespace st::sessions;

namespace {
struct Db {
    QTemporaryDir dir;
    std::shared_ptr<st::security::InMemoryCredentialStore> store = std::make_shared<st::security::InMemoryCredentialStore>();
    std::unique_ptr<SessionManager> m;
    Db() {
        auto opened = SessionManager::open(std::filesystem::path(dir.path().toStdWString()) / L"p.db", store);
        m = std::move(opened).value();
    }
};

SavedSession sshSession(const std::string& name, std::optional<Id> folder = std::nullopt) {
    SavedSession s;
    s.name = name;
    s.folderId = folder;
    s.protocol = Protocol::Ssh;
    s.ssh.host = "db.example.com";
    s.ssh.port = 2222;
    s.ssh.username = "ops";
    s.ssh.auth = SshAuthMethod::Password;
    s.ssh.reconnectMode = st::ssh::ReconnectMode::Automatic;
    s.ssh.forwardAgent = true;
    s.ssh.forwardingAutostart = true;
    s.ssh.startupCommand = "tmux new -A -s main";
    s.ssh.environment = {{"ST_ROLE", "db"}};
    LogonAction a;
    a.expect = "Password:";
    a.sendKind = LogonSendKind::SavedSecret;
    s.ssh.logonActions = {a};
    st::forwarding::ForwardRule r;
    r.name = "pg";
    r.kind = st::forwarding::ForwardKind::Local;
    r.bindPort = 15432;
    r.destHost = "127.0.0.1";
    r.destPort = 5432;
    s.ssh.forwards = {r};
    st::ssh::JumpHop h;
    h.host = "bastion.example.com";
    h.username = "jump";
    h.authMethods = {{st::ssh::AuthMethodKind::PublicKey, "C:\\keys\\id_ed25519"}};
    s.ssh.jumpChain = {h};
    return s;
}
}  // namespace

class TestPortability : public QObject {
    Q_OBJECT
private slots:
    void exportRoundTripsWithoutSecretsOrReferences() {
        Db a;
        const auto prod = a.m->createFolder("Production", std::nullopt).value();
        const auto dbs = a.m->createFolder("Databases", prod.id).value();
        TerminalProfile p;
        p.name = "Ops";
        p.colorScheme = ColorScheme::Light;
        HighlightRule r;
        r.pattern = "ERROR";
        p.highlights = {r};
        p.linksEnabled = false;
        const auto profileResult = a.m->createProfile(p);
        QVERIFY2(profileResult.ok(), profileResult.ok() ? "" : profileResult.error().message.c_str());
        const auto profile = profileResult.value();
        SavedSession s = sshSession("pg-primary", dbs.id);
        s.profileId = profile.id;
        const auto savedResult = a.m->createSession(s);
        QVERIFY2(savedResult.ok(), savedResult.ok() ? "" : savedResult.error().message.c_str());
        const auto saved = savedResult.value();
        QVERIFY(a.m->setSecret(saved.id, st::security::SecureString("SUPER-SECRET-91x")).ok());
        const std::string credentialRef = *a.m->getSession(saved.id).value().credentialRef;

        const QByteArray json = exportSessions(*a.m);
        QVERIFY(!json.contains("SUPER-SECRET-91x"));
        QVERIFY(!json.contains(QByteArray::fromStdString(credentialRef)));
        QVERIFY(!json.contains("credentialRef") && !json.contains("savedSessionId"));
        QVERIFY(json.contains("\"version\": 3"));  // Phase 10 format (adds Telnet, serial, raw TCP, then macros and buttons)

        Db b;
        const auto parsed = parseExport(json);
        QVERIFY2(parsed.bundle, parsed.error.c_str());
        const auto plan = planImport(*b.m, *parsed.bundle);
        QCOMPARE(plan.count(ImportPlan::Status::Conflict), 0);
        QCOMPARE(plan.count(ImportPlan::Status::Invalid), 0);
        const auto report = applyImport(*b.m, *parsed.bundle, plan);
        QVERIFY2(report.errors.empty(), report.errors.empty() ? "" : report.errors.front().c_str());
        QCOMPARE(report.sessions, 1);
        QCOMPARE(report.folders, 2);
        QCOMPARE(report.profiles, 1);
        const auto sessions = b.m->listSessions().value();
        QCOMPARE(sessions.size(), std::size_t(1));
        const SavedSession& got = sessions[0];
        QCOMPARE(QString::fromStdString(got.name), QString("pg-primary"));
        QVERIFY(!got.credentialRef.has_value());
        QCOMPARE(got.ssh.port, 2222);
        QCOMPARE(got.ssh.startupCommand, s.ssh.startupCommand);
        QCOMPARE(got.ssh.environment, s.ssh.environment);
        QCOMPARE(got.ssh.logonActions, s.ssh.logonActions);
        QCOMPARE(got.ssh.jumpChain.size(), std::size_t(1));
        QCOMPARE(got.ssh.jumpChain[0].authMethods.size(), std::size_t(1));
        QVERIFY(got.ssh.jumpChain[0].credentialRef.empty());
        // Security defaults on import: rules off, autostart off, agent forwarding off.
        QCOMPARE(got.ssh.forwards.size(), std::size_t(1));
        QVERIFY(!got.ssh.forwards[0].enabled);
        QVERIFY(!got.ssh.forwardingAutostart);
        QVERIFY(!got.ssh.forwardAgent);
        QVERIFY(std::any_of(parsed.bundle->notes.begin(), parsed.bundle->notes.end(), [](const auto& n) { return n.find("agent forwarding") != std::string::npos; }));
        // Folder path and profile restored.
        const auto folder = b.m->listFolders().value();
        QCOMPARE(folder.size(), std::size_t(2));
        QVERIFY(got.profileId.has_value());
        const auto prof = b.m->getProfile(*got.profileId).value();
        QCOMPARE(QString::fromStdString(prof.name), QString("Ops"));
        QVERIFY(!prof.linksEnabled);
        QCOMPARE(prof.highlights.size(), std::size_t(1));
    }

    // Phase 10: Telnet, serial and raw TCP sessions round trip (logon actions included, secrets never); a version 1
    // file (Phase 9) still imports; a serial "port" that names another device is refused at the preview.
    void phase10SessionsRoundTripAndHostilePortsAreRefused() {
        Db a;
        SavedSession t;
        t.name = "switch";
        t.protocol = Protocol::Telnet;
        t.telnet.host = "switch.lan";
        t.telnet.port = 2323;
        t.telnet.reconnectMode = st::ssh::ReconnectMode::Ask;
        t.telnet.logonActions = {{"Username:", false, 4000, LogonSendKind::Text, "admin", true},
                                 {"Password:", false, 4000, LogonSendKind::SavedSecret, "", true}};
        SavedSession c;
        c.name = "ups";
        c.protocol = Protocol::Serial;
        c.serial.port = "COM4";
        c.serial.baudRate = 2400;
        c.serial.flowControl = SerialFlowControl::XonXoff;
        SavedSession w;
        w.name = "plc";
        w.protocol = Protocol::RawTcp;
        w.raw.host = "plc.lan";
        w.raw.port = 502;
        w.raw.sendNewline = NewlineMode::CrLf;
        for (const auto& x : {t, c, w}) QVERIFY(a.m->createSession(x).ok());
        const auto telnetId = a.m->listSessions().value();
        for (const auto& x : telnetId) {
            if (x.protocol == Protocol::Telnet) QVERIFY(a.m->setSecret(x.id, st::security::SecureString("TELNET-SECRET-77")).ok());
        }
        const QByteArray json = exportSessions(*a.m);
        QVERIFY(!json.contains("TELNET-SECRET-77"));
        Db b;
        auto parsed = parseExport(json);
        QVERIFY2(parsed.bundle, parsed.error.c_str());
        const auto plan = planImport(*b.m, *parsed.bundle);
        QCOMPARE(plan.count(ImportPlan::Status::Invalid), 0);
        const auto report = applyImport(*b.m, *parsed.bundle, plan);
        QCOMPARE(report.sessions, 3);
        for (const auto& got : b.m->listSessions().value()) {
            QVERIFY(!got.credentialRef);
            if (got.protocol == Protocol::Telnet) {
                QCOMPARE(got.telnet.port, 2323);
                QVERIFY(got.telnet.logonActions == t.telnet.logonActions);
                QVERIFY(got.telnet.reconnectMode == st::ssh::ReconnectMode::Ask);
            } else if (got.protocol == Protocol::Serial) {
                QCOMPARE(QString::fromStdString(got.serial.port), QString("COM4"));
                QCOMPARE(got.serial.baudRate, 2400);
                QVERIFY(got.serial.flowControl == SerialFlowControl::XonXoff);
            } else {
                QVERIFY(got.protocol == Protocol::RawTcp);
                QCOMPARE(got.raw.port, 502);
                QVERIFY(got.raw.sendNewline == NewlineMode::CrLf);
            }
        }
        // Version 1 still reads.
        QByteArray v1 = json;
        v1.replace("\"version\": 3", "\"version\": 1");
        QVERIFY(parseExport(v1).bundle.has_value());
        QByteArray v4 = json;
        v4.replace("\"version\": 3", "\"version\": 4");
        QVERIFY(!parseExport(v4).bundle.has_value());
        // A hostile file naming a device as the serial port is shown as invalid and never imported.
        QByteArray hostile = json;
        hostile.replace("\"COM4\"", "\"\\\\\\\\.\\\\PhysicalDrive0\"");  // JSON for \\.\PhysicalDrive0
        Db d;
        auto bad = parseExport(hostile);
        QVERIFY2(bad.bundle, bad.error.c_str());
        const auto badPlan = planImport(*d.m, *bad.bundle);
        QCOMPARE(badPlan.count(ImportPlan::Status::Invalid), 1);
        const auto badReport = applyImport(*d.m, *bad.bundle, badPlan);
        QCOMPARE(badReport.sessions, 2);
        for (const auto& got : d.m->listSessions().value()) QVERIFY(got.protocol != Protocol::Serial);
    }

    void importNeverOverwritesAndConflictsDefaultToSkip() {
        Db a;
        const auto saved = a.m->createSession(sshSession("web")).value();
        const QByteArray json = exportSessions(*a.m, {saved.id});
        Db b;
        SavedSession mine = sshSession("web");
        mine.ssh.host = "mine.example.com";
        (void)b.m->createSession(mine).value();
        const auto parsed = parseExport(json);
        QVERIFY(parsed.bundle);
        auto plan = planImport(*b.m, *parsed.bundle);
        QCOMPARE(plan.count(ImportPlan::Status::Conflict), 1);
        auto conflict = std::find_if(plan.items.begin(), plan.items.end(), [](const auto& i) { return i.status == ImportPlan::Status::Conflict; });
        QVERIFY(conflict->action == ImportPlan::Action::Skip);
        auto report = applyImport(*b.m, *parsed.bundle, plan);
        QCOMPARE(report.sessions, 0);
        QCOMPARE(b.m->listSessions().value().size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(b.m->listSessions().value()[0].ssh.host), QString("mine.example.com"));  // untouched
        conflict->action = ImportPlan::Action::ImportAsCopy;
        report = applyImport(*b.m, *parsed.bundle, plan);
        QCOMPARE(report.sessions, 1);
        QStringList names;
        const auto all = b.m->listSessions();
        for (const auto& s : all.value()) names << QString::fromStdString(s.name);
        names.sort();
        QCOMPARE(names, (QStringList{"web", "web (imported)"}));
    }

    void hostileFilesAreRejectedWithAReason() {
        const auto reject = [](const QByteArray& json, const char* expected) {
            const auto r = parseExport(json);
            if (r.bundle) return false;
            return QString::fromStdString(r.error).contains(QLatin1String(expected));
        };
        QVERIFY(reject("{", "invalid JSON"));
        QVERIFY(reject("[]", "not a SecureTerminal export"));
        QVERIFY(reject(R"({"format":"other","version":1})", "not a SecureTerminal session export"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":4})", "newer version"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":1,"folders":[{"key":"a","name":"A","parent":"b"},{"key":"b","name":"B","parent":"a"}]})", "cycle"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":1,"sessions":[{"name":"x","protocol":"ssh","ssh":{"host":"h","port":70000}}]})", "out of range"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":1,"sessions":[{"name":"x","protocol":"gopher"}]})", "unknown value"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":1,"sessions":[{"name":"x","protocol":"ssh","ssh":{"host":"h","port":"22"}}]})", "must be a number"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":1,"sessions":[{"name":"x","folder":"nope","protocol":"ssh","ssh":{"host":"h"}}]})", "missing folder"));
        QVERIFY(reject(QByteArray(17 * 1024 * 1024, ' '), "16 MB"));
        // A logon step cannot smuggle a secret: the text of a saved-secret step is dropped.
        const auto r = parseExport(R"({"format":"securet-sessions","version":1,"sessions":[{"name":"x","protocol":"ssh","ssh":{"host":"h",
            "logonActions":[{"expect":"pw:","send":"secret","text":"leaked"}]}}]})");
        QVERIFY(r.bundle);
        QVERIFY(r.bundle->sessions[0].session.ssh.logonActions[0].sendText.empty());
        // Values the application would refuse are reported in the preview, not imported.
        const auto bad = parseExport(R"({"format":"securet-sessions","version":1,"sessions":[{"name":"x","protocol":"ssh","ssh":{"host":"-oProxyCommand=calc"}}]})");
        QVERIFY(bad.bundle);
        Db db;
        const auto plan = planImport(*db.m, *bad.bundle);
        QCOMPARE(plan.count(ImportPlan::Status::Invalid), 1);
        QCOMPARE(applyImport(*db.m, *bad.bundle, plan).sessions, 0);
    }

    // Mutation fuzz: a valid export is damaged in many random ways (byte flips, truncation, duplication, type changes,
    // huge numbers). The importer must never crash, hang or accept something invalid into the database.
    void mutationFuzz() {
        Db a;
        const auto f = a.m->createFolder("F", std::nullopt).value();
        (void)a.m->createSession(sshSession("one", f.id)).value();
        (void)a.m->createSession(sshSession("two")).value();
        const QByteArray seed = exportSessions(*a.m);
        QRandomGenerator rng(20261207);
        const char* inserts[] = {"null", "-1", "1e308", "\"\"", "[]", "{}", "true", "\"\\u0000\"", "99999999999", "\"x\"",
                                 "[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]"};
        Db target;
        int parsed = 0, imported = 0;
        QElapsedTimer t;
        t.start();
        const int iterations = 20000;
        for (int i = 0; i < iterations; ++i) {
            QByteArray m = seed;
            const int edits = 1 + static_cast<int>(rng.bounded(4));
            for (int e = 0; e < edits && !m.isEmpty(); ++e) {
                const auto at = static_cast<qsizetype>(rng.bounded(static_cast<quint32>(m.size())));
                switch (rng.bounded(5)) {
                    case 0: m[at] = static_cast<char>(rng.bounded(256)); break;
                    case 1: m.truncate(at); break;
                    case 2: m.insert(at, m.mid(at, static_cast<qsizetype>(rng.bounded(64)))); break;
                    case 3: m.insert(at, inserts[rng.bounded(static_cast<quint32>(std::size(inserts)))]); break;
                    default: m.remove(at, static_cast<qsizetype>(rng.bounded(16))); break;
                }
            }
            const auto r = parseExport(m);
            if (!r.bundle) {
                QVERIFY(!r.error.empty());
                continue;
            }
            ++parsed;
            if (i % 50 == 0) {  // also exercise preview and apply on a fraction
                const auto plan = planImport(*target.m, *r.bundle);
                const auto report = applyImport(*target.m, *r.bundle, plan);
                imported += report.sessions;
            }
        }
        // Whatever reached the database is valid by the application's own rules.
        const auto stored = target.m->listSessions();
        for (const auto& s : stored.value()) {
            QVERIFY(!hasErrors(validate(s)));
            QVERIFY(!s.ssh.forwardAgent);
            for (const auto& r : s.ssh.forwards) QVERIFY(!r.enabled);
        }
        qInfo() << iterations << "mutated files in" << t.elapsed() << "ms;" << parsed << "parsed," << imported << "sessions imported";
    }
};

QTEST_MAIN(TestPortability)
#include "test_portability.moc"

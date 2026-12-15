// Saved sessions: validation, SessionManager (sessions, folders, profiles, settings, credential lifecycle),
// SessionLauncher mapping, and failure behaviour. Uses an in-memory credential store and fake machine,
// so no Windows credential or real shell is involved.
#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>
#include <map>
#include <set>

#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionLauncher.h"
#include "sessions/Schema.h"
#include "sessions/SshImport.h"
#include "sessions/SessionManager.h"
#include "slow_disk.h"
#include "storage/Database.h"

using namespace st::sessions;
using st::security::CredentialKey;
using st::security::CredentialStatus;
using st::security::InMemoryCredentialStore;
using st::security::SecureString;

namespace {

QString S(const std::string& s) { return QString::fromStdString(s); }

#define OK(expr)                                                                \
    do {                                                                        \
        auto&& ok_ = (expr);                                                    \
        QVERIFY2(ok_.ok(), ok_.ok() ? "" : ok_.error().message.c_str());       \
    } while (false)

#define FAILS(expr, wanted)                                                     \
    do {                                                                        \
        auto&& f_ = (expr);                                                     \
        QVERIFY2(!f_.ok(), "expected an error");                                \
        if (!f_.ok()) QCOMPARE(int(f_.error().code), int(wanted));              \
    } while (false)

SavedSession sshSession(const std::string& name, const std::optional<Id>& folder = std::nullopt) {
    SavedSession s;
    s.name = name;
    s.folderId = folder;
    s.protocol = Protocol::Ssh;
    s.ssh.host = "server.example.com";
    s.ssh.username = "alice";
    s.ssh.auth = SshAuthMethod::Password;
    return s;
}

SavedSession localSession(const std::string& name, const std::optional<Id>& folder = std::nullopt) {
    SavedSession s;
    s.name = name;
    s.folderId = folder;
    s.protocol = Protocol::LocalShell;
    return s;
}

struct Rig {
    QTemporaryDir dir;
    std::shared_ptr<InMemoryCredentialStore> store = std::make_shared<InMemoryCredentialStore>();
    std::unique_ptr<SessionManager> manager;
    Timestamp now = 1'700'000'000'000;

    std::filesystem::path dbPath() const { return std::filesystem::path(dir.filePath("sessions.db").toStdWString()); }

    ManagerOptions options() {
        ManagerOptions o;
        o.clock = [this] { return now += 1000; };
        o.validation.fileExists = [](const std::string& p) { return p.find("exists") != std::string::npos; };
        o.validation.directoryExists = [](const std::string& p) { return p.find("exists") != std::string::npos; };
        return o;
    }

    Rig() { reopen(); }
    void reopen() {
        manager.reset();
        auto r = SessionManager::open(dbPath(), store, options());
        QVERIFY2(r.ok(), r.ok() ? "" : r.error().message.c_str());
        manager = std::move(r).value();
    }
    SessionManager& m() { return *manager; }
    Id folder(const std::string& name, const std::optional<Id>& parent = std::nullopt) {
        auto r = m().createFolder(name, parent);
        return r.ok() ? r.value().id : Id();
    }
    Id add(SavedSession s) {
        auto r = m().createSession(std::move(s));
        return r.ok() ? r.value().id : Id();
    }
    CredentialKey key(const std::string& ref) const { return manager->keyFor(ref); }
};

// A simulated Windows machine for shell discovery.
st::shell::DiscoveryEnvironment fakeMachine(bool withPwsh = false) {
    st::shell::DiscoveryEnvironment e;
    static const std::set<std::wstring> base = {L"C:\\Windows\\System32\\cmd.exe", L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",
                                                L"C:\\Tools\\custom.exe"};
    e.fileExists = [withPwsh](const std::wstring& p) { return base.count(p) > 0 || (withPwsh && p == L"C:\\PS7\\pwsh.exe"); };
    e.getEnv = [](const std::wstring& n) { return n == L"ComSpec" ? std::wstring(L"C:\\Windows\\System32\\cmd.exe") : std::wstring(); };
    e.systemDirectory = [] { return std::wstring(L"C:\\Windows\\System32"); };
    e.searchPath = [withPwsh](const std::wstring& n) { return withPwsh && n == L"pwsh.exe" ? std::wstring(L"C:\\PS7\\pwsh.exe") : std::wstring(); };
    e.registryAppPath = [](const std::wstring&) { return std::wstring(); };
    e.subdirectories = [](const std::wstring&) { return std::vector<std::wstring>(); };
    return e;
}

bool hasIssue(const std::vector<Issue>& issues, const char* field, Issue::Severity sev = Issue::Severity::Error) {
    return std::any_of(issues.begin(), issues.end(), [&](const Issue& i) { return i.field == field && i.severity == sev; });
}

}  // namespace

class TestSessions : public QObject {
    Q_OBJECT
private slots:
    // =============================================================== validation
    void validSessionsPass() {
        QVERIFY(!hasErrors(validate(sshSession("a"))));
        QVERIFY(!hasErrors(validate(localSession("b"))));
    }

    void sshFieldsAreChecked() {
        auto s = sshSession("a");
        s.ssh.host = "";
        QVERIFY(hasIssue(validate(s), "ssh.host"));
        s = sshSession("a");
        s.ssh.host = "bad host";
        QVERIFY(hasIssue(validate(s), "ssh.host"));
        s.ssh.host = "-oProxyCommand=calc";
        QVERIFY(hasIssue(validate(s), "ssh.host"));
        s = sshSession("a");
        s.ssh.port = 0;
        QVERIFY(hasIssue(validate(s), "ssh.port"));
        s.ssh.port = 65536;
        QVERIFY(hasIssue(validate(s), "ssh.port"));
        s = sshSession("a");
        s.ssh.username = "";
        QVERIFY(hasIssue(validate(s), "ssh.username"));
        s.ssh.username = "a\nb";
        QVERIFY(hasIssue(validate(s), "ssh.username"));
        s = sshSession("a");
        s.ssh.terminalType = "xterm; rm";
        QVERIFY(hasIssue(validate(s), "ssh.terminalType"));
        s = sshSession("a");
        s.ssh.connectTimeoutSeconds = 0;
        QVERIFY(hasIssue(validate(s), "ssh.connectTimeout"));
        s = sshSession("a");
        s.ssh.keepaliveIntervalSeconds = 0;
        s.ssh.keepaliveCountMax = 101;
        const auto issues = validate(s);
        QVERIFY(hasIssue(issues, "ssh.keepaliveInterval"));
        QVERIFY(hasIssue(issues, "ssh.keepaliveCount"));
        s = sshSession("a");
        s.ssh.host = "2001:db8::1";  // IPv6 literal
        QVERIFY(!hasErrors(validate(s)));
    }

    void publicKeyAuthenticationNeedsAPath() {
        auto s = sshSession("a");
        s.ssh.auth = SshAuthMethod::PublicKey;
        QVERIFY(hasIssue(validate(s), "ssh.privateKeyPath"));
        s.ssh.privateKeyPath = "C:\\keys\\id_ed25519";
        QVERIFY(!hasErrors(validate(s)));
        s.ssh.privateKeyPath = "C:\\keys\\id\n_ed25519";
        QVERIFY(hasIssue(validate(s), "ssh.privateKeyPath"));
        // a missing file is a warning, not an error: the key may be on a drive that is not mounted right now
        ValidationContext ctx;
        ctx.fileExists = [](const std::string&) { return false; };
        s.ssh.privateKeyPath = "C:\\keys\\id_ed25519";
        const auto issues = validate(s, ctx);
        QVERIFY(!hasErrors(issues));
        QVERIFY(hasIssue(issues, "ssh.privateKeyPath", Issue::Severity::Warning));
    }

    void localSessionFieldsAreChecked() {
        auto s = localSession("a");
        s.local.shell = LocalShellKind::Custom;
        QVERIFY(hasIssue(validate(s), "local.executable"));
        s.local.executable = "C:\\Tools\\\"evil\".exe";
        QVERIFY(hasIssue(validate(s), "local.executable"));  // quotes would break the command line
        s.local.executable = "C:\\Tools\\custom.exe";
        QVERIFY(!hasErrors(validate(s)));
        s.local.workingDirMode = WorkingDirMode::Configured;
        QVERIFY(hasIssue(validate(s), "local.workingDirectory"));
        s.local.workingDirectory = "C:\\Missing";
        ValidationContext ctx;
        ctx.directoryExists = [](const std::string&) { return false; };
        QVERIFY(hasIssue(validate(s, ctx), "local.workingDirectory", Issue::Severity::Warning));
        QVERIFY(!hasErrors(validate(s, ctx)));
    }

    void environmentEntriesAreChecked() {
        auto s = localSession("a");
        s.local.environment = {{"GOOD", "1"}, {"NAME=BAD", "x"}};
        QVERIFY(hasIssue(validate(s), "local.environment[1]"));
        s.local.environment = {{"", "x"}};
        QVERIFY(hasErrors(validate(s)));
        s.local.environment = {{"Path", "a"}, {"PATH", "b"}};  // Windows names are case-insensitive
        QVERIFY(hasErrors(validate(s)));
        s.local.environment = {{"REMOVED", std::nullopt}, {"SET", std::string("v")}};
        QVERIFY(!hasErrors(validate(s)));
        s.local.environment = {{"X", std::string("a\0b", 3)}};
        QVERIFY(hasErrors(validate(s)));
    }

    void namesAreChecked() {
        auto s = sshSession("   ");
        QVERIFY(hasIssue(validate(s), "name"));
        s.name = std::string(256, 'x');
        QVERIFY(hasIssue(validate(s), "name"));
        s.name = "bad\x01name";
        QVERIFY(hasIssue(validate(s), "name"));
        s.name = "  ok  ";
        QVERIFY(!hasErrors(validate(s)));
        QCOMPARE(S(trimmed("  ok \t")), QString("ok"));
        QVERIFY(hasErrors(validateFolderName("")));
        QVERIFY(!hasErrors(validateFolderName("Production")));
    }

    void folderCycleDetectionIsPureAndComplete() {
        std::vector<Folder> f = {{"a", "A", std::nullopt}, {"b", "B", Id("a")}, {"c", "C", Id("b")}, {"x", "X", std::nullopt}};
        QVERIFY(wouldCreateCycle(f, "a", Id("a")));   // into itself
        QVERIFY(wouldCreateCycle(f, "a", Id("c")));   // into a descendant
        QVERIFY(wouldCreateCycle(f, "b", Id("c")));
        QVERIFY(!wouldCreateCycle(f, "c", Id("a")));  // up is fine
        QVERIFY(!wouldCreateCycle(f, "a", Id("x")));
        QVERIFY(!wouldCreateCycle(f, "c", std::nullopt));
        f[0].parentId = Id("c");                       // a loop that already exists in the data is never extended
        QVERIFY(wouldCreateCycle(f, "x", Id("a")));
    }

    void identifiersAreUuidV4() {
        std::set<Id> seen;
        for (int i = 0; i < 500; ++i) {
            const Id id = newId();
            QVERIFY(isValidId(id));
            QCOMPARE(id[14], '4');
            QVERIFY(seen.insert(id).second);
        }
        QVERIFY(!isValidId("not-a-uuid"));
        QVERIFY(!isValidId("0000000G-0000-4000-8000-000000000000"));
    }

    // ================================================================== sessions
    void createReadUpdateDeleteRoundTripsEveryField() {
        Rig r;
        SavedSession s = sshSession("Prod web");
        s.description = "Primary web server";
        s.ssh.port = 2222;
        s.ssh.auth = SshAuthMethod::PublicKey;
        s.ssh.privateKeyPath = "C:\\keys\\exists_id";
        s.ssh.hostKeyPolicy = KnownHostPolicy::Strict;
        s.ssh.terminalType = "xterm";
        s.ssh.connectTimeoutSeconds = 30;
        s.ssh.keepaliveEnabled = false;
        s.ssh.keepaliveIntervalSeconds = 45;
        s.ssh.keepaliveCountMax = 5;
        s.enabled = false;
        auto created = r.m().createSession(s);
        OK(created);
        const Id id = created.value().id;
        auto got = r.m().getSession(id);
        OK(got);
        const SavedSession& g = got.value();
        QCOMPARE(S(g.name), QString("Prod web"));
        QCOMPARE(S(g.description), QString("Primary web server"));
        QVERIFY(g.protocol == Protocol::Ssh);
        QCOMPARE(g.ssh.port, 2222);
        QVERIFY(g.ssh.auth == SshAuthMethod::PublicKey);
        QCOMPARE(S(g.ssh.privateKeyPath), QString("C:\\keys\\exists_id"));
        QVERIFY(g.ssh.hostKeyPolicy == KnownHostPolicy::Strict);
        QCOMPARE(S(g.ssh.terminalType), QString("xterm"));
        QCOMPARE(g.ssh.connectTimeoutSeconds, 30);
        QVERIFY(!g.ssh.keepaliveEnabled);
        QCOMPARE(g.ssh.keepaliveIntervalSeconds, 45);
        QCOMPARE(g.ssh.keepaliveCountMax, 5);
        QVERIFY(!g.enabled);
        QVERIFY(!g.credentialRef);

        SavedSession edit = g;
        edit.name = "Prod web 1";
        edit.ssh.host = "web1.example.com";
        edit.enabled = true;
        OK(r.m().updateSession(edit));
        auto after = r.m().getSession(id);
        QCOMPARE(S(after.value().name), QString("Prod web 1"));
        QCOMPARE(S(after.value().ssh.host), QString("web1.example.com"));
        QVERIFY(after.value().enabled);

        OK(r.m().deleteSession(id));
        FAILS(r.m().getSession(id), ErrorCode::NotFound);
        FAILS(r.m().deleteSession(id), ErrorCode::NotFound);
        FAILS(r.m().updateSession(edit), ErrorCode::NotFound);
    }

    void localSessionRoundTripsEnvironmentAndSurvivesProtocolChange() {
        Rig r;
        SavedSession s = localSession("Dev shell");
        s.local.shell = LocalShellKind::Custom;
        s.local.executable = "C:\\Tools\\custom.exe";
        s.local.workingDirMode = WorkingDirMode::Configured;
        s.local.workingDirectory = "C:\\Work\\exists";
        s.local.environment = {{"FOO", std::string("bar")}, {"GONE", std::nullopt}, {"Z", std::string("last")}};
        const Id id = r.add(s);
        QVERIFY(!id.empty());
        auto g = r.m().getSession(id).value();
        QVERIFY(g.local.shell == LocalShellKind::Custom);
        QCOMPARE(S(g.local.executable), QString("C:\\Tools\\custom.exe"));
        QVERIFY(g.local.workingDirMode == WorkingDirMode::Configured);
        QCOMPARE(S(g.local.workingDirectory), QString("C:\\Work\\exists"));
        QCOMPARE(g.local.environment.size(), std::size_t(3));
        QVERIFY(g.local.environment == s.local.environment);  // order and the "remove" marker are preserved

        g.protocol = Protocol::Ssh;  // the editor may switch the protocol
        g.ssh = sshSession("x").ssh;
        OK(r.m().updateSession(g));
        auto g2 = r.m().getSession(id).value();
        QVERIFY(g2.protocol == Protocol::Ssh);
        QVERIFY(g2.local.environment.empty());  // the old protocol's rows are gone
        QCOMPARE(S(g2.ssh.host), QString("server.example.com"));
    }

    // ======================================================== Phase 10: Telnet, serial, raw TCP
    void phase10SessionsRoundTripEveryField() {
        Rig r;
        SavedSession t;
        t.name = "router";
        t.protocol = Protocol::Telnet;
        t.telnet.host = "10.0.0.1";
        t.telnet.port = 2323;
        t.telnet.terminalType = "vt100";
        t.telnet.connectTimeoutSeconds = 7;
        t.telnet.reconnectMode = st::ssh::ReconnectMode::Ask;
        t.telnet.reconnectMaxAttempts = 5;
        t.telnet.logonActions = {{"login:", false, 5000, LogonSendKind::Text, "admin", true},
                                 {"[Pp]assword:", true, 5000, LogonSendKind::SavedSecret, "", true}};
        const Id tid = r.add(t);
        QVERIFY(!tid.empty());
        auto gt = r.m().getSession(tid).value();
        QVERIFY(gt.protocol == Protocol::Telnet);
        QCOMPARE(S(gt.telnet.host), QString("10.0.0.1"));
        QCOMPARE(gt.telnet.port, 2323);
        QCOMPARE(S(gt.telnet.terminalType), QString("vt100"));
        QCOMPARE(gt.telnet.connectTimeoutSeconds, 7);
        QVERIFY(gt.telnet.reconnectMode == st::ssh::ReconnectMode::Ask);
        QCOMPARE(gt.telnet.reconnectMaxAttempts, 5);
        QVERIFY(gt.telnet.logonActions == t.telnet.logonActions);
        QVERIFY(logonActionsOf(gt) == t.telnet.logonActions);
        QVERIFY(reconnectPolicyOf(gt)->mode == st::ssh::ReconnectMode::Ask);

        SavedSession c;
        c.name = "console";
        c.protocol = Protocol::Serial;
        c.serial.port = "COM7";
        c.serial.baudRate = 115200;
        c.serial.dataBits = 7;
        c.serial.parity = SerialParity::Even;
        c.serial.stopBits = SerialStopBits::Two;
        c.serial.flowControl = SerialFlowControl::RtsCts;
        c.serial.dtr = false;
        c.serial.rts = false;
        c.serial.localEcho = true;
        c.serial.sendNewline = NewlineMode::CrLf;
        c.serial.receiveLfAsCrLf = true;
        c.serial.reconnectMode = st::ssh::ReconnectMode::Automatic;
        const Id cid = r.add(c);
        QVERIFY(!cid.empty());
        r.reopen();  // from the database, not a cache
        auto gc = r.m().getSession(cid).value();
        QCOMPARE(S(gc.serial.port), QString("COM7"));
        QCOMPARE(gc.serial.baudRate, 115200);
        QCOMPARE(gc.serial.dataBits, 7);
        QVERIFY(gc.serial.parity == SerialParity::Even);
        QVERIFY(gc.serial.stopBits == SerialStopBits::Two);
        QVERIFY(gc.serial.flowControl == SerialFlowControl::RtsCts);
        QVERIFY(!gc.serial.dtr && !gc.serial.rts && gc.serial.localEcho && gc.serial.receiveLfAsCrLf);
        QVERIFY(gc.serial.sendNewline == NewlineMode::CrLf);
        QVERIFY(gc.serial.reconnectMode == st::ssh::ReconnectMode::Automatic);
        QCOMPARE(QString::fromStdString(endpointOf(gc)), QString("COM7 115200 7E2"));

        SavedSession w;
        w.name = "device";
        w.protocol = Protocol::RawTcp;
        w.raw.host = "::1";
        w.raw.port = 4001;
        w.raw.localEcho = true;
        w.raw.sendNewline = NewlineMode::Lf;
        const Id wid = r.add(w);
        auto gw = r.m().getSession(wid).value();
        QCOMPARE(gw.raw.port, 4001);
        QVERIFY(gw.raw.localEcho && gw.raw.sendNewline == NewlineMode::Lf);
        QCOMPARE(QString::fromStdString(endpointOf(gw)), QString("[::1]:4001"));
        QVERIFY(isUnencrypted(Protocol::Telnet) && isUnencrypted(Protocol::RawTcp) && !isUnencrypted(Protocol::Serial));

        // Changing the protocol replaces the protocol rows and keeps the logon actions with the new protocol.
        gt.protocol = Protocol::RawTcp;
        gt.raw.host = "10.0.0.1";
        gt.raw.port = 23;
        gt.raw.logonActions = gt.telnet.logonActions;
        OK(r.m().updateSession(gt));
        auto changed = r.m().getSession(tid).value();
        QVERIFY(changed.protocol == Protocol::RawTcp);
        QVERIFY(changed.telnet.host.empty());
        QCOMPARE(changed.raw.logonActions.size(), std::size_t(2));
    }

    void phase10SettingsAreValidated() {
        auto issuesOf = [](const SavedSession& s) { return validate(s); };
        SavedSession t;
        t.name = "t";
        t.protocol = Protocol::Telnet;
        QVERIFY(hasIssue(issuesOf(t), "telnet.host"));
        t.telnet.host = "bad host!";
        QVERIFY(hasIssue(issuesOf(t), "telnet.host"));
        t.telnet.host = "router.lan";
        t.telnet.port = 0;
        QVERIFY(hasIssue(issuesOf(t), "telnet.port"));
        t.telnet.port = 23;
        QVERIFY(!hasErrors(issuesOf(t)));
        // A saved-secret step over Telnet is allowed but warned about (clear text), besides "no secret saved".
        t.telnet.logonActions = {{"Password:", false, 5000, LogonSendKind::SavedSecret, "", true}};
        const auto issues = issuesOf(t);
        QVERIFY(!hasErrors(issues));
        QVERIFY(std::any_of(issues.begin(), issues.end(), [](const Issue& i) {
            return i.severity == Issue::Severity::Warning && i.message.find("unencrypted Telnet") != std::string::npos;
        }));

        SavedSession c;
        c.name = "c";
        c.protocol = Protocol::Serial;
        for (const char* bad : {"", "COM0", "COM257", "LPT1", "\\\\.\\COM3", "COM3:", "COM1a", "NUL", "\\\\.\\PhysicalDrive0", "COM 3"}) {
            c.serial.port = bad;
            QVERIFY2(hasIssue(issuesOf(c), "serial.port"), bad);
        }
        for (const char* good : {"COM1", "com3", "COM256"}) {
            c.serial.port = good;
            QVERIFY2(!hasIssue(issuesOf(c), "serial.port"), good);
        }
        c.serial.baudRate = 10;
        QVERIFY(hasIssue(issuesOf(c), "serial.baudRate"));
        c.serial.baudRate = 9600;
        c.serial.dataBits = 9;
        QVERIFY(hasIssue(issuesOf(c), "serial.dataBits"));
        c.serial.dataBits = 8;
        c.serial.stopBits = SerialStopBits::OnePointFive;
        QVERIFY(hasIssue(issuesOf(c), "serial.stopBits"));
        c.serial.dataBits = 5;
        QVERIFY(!hasIssue(issuesOf(c), "serial.stopBits"));
        c.serial.stopBits = SerialStopBits::Two;
        QVERIFY(hasIssue(issuesOf(c), "serial.stopBits"));

        SavedSession w;
        w.name = "w";
        w.protocol = Protocol::RawTcp;
        w.raw.host = "h";
        QVERIFY(hasIssue(issuesOf(w), "raw.port"));  // no default port for raw TCP
        w.raw.port = 7;
        w.raw.reconnectMaxAttempts = 0;
        QVERIFY(hasIssue(issuesOf(w), "raw.reconnectMaxAttempts"));
    }

    // Telnet, raw TCP and serial sessions may hold a password, used only by "saved secret" logon steps. It is never
    // loaded into the launch plan, and it does not survive a change of protocol.
    void phase10SecretsStayInTheStoreAndDoNotFollowAProtocolChange() {
        Rig r;
        SavedSession t;
        t.name = "t";
        t.protocol = Protocol::Telnet;
        t.telnet.host = "router";
        const Id id = r.add(t);
        OK(r.m().setSecret(id, SecureString("router-pw")));
        QVERIFY(r.m().secretState(id).value() == SecretState::Present);
        SessionLauncher launcher(r.m(), fakeMachine());
        auto plan = launcher.prepare(id);
        OK(plan);
        QVERIFY(plan.value().telnet.has_value());
        QVERIFY(plan.value().password.empty() && plan.value().passphrase.empty());
        QCOMPARE(int(plan.value().telnet->endpoint.port), 23);
        auto edit = r.m().getSession(id).value();
        edit.protocol = Protocol::Ssh;
        edit.ssh = sshSession("x").ssh;  // Password authentication: same credential kind, different protocol
        OK(r.m().updateSession(edit));
        QVERIFY(!r.m().getSession(id).value().credentialRef);
        QCOMPARE(r.store->size(), std::size_t(0));
    }

    void timestampsFollowTheClock() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        auto created = r.m().getSession(id).value();
        QCOMPARE(created.createdAt, created.modifiedAt);
        QVERIFY(!created.lastUsedAt);
        auto edit = created;
        edit.description = "changed";
        OK(r.m().updateSession(edit));
        auto updated = r.m().getSession(id).value();
        QCOMPARE(updated.createdAt, created.createdAt);  // never changes
        QVERIFY(updated.modifiedAt > created.modifiedAt);
        OK(r.m().recordLastUsed(id));
        auto used = r.m().getSession(id).value();
        QVERIFY(used.lastUsedAt.has_value());
        QCOMPARE(used.modifiedAt, updated.modifiedAt);   // using a session is not editing it
        FAILS(r.m().recordLastUsed(newId()), ErrorCode::NotFound);
    }

    void invalidSessionsCannotBePersisted() {
        Rig r;
        auto bad = sshSession("bad");
        bad.ssh.host = "not a host!";
        bad.ssh.port = 0;
        auto res = r.m().createSession(bad);
        FAILS(res, ErrorCode::Validation);
        QVERIFY(res.error().issues.size() >= 2);
        QCOMPARE(r.m().listSessions().value().size(), std::size_t(0));
        const Id id = r.add(sshSession("good"));
        auto edit = r.m().getSession(id).value();
        edit.ssh.host = "";
        FAILS(r.m().updateSession(edit), ErrorCode::Validation);
        QCOMPARE(S(r.m().getSession(id).value().ssh.host), QString("server.example.com"));  // unchanged
    }

    void namesAreUniquePerFolderCaseInsensitively() {
        Rig r;
        const Id a = r.folder("A"), b = r.folder("B");
        const Id s1 = r.add(sshSession("Server", a));
        QVERIFY(!s1.empty());
        FAILS(r.m().createSession(sshSession("SERVER", a)), ErrorCode::Duplicate);
        FAILS(r.m().createSession(sshSession("  server  ", a)), ErrorCode::Duplicate);  // names are trimmed first
        const Id s2 = r.add(sshSession("Server", b));  // another folder: fine
        QVERIFY(!s2.empty());
        const Id root = r.add(sshSession("Server"));  // root: fine
        QVERIFY(!root.empty());
        FAILS(r.m().createSession(sshSession("server")), ErrorCode::Duplicate);
        // rename into a clash
        const Id other = r.add(sshSession("Other", a));
        auto edit = r.m().getSession(other).value();
        edit.name = "SERVER";
        FAILS(r.m().updateSession(edit), ErrorCode::Duplicate);
        // renaming to its own name with a different case is not a clash
        edit.name = "OTHER";
        OK(r.m().updateSession(edit));
        // moving into a clash
        FAILS(r.m().moveSession(s2, a), ErrorCode::Duplicate);
        QCOMPARE(S(r.m().getSession(s2).value().folderId.value()), S(b));  // unchanged
    }

    void duplicateCreatesAnIndependentCopy() {
        Rig r;
        const Id f = r.folder("F");
        SavedSession s = localSession("Shell", f);
        s.local.environment = {{"A", std::string("1")}};
        const Id id = r.add(s);
        OK(r.m().recordLastUsed(id));
        auto c1 = r.m().duplicateSession(id);
        OK(c1);
        QVERIFY(c1.value().id != id);
        QCOMPARE(S(c1.value().name), QString("Shell (copy)"));
        QVERIFY(c1.value().folderId == std::optional<Id>(f));
        QVERIFY(!c1.value().lastUsedAt);
        QVERIFY(!c1.value().favorite);
        QVERIFY(c1.value().local.environment == s.local.environment);
        auto c2 = r.m().duplicateSession(id);
        QCOMPARE(S(c2.value().name), QString("Shell (copy 2)"));
        auto c3 = r.m().duplicateSession(c1.value().id);
        QCOMPARE(S(c3.value().name), QString("Shell (copy) (copy)"));
        FAILS(r.m().duplicateSession(newId()), ErrorCode::NotFound);
        // editing the copy does not touch the original
        auto edit = c1.value();
        edit.local.environment.clear();
        OK(r.m().updateSession(edit));
        QCOMPARE(r.m().getSession(id).value().local.environment.size(), std::size_t(1));
    }

    void favoritePersistsAndDuplicateStartsUnfavorited() {
        Rig r;
        SavedSession saved = localSession("Pinned");
        saved.favorite = true;
        const Id id = r.add(saved);
        QVERIFY(r.m().getSession(id).value().favorite);
        auto copy = r.m().duplicateSession(id);
        OK(copy);
        QVERIFY(!copy.value().favorite);
        QVERIFY(r.m().getSession(id).value().favorite);
    }

    void orderingAndMovingSessions() {
        Rig r;
        const Id f = r.folder("F");
        const Id s1 = r.add(sshSession("zeta"));
        const Id s2 = r.add(sshSession("alpha"));
        const Id s3 = r.add(sshSession("middle"));
        auto all = r.m().listSessions().value();
        // creation order wins over alphabetical order (sort_order), like a hand-arranged list
        QCOMPARE(S(all[0].id), S(s1));
        QCOMPARE(S(all[1].id), S(s2));
        QCOMPARE(S(all[2].id), S(s3));
        QVERIFY(all[0].sortOrder < all[1].sortOrder && all[1].sortOrder < all[2].sortOrder);
        OK(r.m().moveSession(s1, f));
        QVERIFY(r.m().getSession(s1).value().folderId == std::optional<Id>(f));
        OK(r.m().moveSession(s2, f));
        QVERIFY(r.m().getSession(s2).value().sortOrder > r.m().getSession(s1).value().sortOrder);  // appended
        OK(r.m().moveSession(s1, std::nullopt));  // back to the root
        QVERIFY(!r.m().getSession(s1).value().folderId);
        FAILS(r.m().moveSession(s1, newId()), ErrorCode::NotFound);
        FAILS(r.m().moveSession(newId(), f), ErrorCode::NotFound);
        OK(r.m().moveSession(s1, std::nullopt));  // moving to where it already is succeeds quietly
    }

    void aSessionCannotBeCreatedInsideAFolderThatIsGone() {
        Rig r;
        const Id f = r.folder("F");
        OK(r.m().deleteFolder(f, FolderDeleteMode::DeleteContents));
        FAILS(r.m().createSession(sshSession("x", f)), ErrorCode::NotFound);
        FAILS(r.m().createFolder("child", f), ErrorCode::NotFound);
    }

    void credentialReferencesCannotBeInjectedThroughSessionData() {
        Rig r;
        SavedSession s = sshSession("a");
        s.credentialRef = newId();  // a caller must not be able to attach a reference directly
        const Id id = r.add(s);
        QVERIFY(!r.m().getSession(id).value().credentialRef);
        auto edit = r.m().getSession(id).value();
        edit.credentialRef = newId();
        OK(r.m().updateSession(edit));
        QVERIFY(!r.m().getSession(id).value().credentialRef);
    }

    void dataSurvivesRestart() {
        Rig r;
        const Id f = r.folder("Prod");
        const Id child = r.folder("Web", f);
        const Id id = r.add(sshSession("srv", child));
        r.reopen();
        QCOMPARE(r.m().listFolders().value().size(), std::size_t(2));
        QCOMPARE(S(r.m().getSession(id).value().name), QString("srv"));
        QCOMPARE(r.m().schemaVersion(), static_cast<int>(st::sessions::sessionMigrations().size()));
        QCOMPARE(S(r.m().journalMode()), QString("wal"));
    }

    void observersAreToldAboutCommittedChangesOnly() {
        Rig r;
        std::map<Change::Kind, int> counts;
        const int token = r.m().addObserver([&](const Change& c) { ++counts[c.kind]; });
        const Id id = r.add(sshSession("a"));
        QCOMPARE(counts[Change::Kind::Sessions], 1);
        (void)r.m().createSession(sshSession("a"));  // rejected: duplicate
        QCOMPARE(counts[Change::Kind::Sessions], 1);
        (void)r.folder("F");
        QCOMPARE(counts[Change::Kind::Folders], 1);
        OK(r.m().deleteSession(id));
        QCOMPARE(counts[Change::Kind::Sessions], 2);
        r.m().removeObserver(token);
        (void)r.add(sshSession("b"));
        QCOMPARE(counts[Change::Kind::Sessions], 2);
    }

    void findSessionsByIdOrName() {
        Rig r;
        const Id f = r.folder("F");
        const Id a = r.add(sshSession("Alpha"));
        (void)r.add(sshSession("Alpha", f));
        QCOMPARE(r.m().findSessions(a).value().size(), std::size_t(1));      // by id
        QCOMPARE(r.m().findSessions("alpha").value().size(), std::size_t(2));  // by name: ambiguous across folders
        QCOMPARE(r.m().findSessions("nothing").value().size(), std::size_t(0));
    }

    // ==================================================================== folders
    void nestedFoldersMoveAndCannotFormCycles() {
        Rig r;
        const Id a = r.folder("A");
        const Id b = r.folder("B", a);
        const Id c = r.folder("C", b);
        const Id x = r.folder("X");
        FAILS(r.m().moveFolder(a, a), ErrorCode::Cycle);
        FAILS(r.m().moveFolder(a, c), ErrorCode::Cycle);
        FAILS(r.m().moveFolder(a, b), ErrorCode::Cycle);
        OK(r.m().moveFolder(c, a));         // up
        OK(r.m().moveFolder(a, x));         // a whole subtree
        auto folders = r.m().listFolders().value();
        std::map<Id, std::optional<Id>> parent;
        for (auto& f : folders) parent[f.id] = f.parentId;
        QVERIFY(parent[a] == std::optional<Id>(x));
        QVERIFY(parent[b] == std::optional<Id>(a));
        QVERIFY(parent[c] == std::optional<Id>(a));
        FAILS(r.m().moveFolder(a, newId()), ErrorCode::NotFound);
        FAILS(r.m().moveFolder(newId(), x), ErrorCode::NotFound);
        OK(r.m().moveFolder(a, std::nullopt));
    }

    void folderNamesAreValidatedAndUniquePerParent() {
        Rig r;
        const Id a = r.folder("A");
        FAILS(r.m().createFolder("a", std::nullopt), ErrorCode::Duplicate);
        FAILS(r.m().createFolder("  ", std::nullopt), ErrorCode::Validation);
        OK(r.m().createFolder("A", a));  // same name one level down
        const Id b = r.folder("B");
        FAILS(r.m().renameFolder(b, "A"), ErrorCode::Duplicate);
        OK(r.m().renameFolder(b, "Renamed"));
        OK(r.m().renameFolder(b, "RENAMED"));  // own name, different case
        FAILS(r.m().renameFolder(b, ""), ErrorCode::Validation);
        FAILS(r.m().renameFolder(newId(), "x"), ErrorCode::NotFound);
        const Id c = r.folder("C");
        const Id a2 = r.folder("A", c);
        FAILS(r.m().moveFolder(a2, std::nullopt), ErrorCode::Duplicate);  // root already has "A"
    }

    void deletingAFolderCanMoveItsContentsUp() {
        Rig r;
        const Id a = r.folder("A");
        const Id b = r.folder("B", a);
        const Id s1 = r.add(sshSession("in A", a));
        const Id s2 = r.add(sshSession("in B", b));
        OK(r.m().deleteFolder(a, FolderDeleteMode::MoveContentsToParent));
        QCOMPARE(r.m().listFolders().value().size(), std::size_t(1));
        QVERIFY(!r.m().listFolders().value()[0].parentId);                   // B is now at the root
        QVERIFY(!r.m().getSession(s1).value().folderId);                     // reassigned to the root
        QVERIFY(r.m().getSession(s2).value().folderId == std::optional<Id>(b));  // deeper content untouched
    }

    void movingContentsUpIsRefusedWhenNamesWouldCollide() {
        Rig r;
        const Id a = r.folder("A");
        (void)r.add(sshSession("same"));
        const Id inA = r.add(sshSession("same", a));
        FAILS(r.m().deleteFolder(a, FolderDeleteMode::MoveContentsToParent), ErrorCode::Duplicate);
        // nothing changed
        QCOMPARE(r.m().listFolders().value().size(), std::size_t(1));
        QCOMPARE(S(r.m().listFolders().value()[0].name), QString("A"));
        QVERIFY(r.m().getSession(inA).value().folderId == std::optional<Id>(a));
    }

    void aFolderContainingAFolderOfTheSameNameCanBeUnwrapped() {
        Rig r;
        const Id outer = r.folder("Same");
        (void)r.folder("Same", outer);
        OK(r.m().deleteFolder(outer, FolderDeleteMode::MoveContentsToParent));
        QCOMPARE(r.m().listFolders().value().size(), std::size_t(1));
        QCOMPARE(S(r.m().listFolders().value()[0].name), QString("Same"));
    }

    void deletingAFolderWithContentsRemovesTheWholeSubtreeAndItsSecrets() {
        Rig r;
        const Id a = r.folder("A");
        const Id b = r.folder("B", a);
        const Id s1 = r.add(sshSession("one", a));
        const Id s2 = r.add(sshSession("two", b));
        const Id keep = r.add(sshSession("keep"));
        OK(r.m().setSecret(s1, SecureString("pw1")));
        OK(r.m().setSecret(s2, SecureString("pw2")));
        OK(r.m().setSecret(keep, SecureString("pw3")));
        QCOMPARE(r.store->size(), std::size_t(3));
        OK(r.m().deleteFolder(a, FolderDeleteMode::DeleteContents));
        QCOMPARE(r.m().listFolders().value().size(), std::size_t(0));
        QCOMPARE(r.m().listSessions().value().size(), std::size_t(1));
        QCOMPARE(r.store->size(), std::size_t(1));  // only the surviving session's secret remains
        FAILS(r.m().deleteFolder(a, FolderDeleteMode::DeleteContents), ErrorCode::NotFound);
    }

    // ==================================================================== profiles
    void theDefaultProfileExistsAndCannotBeDeleted() {
        Rig r;
        auto profiles = r.m().listProfiles().value();
        QCOMPARE(profiles.size(), std::size_t(1));
        QCOMPARE(S(profiles[0].id), QString(kDefaultProfileId));
        QCOMPARE(S(profiles[0].name), QString("Default"));
        FAILS(r.m().deleteProfile(kDefaultProfileId), ErrorCode::InUse);
        QCOMPARE(S(r.m().applicationSettings().value().defaultProfileId), QString(kDefaultProfileId));
    }

    void profilesAreCreatedUpdatedAndDeleted() {
        Rig r;
        TerminalProfile p;
        p.name = "Big";
        p.fontFamily = "Consolas";
        p.fontPointSize = 14;
        p.scrollbackLines = 500000;
        p.copyOnSelect = true;
        p.colorScheme = ColorScheme::Light;
        auto created = r.m().createProfile(p);
        OK(created);
        auto got = r.m().getProfile(created.value().id).value();
        QCOMPARE(S(got.fontFamily), QString("Consolas"));
        QCOMPARE(got.fontPointSize, 14.0);
        QCOMPARE(got.scrollbackLines, std::int64_t(500000));
        QVERIFY(got.copyOnSelect);
        QVERIFY(got.colorScheme == ColorScheme::Light);
        got.name = "Bigger";
        got.fontPointSize = 16;
        OK(r.m().updateProfile(got));
        QCOMPARE(r.m().getProfile(got.id).value().fontPointSize, 16.0);
    }

    // Phase 8b (migration 6): every new profile setting round-trips through SQLite.
    void extendedProfileSettingsRoundTrip() {
        Rig r;
        TerminalProfile p;
        p.name = "Everything";
        p.colorScheme = ColorScheme::Custom;
        CustomPalette colors{};
        for (std::size_t i = 0; i < colors.size(); ++i) colors[i] = static_cast<std::uint32_t>(0x010203 * (i + 1));
        p.customPalette = formatCustomPalette(colors);
        p.cursorShape = CursorShape::Underline;
        p.cursorBlink = false;
        p.bell = BellMode::Audible;
        p.terminalType = "vt220";
        p.logAutoStart = true;
        p.logFormat = LogFormat::PlainText;
        p.logTimestamps = true;
        p.logDirectory = "D:\\logs\\ops";
        p.logFileTemplate = "%H-%Y%M%D.txt";
        auto created = r.m().createProfile(p);
        OK(created);
        const auto got = r.m().getProfile(created.value().id).value();
        QVERIFY(got.colorScheme == ColorScheme::Custom);
        QCOMPARE(parseCustomPalette(got.customPalette).value(), colors);
        QVERIFY(got.cursorShape == CursorShape::Underline);
        QVERIFY(!got.cursorBlink);
        QVERIFY(got.bell == BellMode::Audible);
        QCOMPARE(S(got.terminalType), QString("vt220"));
        QVERIFY(got.logAutoStart);
        QVERIFY(got.logFormat == LogFormat::PlainText);
        QVERIFY(got.logTimestamps);
        QCOMPARE(S(got.logDirectory), QString("D:\\logs\\ops"));
        QCOMPARE(S(got.logFileTemplate), QString("%H-%Y%M%D.txt"));
        for (ColorScheme s : {ColorScheme::Dark, ColorScheme::Light, ColorScheme::SolarizedDark, ColorScheme::SolarizedLight,
                              ColorScheme::HighContrast}) {
            TerminalProfile edit = got;
            edit.colorScheme = s;
            OK(r.m().updateProfile(edit));
            QVERIFY(r.m().getProfile(got.id).value().colorScheme == s);
            QCOMPARE(r.m().getProfile(got.id).value().customPalette, got.customPalette);  // kept for switching back
        }
    }

    void extendedProfileSettingsAreValidated() {
        Rig r;
        TerminalProfile p;
        p.name = "bad";
        p.colorScheme = ColorScheme::Custom;  // custom without a palette
        FAILS(r.m().createProfile(p), ErrorCode::Validation);
        p.customPalette = "#000000,#ffffff";  // too short
        FAILS(r.m().createProfile(p), ErrorCode::Validation);
        p.customPalette.clear();
        p.colorScheme = ColorScheme::Dark;
        p.terminalType = "linux";  // the engine does not claim to be a Linux console
        FAILS(r.m().createProfile(p), ErrorCode::Validation);
        p.terminalType = "xterm";
        for (const char* bad : {"", "..\\evil.log", "logs/%S.log", "C:%S.log", "a|b.log", "x?.log"}) {
            p.logFileTemplate = bad;
            FAILS(r.m().createProfile(p), ErrorCode::Validation);
        }
        p.logFileTemplate = "%S.log";
        OK(r.m().createProfile(p));
        QVERIFY(!parseCustomPalette("#00000g" + std::string(",#000000").append(std::string(18 * 8, 'x'))));
        QVERIFY(parseCustomPalette(formatCustomPalette(CustomPalette{})).has_value());
    }

    void profileValidationAndNameClashes() {
        Rig r;
        TerminalProfile p;
        p.name = "a";
        p.fontPointSize = 2;
        FAILS(r.m().createProfile(p), ErrorCode::Validation);
        p.fontPointSize = 12;
        p.scrollbackLines = -1;
        FAILS(r.m().createProfile(p), ErrorCode::Validation);
        p.scrollbackLines = 100;
        OK(r.m().createProfile(p));
        p.name = "A";
        FAILS(r.m().createProfile(p), ErrorCode::Duplicate);
        p.name = "default";
        FAILS(r.m().createProfile(p), ErrorCode::Duplicate);
    }

    void deletingAProfileFallsBackToTheDefaultForItsSessions() {
        Rig r;
        TerminalProfile p;
        p.name = "Mine";
        const Id pid = r.m().createProfile(p).value().id;
        SavedSession s = sshSession("a");
        s.profileId = pid;
        const Id id = r.add(s);
        QCOMPARE(S(r.m().profileFor(r.m().getSession(id).value()).value().name), QString("Mine"));
        OK(r.m().deleteProfile(pid));
        auto after = r.m().getSession(id).value();
        QVERIFY(!after.profileId);
        QCOMPARE(S(r.m().profileFor(after).value().id), QString(kDefaultProfileId));
        FAILS(r.m().deleteProfile(pid), ErrorCode::NotFound);
        SavedSession bad = sshSession("b");
        bad.profileId = newId();
        FAILS(r.m().createSession(bad), ErrorCode::NotFound);
    }

    void applicationSettingsRoundTripAndAreValidated() {
        Rig r;
        auto s = r.m().applicationSettings().value();
        QCOMPARE(S(s.defaultProfileId), QString(kDefaultProfileId));
        QVERIFY(s.defaultLocalShell == LocalShellKind::Default);
        QVERIFY(s.openLocalShellAtStartup);
        TerminalProfile p;
        p.name = "Other";
        const Id pid = r.m().createProfile(p).value().id;
        s.defaultProfileId = pid;
        s.defaultLocalShell = LocalShellKind::Cmd;
        s.openLocalShellAtStartup = false;
        OK(r.m().updateApplicationSettings(s));
        r.reopen();
        auto back = r.m().applicationSettings().value();
        QCOMPARE(S(back.defaultProfileId), S(pid));
        QVERIFY(back.defaultLocalShell == LocalShellKind::Cmd);
        QVERIFY(!back.openLocalShellAtStartup);
        FAILS(r.m().deleteProfile(pid), ErrorCode::InUse);  // it is now the default
        back.defaultProfileId = newId();
        FAILS(r.m().updateApplicationSettings(back), ErrorCode::NotFound);
        back = r.m().applicationSettings().value();
        back.defaultLocalShell = LocalShellKind::Custom;
        FAILS(r.m().updateApplicationSettings(back), ErrorCode::Validation);
    }

    // ================================================================= credentials
    void aSecretIsStoredOutsideTheDatabaseUnderAnOpaqueReference() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        QVERIFY(r.m().secretState(id).value() == SecretState::None);
        OK(r.m().setSecret(id, SecureString("Tr0ub4dor&3")));
        auto s = r.m().getSession(id).value();
        QVERIFY(s.credentialRef.has_value());
        QVERIFY(isValidId(*s.credentialRef));
        QVERIFY(r.m().secretState(id).value() == SecretState::Present);
        QVERIFY(r.store->contains(r.key(*s.credentialRef)));
        auto loaded = r.m().loadSecret(id);
        OK(loaded);
        QVERIFY(loaded.value().state == SecretState::Present);
        QVERIFY(loaded.value().secret.has_value());
        QCOMPARE(S(std::string(loaded.value().secret->view())), QString("Tr0ub4dor&3"));
    }

    void overwritingKeepsOneReferenceAndReplacesTheValue() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        OK(r.m().setSecret(id, SecureString("first")));
        const auto ref = *r.m().getSession(id).value().credentialRef;
        OK(r.m().setSecret(id, SecureString("second")));
        QCOMPARE(S(*r.m().getSession(id).value().credentialRef), S(ref));
        QCOMPARE(r.store->size(), std::size_t(1));
        QCOMPARE(S(std::string(r.m().loadSecret(id).value().secret->view())), QString("second"));
        FAILS(r.m().setSecret(id, SecureString("")), ErrorCode::Validation);
        QCOMPARE(S(std::string(r.m().loadSecret(id).value().secret->view())), QString("second"));
    }

    void clearingRemovesTheSecretAndTheReference() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        OK(r.m().setSecret(id, SecureString("pw")));
        OK(r.m().clearSecret(id));
        QVERIFY(!r.m().getSession(id).value().credentialRef);
        QCOMPARE(r.store->size(), std::size_t(0));
        QVERIFY(r.m().secretState(id).value() == SecretState::None);
        OK(r.m().clearSecret(id));  // nothing to clear: not an error
    }

    void onlyAuthenticationMethodsThatNeedASecretCanHoldOne() {
        Rig r;
        auto kbd = sshSession("kbd");
        kbd.ssh.auth = SshAuthMethod::KeyboardInteractive;
        const Id k = r.add(kbd);
        FAILS(r.m().setSecret(k, SecureString("x")), ErrorCode::Validation);
        QVERIFY(r.m().secretState(k).value() == SecretState::NotApplicable);
        const Id l = r.add(localSession("local"));
        FAILS(r.m().setSecret(l, SecureString("x")), ErrorCode::Validation);
        FAILS(r.m().setSecret(newId(), SecureString("x")), ErrorCode::NotFound);
        QCOMPARE(r.store->size(), std::size_t(0));
    }

    void changingTheAuthenticationRoleDropsTheStaleSecret() {
        Rig r;
        const Id id = r.add(sshSession("a"));  // Password
        OK(r.m().setSecret(id, SecureString("pw")));
        auto edit = r.m().getSession(id).value();
        edit.ssh.host = "other.example.com";  // unrelated change keeps the secret
        OK(r.m().updateSession(edit));
        QCOMPARE(r.store->size(), std::size_t(1));
        edit = r.m().getSession(id).value();
        edit.ssh.auth = SshAuthMethod::PublicKey;  // a password is not a key passphrase
        edit.ssh.privateKeyPath = "C:\\keys\\exists_id";
        OK(r.m().updateSession(edit));
        QVERIFY(!r.m().getSession(id).value().credentialRef);
        QCOMPARE(r.store->size(), std::size_t(0));
        OK(r.m().setSecret(id, SecureString("passphrase")));  // now saved as a passphrase
        edit = r.m().getSession(id).value();
        edit.protocol = Protocol::LocalShell;                  // no secret applies to a local shell
        OK(r.m().updateSession(edit));
        QCOMPARE(r.store->size(), std::size_t(0));
    }

    void deletingASessionDeletesItsSecret() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        OK(r.m().setSecret(id, SecureString("pw")));
        OK(r.m().deleteSession(id));
        QCOMPARE(r.store->size(), std::size_t(0));
    }

    void aSharedCredentialSurvivesUntilItsLastSessionIsDeleted() {
        Rig r;
        const Id a = r.add(sshSession("a"));
        const Id b = r.add(sshSession("b"));
        OK(r.m().setSecret(a, SecureString("shared")));
        const auto ref = *r.m().getSession(a).value().credentialRef;
        {  // simulate a future feature that lets two sessions share one credential
            auto raw = st::storage::Database::open(r.dbPath());
            auto st = raw->prepare("UPDATE sessions SET credential_ref = ?1 WHERE id = ?2");
            st.bind(1, ref).bind(2, b);
            st.run();
        }
        OK(r.m().deleteSession(a));
        QCOMPARE(r.store->size(), std::size_t(1));  // b still needs it
        QCOMPARE(S(std::string(r.m().loadSecret(b).value().secret->view())), QString("shared"));
        OK(r.m().clearSecret(b));
        QCOMPARE(r.store->size(), std::size_t(0));
    }

    void duplicatingASessionCopiesTheSecretToItsOwnReference() {
        Rig r;
        const Id a = r.add(sshSession("a"));
        OK(r.m().setSecret(a, SecureString("pw")));
        auto copy = r.m().duplicateSession(a);
        OK(copy);
        QVERIFY(copy.value().credentialRef.has_value());
        QVERIFY(*copy.value().credentialRef != *r.m().getSession(a).value().credentialRef);
        QCOMPARE(r.store->size(), std::size_t(2));
        OK(r.m().setSecret(copy.value().id, SecureString("changed")));
        QCOMPARE(S(std::string(r.m().loadSecret(a).value().secret->view())), QString("pw"));  // the original is unaffected
    }

    void aMissingSecretIsReportedNotFatal() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        OK(r.m().setSecret(id, SecureString("pw")));
        const auto ref = *r.m().getSession(id).value().credentialRef;
        QCOMPARE(int(r.store->remove(r.key(ref))), int(CredentialStatus::Ok));  // deleted behind our back (Credential Manager UI, profile reset)
        QVERIFY(r.m().secretState(id).value() == SecretState::Missing);
        auto loaded = r.m().loadSecret(id);
        OK(loaded);
        QVERIFY(loaded.value().state == SecretState::Missing);
        QVERIFY(!loaded.value().secret.has_value());
        auto report = r.m().reconcileCredentials();
        OK(report);
        QCOMPARE(report.value().sessionsWithMissingSecret.size(), std::size_t(1));
        // the session is still fully usable; saving a new secret repairs it
        OK(r.m().setSecret(id, SecureString("new")));
        QVERIFY(r.m().secretState(id).value() == SecretState::Present);
    }

    void aUnavailableStoreNeverBreaksSessionAccess() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        OK(r.m().setSecret(id, SecureString("pw")));
        r.store->failWith(CredentialStatus::Unavailable);
        auto loaded = r.m().loadSecret(id);
        OK(loaded);
        QVERIFY(loaded.value().state == SecretState::StoreUnavailable);
        QVERIFY(r.m().secretState(id).value() == SecretState::StoreUnavailable);
        OK(r.m().getSession(id));
        r.store->failWith(CredentialStatus::Ok);
        QVERIFY(r.m().secretState(id).value() == SecretState::Present);
    }

    void aRefusedSecretLeavesNoDanglingReference() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        r.store->failWith(CredentialStatus::AccessDenied);
        FAILS(r.m().setSecret(id, SecureString("pw")), ErrorCode::Credential);
        QVERIFY(!r.m().getSession(id).value().credentialRef);  // compensated
        auto raw = st::storage::Database::open(r.dbPath());
        QCOMPARE(raw->queryInt("SELECT count(*) FROM credentials").value_or(-1), std::int64_t(0));
    }

    void aReferenceToANonexistentCredentialRecordIsRejectedByTheDatabase() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        auto raw = st::storage::Database::open(r.dbPath());
        try {
            auto st = raw->prepare("UPDATE sessions SET credential_ref = ?1 WHERE id = ?2");
            st.bind(1, newId()).bind(2, id);
            st.run();
            QFAIL("the foreign key must reject an unknown credential reference");
        } catch (const st::storage::StorageError& e) {
            QCOMPARE(int(e.kind()), int(st::storage::ErrorKind::Constraint));
        }
    }

    void reconciliationRemovesOrphansOnBothSidesAndLeavesOtherEntriesAlone() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        OK(r.m().setSecret(id, SecureString("pw")));
        // (1) a secret in the store that no record points to
        const Id strayAccount = newId();
        QCOMPARE(int(r.store->store(r.key(strayAccount), SecureString("stray"))), int(CredentialStatus::Ok));
        // (2) an entry under our service that is not one of our references: never touched
        QCOMPARE(int(r.store->store(r.key("someone-elses-entry"), SecureString("x"))), int(CredentialStatus::Ok));
        // (3) a database record that no session uses (e.g. a crash between two steps)
        const Id orphanRecord = newId();
        {
            auto raw = st::storage::Database::open(r.dbPath());
            auto st = raw->prepare("INSERT INTO credentials(ref, kind, created_at) VALUES (?1, 'password', 0)");
            st.bind(1, orphanRecord);
            st.run();
        }
        QCOMPARE(int(r.store->store(r.key(orphanRecord), SecureString("orphan"))), int(CredentialStatus::Ok));
        auto report = r.m().reconcileCredentials();
        OK(report);
        QCOMPARE(report.value().orphanRecordsRemoved, 1);
        QCOMPARE(report.value().orphanSecretsRemoved, 1);  // the stray one (the orphan record's secret went with its record)
        QVERIFY(r.store->contains(r.key(*r.m().getSession(id).value().credentialRef)));
        QVERIFY(!r.store->contains(r.key(strayAccount)));
        QVERIFY(!r.store->contains(r.key(orphanRecord)));
        QVERIFY(r.store->contains(r.key("someone-elses-entry")));
        // unavailable store: database-side cleanup still works, the report says so
        r.store->failWith(CredentialStatus::Unavailable);
        auto offline = r.m().reconcileCredentials();
        OK(offline);
        QVERIFY(!offline.value().storeAvailable);
    }

    // What the program writes on its own while somebody works does not wait for the disk, from the first write after a start;
    // it is all there after the next start. What a person saves does wait.
    void theProgramsOwnNotesDoNotWaitForTheDisk() {
        QVERIFY(slowdisk::install());
        Rig r;
        const Id id = r.add(sshSession("a"));
        r.reopen();
        int before = slowdisk::g_waits;
        OK(r.m().recordLastUsed(id));
        OK(r.m().saveWorkspaceState(R"({"tabs":1})"));
        OK(r.m().recordRecentTarget({Protocol::Ssh, "h.example.com", 22, "bob", 0}));
        QCOMPARE(slowdisk::g_waits - before, 0);
        const auto used = r.m().getSession(id).value().lastUsedAt;
        QVERIFY(used.has_value());
        before = slowdisk::g_waits;
        (void)r.add(sshSession("b"));
        QVERIFY(slowdisk::g_waits > before);
        r.reopen();
        QCOMPARE(r.m().getSession(id).value().lastUsedAt, used);
        QCOMPARE(r.m().loadWorkspaceState().value().value_or(""), std::string(R"({"tabs":1})"));
        QCOMPARE(r.m().recentTargets().value().size(), size_t(1));
    }

    // Phase 15: an installed and a portable copy share the Windows account's credential store. Until 1.0 each one removed
    // the other's secrets when it started.
    void twoDatabasesLeaveEachOthersSecretsAlone() {
        Rig a;
        QTemporaryDir otherDir;
        auto opened = SessionManager::open(std::filesystem::path(otherDir.filePath("sessions.db").toStdWString()), a.store, a.options());
        QVERIFY(opened.ok());
        auto& b = *opened.value();
        const Id mine = a.add(sshSession("mine"));
        OK(a.m().setSecret(mine, SecureString("secret-of-a")));
        const Id theirs = b.createSession(sshSession("theirs")).value().id;
        OK(b.setSecret(theirs, SecureString("secret-of-b")));
        // Also a secret with the name 1.0 gave: it can belong to a 1.0 that is still in use.
        const CredentialKey old{kCredentialService, newId()};
        QCOMPARE(int(a.store->store(old, SecureString("of a 1.0"))), int(CredentialStatus::Ok));
        for (int round = 0; round < 2; ++round) {
            OK(a.m().reconcileCredentials());
            OK(b.reconcileCredentials());
        }
        QCOMPARE(a.m().loadSecret(mine).value().secret->view(), std::string_view("secret-of-a"));
        QCOMPARE(b.loadSecret(theirs).value().secret->view(), std::string_view("secret-of-b"));
        QVERIFY(a.store->contains(old));
        // 1.0 removes only names that are an id and nothing else; ours are not.
        for (const auto& account : a.store->listAccounts(kCredentialService).accounts) QVERIFY(account == old.account || !isValidId(account));
        OK(a.m().deleteSession(mine));
        QCOMPARE(a.store->size(), size_t(2));  // its own secret goes with the session, nobody else's
    }

    // A secret that 1.0 stored stays usable, moves to its new name when it is changed, and goes with its session.
    void secretsOf10StayUsable() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        OK(r.m().setSecret(id, SecureString("first")));
        const std::string ref = *r.m().getSession(id).value().credentialRef;
        const CredentialKey old{kCredentialService, ref};
        // As 1.0 left it.
        QCOMPARE(int(r.store->remove(r.key(ref))), int(CredentialStatus::Ok));
        QCOMPARE(int(r.store->store(old, SecureString("from-1.0"))), int(CredentialStatus::Ok));
        OK(r.m().reconcileCredentials());
        QCOMPARE(r.m().secretState(id).value(), SecretState::Present);
        QCOMPARE(r.m().loadSecret(id).value().secret->view(), std::string_view("from-1.0"));
        OK(r.m().setSecret(id, SecureString("changed")));
        QVERIFY(!r.store->contains(old) && r.store->contains(r.key(ref)));
        QCOMPARE(int(r.store->store(old, SecureString("left over"))), int(CredentialStatus::Ok));
        OK(r.m().deleteSession(id));
        QCOMPARE(r.store->size(), size_t(0));
    }

    // ===================================================================== launcher
    void sshSettingsMapToTheSshLayersConfiguration() {
        SshSettings s;
        s.host = "h.example.com";
        s.port = 2200;
        s.username = "bob";
        s.auth = SshAuthMethod::PublicKey;
        s.privateKeyPath = "C:\\k\\id";
        s.hostKeyPolicy = KnownHostPolicy::AcceptNew;
        s.terminalType = "vt220";
        s.connectTimeoutSeconds = 7;
        s.keepaliveEnabled = true;
        s.keepaliveIntervalSeconds = 20;
        s.keepaliveCountMax = 4;
        const auto c = SessionLauncher::toSshConfig(s);
        QCOMPARE(S(c.host), QString("h.example.com"));
        QCOMPARE(int(c.port), 2200);
        QCOMPARE(S(c.username), QString("bob"));
        QCOMPARE(c.authMethods.size(), std::size_t(1));
        QVERIFY(c.authMethods[0].kind == st::ssh::AuthMethodKind::PublicKey);
        QCOMPARE(S(c.authMethods[0].privateKeyPath), QString("C:\\k\\id"));
        QVERIFY(c.hostKeyPolicy == st::ssh::HostKeyPolicy::AcceptNew);
        QCOMPARE(S(c.terminalType), QString("vt220"));
        QCOMPARE(int(c.timeouts.connect.count()), 7000);
        QCOMPARE(int(c.keepalive.interval.count()), 20);
        QCOMPARE(c.keepalive.countMax, 4);
        QVERIFY(!st::ssh::validate(c).has_value());  // the SSH layer accepts what the saved session produces

        s.auth = SshAuthMethod::Automatic;  // library default order: agent, keyboard-interactive, password
        QVERIFY(SessionLauncher::toSshConfig(s).authMethods.size() == 3);
        s.auth = SshAuthMethod::Agent;
        QVERIFY(SessionLauncher::toSshConfig(s).authMethods[0].kind == st::ssh::AuthMethodKind::Agent);
        s.auth = SshAuthMethod::KeyboardInteractive;
        QVERIFY(SessionLauncher::toSshConfig(s).authMethods[0].kind == st::ssh::AuthMethodKind::KeyboardInteractive);
        s.auth = SshAuthMethod::Password;
        QVERIFY(SessionLauncher::toSshConfig(s).authMethods[0].kind == st::ssh::AuthMethodKind::Password);
    }

    void secretRoleDecidesWhetherItIsAPasswordOrAPassphrase() {
        auto pwSession = sshSession("p");
        auto plan = SessionLauncher::toRuntime(pwSession, TerminalProfile{}, ApplicationSettings{}, fakeMachine(), SecureString("pw"));
        OK(plan);
        QCOMPARE(S(std::string(plan.value().password.view())), QString("pw"));
        QVERIFY(plan.value().passphrase.empty());

        auto keySession = sshSession("k");
        keySession.ssh.auth = SshAuthMethod::PublicKey;
        keySession.ssh.privateKeyPath = "C:\\k";
        auto plan2 = SessionLauncher::toRuntime(keySession, TerminalProfile{}, ApplicationSettings{}, fakeMachine(), SecureString("pp"));
        OK(plan2);
        QCOMPARE(S(std::string(plan2.value().passphrase.view())), QString("pp"));
        QVERIFY(plan2.value().password.empty());
        QVERIFY(!plan2.value().local.has_value());
        QVERIFY(plan2.value().ssh.has_value());
    }

    void localSettingsMapToALocalShellConfiguration() {
        SavedSession s = localSession("cmd here");
        s.local.shell = LocalShellKind::Cmd;
        s.local.workingDirMode = WorkingDirMode::Configured;
        s.local.workingDirectory = "C:\\Work";
        s.local.environment = {{"A", std::string("1")}, {"B", std::nullopt}};
        auto plan = SessionLauncher::toRuntime(s, TerminalProfile{}, ApplicationSettings{}, fakeMachine(), std::nullopt);
        OK(plan);
        QVERIFY(plan.value().local.has_value());
        const auto& c = *plan.value().local;
        QVERIFY(c.shell.type == st::shell::ShellType::Cmd);
        QVERIFY(c.workingDirectoryMode == st::shell::WorkingDirectoryMode::Configured);
        QCOMPARE(QString::fromStdWString(c.workingDirectory), QString("C:\\Work"));
        QCOMPARE(c.environment.size(), std::size_t(2));
        QCOMPARE(QString::fromStdWString(c.environment[0].name), QString("A"));
        QCOMPARE(QString::fromStdWString(*c.environment[0].value), QString("1"));
        QVERIFY(!c.environment[1].value.has_value());  // removal marker preserved
        QCOMPARE(S(plan.value().title), QString("cmd here"));

        s.local.shell = LocalShellKind::WindowsPowerShell;
        s.local.workingDirMode = WorkingDirMode::Inherit;
        plan = SessionLauncher::toRuntime(s, TerminalProfile{}, ApplicationSettings{}, fakeMachine(), std::nullopt);
        QVERIFY(plan.value().local->shell.type == st::shell::ShellType::WindowsPowerShell);
        QVERIFY(plan.value().local->workingDirectoryMode == st::shell::WorkingDirectoryMode::Inherit);

        s.local.shell = LocalShellKind::Custom;
        s.local.executable = "C:\\Tools\\custom.exe";
        plan = SessionLauncher::toRuntime(s, TerminalProfile{}, ApplicationSettings{}, fakeMachine(), std::nullopt);
        OK(plan);
        QCOMPARE(QString::fromStdWString(plan.value().local->shell.executablePath), QString("C:\\Tools\\custom.exe"));
    }

    void theDefaultShellFollowsTheApplicationSettingAndTheMachine() {
        SavedSession s = localSession("default shell");
        ApplicationSettings app;
        auto plan = SessionLauncher::toRuntime(s, TerminalProfile{}, app, fakeMachine(false), std::nullopt);
        QVERIFY(plan.value().local->shell.type == st::shell::ShellType::WindowsPowerShell);  // best installed
        plan = SessionLauncher::toRuntime(s, TerminalProfile{}, app, fakeMachine(true), std::nullopt);
        QVERIFY(plan.value().local->shell.type == st::shell::ShellType::PowerShell);          // pwsh preferred when present
        app.defaultLocalShell = LocalShellKind::Cmd;
        plan = SessionLauncher::toRuntime(s, TerminalProfile{}, app, fakeMachine(true), std::nullopt);
        QVERIFY(plan.value().local->shell.type == st::shell::ShellType::Cmd);
    }

    void launchProblemsAreReportedClearly() {
        SavedSession s = localSession("pwsh");
        s.local.shell = LocalShellKind::PowerShell;
        FAILS(SessionLauncher::toRuntime(s, TerminalProfile{}, ApplicationSettings{}, fakeMachine(false), std::nullopt), ErrorCode::NotFound);
        s.local.shell = LocalShellKind::Custom;
        s.local.executable = "C:\\Nowhere\\missing.exe";
        auto missing = SessionLauncher::toRuntime(s, TerminalProfile{}, ApplicationSettings{}, fakeMachine(), std::nullopt);
        FAILS(missing, ErrorCode::NotFound);
        QVERIFY(missing.error().message.find("missing.exe") != std::string::npos);
        s.enabled = false;
        FAILS(SessionLauncher::toRuntime(s, TerminalProfile{}, ApplicationSettings{}, fakeMachine(), std::nullopt), ErrorCode::Validation);
        auto bad = sshSession("bad");
        bad.ssh.host = "";
        FAILS(SessionLauncher::toRuntime(bad, TerminalProfile{}, ApplicationSettings{}, fakeMachine(), std::nullopt), ErrorCode::Validation);
    }

    void prepareLoadsTheSecretRecordsUseAndProducesASnapshot() {
        Rig r;
        const Id id = r.add(sshSession("prod"));
        OK(r.m().setSecret(id, SecureString("s3cret")));
        SessionLauncher launcher(r.m(), fakeMachine());
        auto plan = launcher.prepare(id);
        OK(plan);
        QCOMPARE(S(std::string(plan.value().password.view())), QString("s3cret"));
        QVERIFY(plan.value().ssh.has_value());
        QVERIFY(plan.value().warnings.empty());
        QVERIFY(r.m().getSession(id).value().lastUsedAt.has_value());
        QCOMPARE(S(plan.value().profile.id), QString(kDefaultProfileId));

        // The plan is a snapshot: editing, or even deleting, the saved session cannot change a running connection.
        auto edit = r.m().getSession(id).value();
        edit.ssh.host = "changed.example.com";
        OK(r.m().updateSession(edit));
        QCOMPARE(S(plan.value().ssh->host), QString("server.example.com"));
        OK(r.m().deleteSession(id));
        QCOMPARE(S(plan.value().ssh->host), QString("server.example.com"));
        FAILS(launcher.prepare(id), ErrorCode::NotFound);
    }

    void prepareWarnsWhenTheSavedSecretIsMissingOrUnreadable() {
        Rig r;
        const Id id = r.add(sshSession("a"));
        OK(r.m().setSecret(id, SecureString("pw")));
        (void)r.store->remove(r.key(*r.m().getSession(id).value().credentialRef));
        SessionLauncher launcher(r.m(), fakeMachine());
        auto plan = launcher.prepare(id);
        OK(plan);
        QVERIFY(plan.value().password.empty());
        QCOMPARE(plan.value().warnings.size(), std::size_t(1));
        r.store->failWith(CredentialStatus::Unavailable);
        auto plan2 = launcher.prepare(id);
        OK(plan2);
        QCOMPARE(plan2.value().warnings.size(), std::size_t(1));
    }

    void prepareUsesTheSessionsProfile() {
        Rig r;
        TerminalProfile p;
        p.name = "Wide";
        p.scrollbackLines = 1234;
        const Id pid = r.m().createProfile(p).value().id;
        SavedSession s = localSession("a");
        s.profileId = pid;
        const Id id = r.add(s);
        SessionLauncher launcher(r.m(), fakeMachine());
        auto plan = launcher.prepare(id);
        OK(plan);
        QCOMPARE(plan.value().profile.scrollbackLines, std::int64_t(1234));
    }

    void quickConnectConfigurationCanBeSavedAsASession() {
        st::ssh::SshSessionConfig c;
        c.host = "quick.example.com";
        c.port = 2022;
        c.username = "q";
        c.authMethods = {{st::ssh::AuthMethodKind::PublicKey, "C:\\k\\exists"}};
        c.hostKeyPolicy = st::ssh::HostKeyPolicy::Strict;
        c.terminalType = "xterm";
        auto saved = SessionLauncher::fromSshConfig(c, "Quick");
        QVERIFY(saved.ssh.auth == SshAuthMethod::PublicKey);
        QCOMPARE(S(saved.ssh.privateKeyPath), QString("C:\\k\\exists"));
        QVERIFY(saved.ssh.hostKeyPolicy == KnownHostPolicy::Strict);
        Rig r;
        auto created = r.m().createSession(saved);
        OK(created);
        const auto back = SessionLauncher::toSshConfig(r.m().getSession(created.value().id).value().ssh);
        QCOMPARE(S(back.host), QString("quick.example.com"));
        QCOMPARE(int(back.port), 2022);
    }

    // ============================================================== failure modes
    void aGarbageDatabaseIsRefusedAndNeverReplaced() {
        QTemporaryDir dir;
        const auto path = std::filesystem::path(dir.filePath("sessions.db").toStdWString());
        QFile f(dir.filePath("sessions.db"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        const QByteArray junk = QByteArray("not a database, but the user's precious file\n").repeated(100);
        f.write(junk);
        f.close();
        auto r = SessionManager::open(path, std::make_shared<InMemoryCredentialStore>());
        FAILS(r, ErrorCode::Incompatible);
        QVERIFY(r.error().message.find("not been modified") != std::string::npos);
        QFile again(dir.filePath("sessions.db"));
        QVERIFY(again.open(QIODevice::ReadOnly));
        QCOMPARE(again.readAll(), junk);
    }

    // ------------------------------------------------------------------------------------------ Phase 7: forwarding + jump hosts
    static st::forwarding::ForwardRule fwdRule(const char* name, st::forwarding::ForwardKind kind, std::uint16_t bind) {
        st::forwarding::ForwardRule r;
        r.name = name;
        r.kind = kind;
        r.bindPort = bind;
        if (kind != st::forwarding::ForwardKind::Dynamic) {
            r.destHost = "db.internal";
            r.destPort = 5432;
        }
        return r;
    }

    // Phase 9: reconnect policy per SSH session (migration 7).
    void reconnectPolicyRoundTripsAndIsValidated() {
        Rig r;
        SavedSession s = sshSession("flaky-link");
        QCOMPARE(s.ssh.reconnectMode, st::ssh::ReconnectMode::Off);  // default: today's behaviour
        s.ssh.reconnectMode = st::ssh::ReconnectMode::Automatic;
        s.ssh.reconnectMaxAttempts = 15;
        const Id id = r.add(s);
        QVERIFY(!id.empty());
        r.reopen();
        auto got = r.m().getSession(id);
        OK(got);
        QCOMPARE(got.value().ssh.reconnectMode, st::ssh::ReconnectMode::Automatic);
        QCOMPARE(got.value().ssh.reconnectMaxAttempts, 15);
        got.value().ssh.reconnectMode = st::ssh::ReconnectMode::Ask;
        OK(r.m().updateSession(got.value()));
        QCOMPARE(r.m().getSession(id).value().ssh.reconnectMode, st::ssh::ReconnectMode::Ask);
        for (int bad : {0, 101, -3}) {
            SavedSession b = sshSession("bad-" + std::to_string(bad + 10));
            b.ssh.reconnectMaxAttempts = bad;
            FAILS(r.m().createSession(b), ErrorCode::Validation);
        }
    }

    // Phase 9: agent forwarding is a per-session opt-in (migration 8). An imported `ForwardAgent yes` stays off, and the
    // launcher passes the stored choice to the connection.
    void agentForwardingIsOptInAndNeverImportedAsOn() {
        Rig r;
        SavedSession s = sshSession("agent-hop");
        QVERIFY(!s.ssh.forwardAgent);
        s.ssh.forwardAgent = true;
        const Id id = r.add(s);
        r.reopen();
        QVERIFY(r.m().getSession(id).value().ssh.forwardAgent);
        QVERIFY(st::sessions::SessionLauncher::toSshConfig(r.m().getSession(id).value().ssh).forwardAgent);
        QVERIFY(!st::sessions::SessionLauncher::toSshConfig(sshSession("plain").ssh).forwardAgent);

        st::sshimport::ImportCandidate candidate;
        candidate.alias = "bastion";
        candidate.hostName = "bastion.example.com";
        candidate.forwardAgent = true;
        const SavedSession imported = st::sessions::toSavedSession(candidate, "me");
        QVERIFY(!imported.ssh.forwardAgent);
    }

    void forwardingRulesAndJumpChainsRoundTripAndSurviveARestart() {
        Rig r;
        SavedSession s = sshSession("bastioned");
        s.ssh.forwardingAutostart = true;
        s.ssh.forwards = {fwdRule("db", st::forwarding::ForwardKind::Local, 15432), fwdRule("socks", st::forwarding::ForwardKind::Dynamic, 1080),
                          fwdRule("rev", st::forwarding::ForwardKind::Remote, 9000)};
        s.ssh.forwards[2].enabled = false;
        st::ssh::JumpHop h1;
        h1.host = "jump1.example.com";
        h1.username = "j1";
        h1.authMethods = {{st::ssh::AuthMethodKind::PublicKey, "C:\\keys\\id_ed25519"}, {st::ssh::AuthMethodKind::Password, {}}};
        st::ssh::JumpHop h2;
        h2.host = "2001:db8::2";
        h2.port = 2200;
        h2.username = "j2";
        s.ssh.jumpChain = {h1, h2};
        const Id id = r.add(s);
        QVERIFY(!id.empty());
        r.reopen();
        auto got = r.m().getSession(id);
        OK(got);
        const auto& ssh = got.value().ssh;
        QVERIFY(ssh.forwardingAutostart);
        QCOMPARE(ssh.forwards.size(), std::size_t(3));
        QCOMPARE(ssh.forwards[0].name, std::string("db"));
        QCOMPARE(ssh.forwards[0].id.size(), std::size_t(36));  // a UUID was assigned
        QCOMPARE(ssh.forwards[0].bindAddress, std::string("127.0.0.1"));
        QVERIFY(!ssh.forwards[0].allowExternalBind);
        QVERIFY(!ssh.forwards[2].enabled);
        QCOMPARE(ssh.jumpChain.size(), std::size_t(2));
        QCOMPARE(ssh.jumpChain[0].host, std::string("jump1.example.com"));
        QCOMPARE(ssh.jumpChain[0].authMethods.size(), std::size_t(2));
        QCOMPARE(ssh.jumpChain[0].authMethods[0].privateKeyPath, std::string("C:\\keys\\id_ed25519"));
        QCOMPARE(ssh.jumpChain[1].port, std::uint16_t(2200));
        QCOMPARE(ssh.jumpChain[1].host, std::string("2001:db8::2"));
    }

    void newSessionsNeverStartListenersOnTheirOwn() {
        Rig r;
        const Id id = r.add(sshSession("plain"));
        auto got = r.m().getSession(id);
        OK(got);
        QVERIFY(!got.value().ssh.forwardingAutostart);
        QVERIFY(got.value().ssh.forwards.empty());
        QVERIFY(got.value().ssh.jumpChain.empty());
    }

    void exposingARuleRequiresTheExplicitOptInAndInvalidRulesAreRejected() {
        Rig r;
        SavedSession s = sshSession("exposed");
        s.ssh.forwards = {fwdRule("lan", st::forwarding::ForwardKind::Local, 8080)};
        s.ssh.forwards[0].bindAddress = "0.0.0.0";
        FAILS(r.m().createSession(s), ErrorCode::Validation);
        s.ssh.forwards[0].allowExternalBind = true;
        OK(r.m().createSession(s));
        SavedSession bad = sshSession("bad");
        bad.ssh.forwards = {fwdRule("x", st::forwarding::ForwardKind::Local, 8080)};
        bad.ssh.forwards[0].destHost = "not a host";
        FAILS(r.m().createSession(bad), ErrorCode::Validation);
        SavedSession hop = sshSession("hop");
        st::ssh::JumpHop h;
        h.host = "j";  // no user name
        hop.ssh.jumpChain = {h};
        FAILS(r.m().createSession(hop), ErrorCode::Validation);
    }

    void duplicatingASessionGivesTheCopyItsOwnRuleIds() {
        Rig r;
        SavedSession s = sshSession("orig");
        s.ssh.forwards = {fwdRule("a", st::forwarding::ForwardKind::Local, 1111)};
        const Id id = r.add(s);
        auto dup = r.m().duplicateSession(id);
        OK(dup);
        auto a = r.m().getSession(id);
        QCOMPARE(dup.value().ssh.forwards.size(), std::size_t(1));
        QVERIFY(dup.value().ssh.forwards[0].id != a.value().ssh.forwards[0].id);
    }

    void editingReplacesRulesAndDeletingTheSessionRemovesThem() {
        Rig r;
        SavedSession s = sshSession("edit");
        s.ssh.forwards = {fwdRule("a", st::forwarding::ForwardKind::Local, 1111), fwdRule("b", st::forwarding::ForwardKind::Dynamic, 1080)};
        const Id id = r.add(s);
        auto cur = r.m().getSession(id);
        cur.value().ssh.forwards.pop_back();
        OK(r.m().updateSession(cur.value()));
        r.reopen();
        QCOMPARE(r.m().getSession(id).value().ssh.forwards.size(), std::size_t(1));
        QVERIFY(r.m().deleteSession(id).ok());
        auto raw = st::storage::Database::open(r.dbPath());
        QCOMPARE(raw->queryInt("SELECT count(*) FROM forwarding_rules").value_or(-1), std::int64_t(0));
        QCOMPARE(raw->queryInt("SELECT count(*) FROM jump_hops").value_or(-1), std::int64_t(0));
    }

    void malformedStoredRulesAreSkippedAndNeverCorruptTheDatabase() {
        Rig r;
        SavedSession s = sshSession("tampered");
        s.ssh.forwards = {fwdRule("good", st::forwarding::ForwardKind::Local, 1111)};
        const Id id = r.add(s);
        r.manager.reset();
        {
            auto raw = st::storage::Database::open(r.dbPath());
            const auto now = "1";
            // exposed bind without the opt-in flag, an invalid destination, and (rejected by the CHECK) an unknown kind
            raw->exec("INSERT INTO forwarding_rules(id, session_id, name, kind, bind_address, bind_port, dest_host, dest_port, created_at, modified_at) VALUES ('aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa', '" + id + "', 'exposed', 'local', '0.0.0.0', 80, 'h', 80, " + now + ", " + now + ")");
            raw->exec("INSERT INTO forwarding_rules(id, session_id, name, kind, bind_address, bind_port, dest_host, dest_port, created_at, modified_at) VALUES ('bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb', '" + id + "', 'baddest', 'local', '127.0.0.1', 80, 'not a host', 80, " + now + ", " + now + ")");
            bool rejected = false;
            try {
                raw->exec("INSERT INTO forwarding_rules(id, session_id, name, kind, bind_address, bind_port, created_at, modified_at) VALUES ('cccccccc-cccc-cccc-cccc-cccccccccccc', '" + id + "', 'k', 'weird', '127.0.0.1', 1, 1, 1)");
            } catch (const std::exception&) {
                rejected = true;
            }
            QVERIFY(rejected);
        }
        auto again = SessionManager::open(r.dbPath(), r.store, r.options());
        QVERIFY(again.ok());
        auto loaded = again.value()->getSession(id);
        OK(loaded);
        QCOMPARE(loaded.value().ssh.forwards.size(), std::size_t(1));  // the exposed and the invalid rule were skipped
        QCOMPARE(loaded.value().ssh.forwards[0].name, std::string("good"));
    }

    void aMissingReferencedSessionOrCredentialDoesNotBreakLoading() {
        Rig r;
        SavedSession s = sshSession("refs");
        st::ssh::JumpHop h;
        h.host = "j";
        h.username = "u";
        h.savedSessionId = "99999999-9999-9999-9999-999999999999";  // does not exist
        s.ssh.jumpChain = {h};
        auto created = r.m().createSession(s);
        QVERIFY(!created.ok());  // the foreign key refuses a dangling reference instead of storing it
        h.savedSessionId.clear();
        h.credentialRef = "88888888-8888-8888-8888-888888888888";
        s.ssh.jumpChain = {h};
        QVERIFY(!r.m().createSession(s).ok());
    }

    void noSecretsReachTheForwardingTables() {
        Rig r;
        SavedSession s = sshSession("secret");
        s.ssh.jumpChain = {};
        st::ssh::JumpHop h;
        h.host = "jump.example.com";
        h.username = "j";
        h.authMethods = {{st::ssh::AuthMethodKind::Password, {}}};
        s.ssh.jumpChain = {h};
        const Id id = r.add(s);
        OK(r.m().setSecret(id, st::security::SecureString("PHASE7-SENTINEL-SECRET")));
        r.manager.reset();
        QFile f(QString::fromStdWString(r.dbPath().wstring()));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(!f.readAll().contains("PHASE7-SENTINEL-SECRET"));
    }
    void aDatabaseFromANewerVersionIsRefused() {
        Rig r;
        (void)r.add(sshSession("a"));
        r.manager.reset();
        {
            auto raw = st::storage::Database::open(r.dbPath());
            const auto future = std::to_string(st::sessions::sessionMigrations().size() + 1);
            raw->exec("INSERT INTO schema_version(version, name, applied_at) VALUES (" + future + ", 'from the future', 0)");
        }
        auto again = SessionManager::open(r.dbPath(), r.store, r.options());
        FAILS(again, ErrorCode::Incompatible);
        QVERIFY(again.error().message.find("newer version") != std::string::npos);
    }

    void aDatabaseTheApplicationDidNotCreateIsRefused() {
        QTemporaryDir dir;
        const auto path = std::filesystem::path(dir.filePath("other.db").toStdWString());
        {
            st::storage::OpenOptions plain;
            plain.preferWal = false;
            auto raw = st::storage::Database::open(path, plain);
            raw->exec("CREATE TABLE sessions(id TEXT)");  // looks similar, but it is someone else's
        }
        auto r = SessionManager::open(path, std::make_shared<InMemoryCredentialStore>());
        FAILS(r, ErrorCode::Incompatible);
    }

    void aReadOnlyDatabaseFailsToOpenWithAnError() {
        Rig r;
        (void)r.add(sshSession("a"));
        r.manager.reset();
        std::error_code ec;
        std::filesystem::permissions(r.dbPath(), std::filesystem::perms::owner_read, ec);
        auto again = SessionManager::open(r.dbPath(), r.store, r.options());
        std::filesystem::permissions(r.dbPath(), std::filesystem::perms::owner_all, ec);
        if (again.ok()) {
            // Some configurations open read-only files; then every write must still fail cleanly.
            std::filesystem::permissions(r.dbPath(), std::filesystem::perms::owner_read, ec);
            auto created = again.value()->createSession(sshSession("b"));
            std::filesystem::permissions(r.dbPath(), std::filesystem::perms::owner_all, ec);
            QVERIFY(!created.ok());
        } else {
            QVERIFY(!again.error().message.empty());
        }
    }

    void aLockedDatabaseFailsFastWithoutCorruptionAndRecovers() {
        Rig r;
        r.manager.reset();
        ManagerOptions o = r.options();
        o.database.busyTimeoutMs = 150;
        auto opened = SessionManager::open(r.dbPath(), r.store, o);
        OK(opened);
        auto manager = std::move(opened).value();
        {
            auto blocker = st::storage::Database::open(r.dbPath());
            st::storage::Transaction lock(*blocker);  // another process holds the write lock
            blocker->exec("INSERT INTO folders(id, name, created_at, modified_at) VALUES ('" + newId() + "', 'blocker', 0, 0)");
            QElapsedTimer t;
            t.start();
            auto res = manager->createFolder("blocked", std::nullopt);
            FAILS(res, ErrorCode::Storage);
            QVERIFY(res.error().message.find("locked") != std::string::npos);
            QVERIFY2(t.elapsed() < 3000, "must fail within the busy timeout, not hang");
            OK(manager->listFolders());  // reads still work under WAL
        }  // blocker rolls back
        OK(manager->createFolder("after", std::nullopt));
        QCOMPARE(manager->listFolders().value().size(), std::size_t(1));
    }
};

QTEST_APPLESS_MAIN(TestSessions)
#include "test_sessions.moc"

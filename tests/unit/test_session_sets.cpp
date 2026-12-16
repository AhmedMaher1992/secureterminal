// Phase 15 part 4: the session manager's credential sets, the change of several sessions in one step with undo, the default
// session, and what of them an export contains. The credential store is in memory; every check that a secret is nowhere
// else reads the database file and the export as bytes.
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <tuple>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/BulkEdit.h"
#include "sessions/Portability.h"
#include "sessions/SessionLauncher.h"
#include "sessions/SessionManager.h"
#include "storage/Database.h"

using namespace st::sessions;
using st::security::CredentialStatus;
using st::security::InMemoryCredentialStore;
using st::security::SecureString;

namespace {

QString S(const std::string& s) { return QString::fromStdString(s); }

#define OK(expr)                                                          \
    do {                                                                  \
        auto&& ok_ = (expr);                                              \
        QVERIFY2(ok_.ok(), ok_.ok() ? "" : ok_.error().message.c_str()); \
    } while (false)

struct Rig {
    QTemporaryDir dir;
    std::shared_ptr<InMemoryCredentialStore> store = std::make_shared<InMemoryCredentialStore>();
    std::unique_ptr<SessionManager> manager;
    Timestamp now = 1'700'000'000'000;
    QString file() const { return dir.filePath(QStringLiteral("sessions.db")); }
    Rig() { reopen(); }
    void reopen() {
        manager.reset();
        ManagerOptions o;
        o.clock = [this] { return now += 1000; };
        auto r = SessionManager::open(std::filesystem::path(file().toStdWString()), store, o);
        if (r.ok()) manager = std::move(r).value();
    }
    SessionManager& m() { return *manager; }
    SavedSession ssh(const std::string& name, SshAuthMethod auth = SshAuthMethod::Password) {
        SavedSession s;
        s.name = name;
        s.protocol = Protocol::Ssh;
        s.ssh.host = name + ".example";
        s.ssh.username = "alice";
        s.ssh.auth = auth;
        if (auth == SshAuthMethod::PublicKey) s.ssh.privateKeyPath = "C:\\keys\\id";
        auto r = m().createSession(s);
        return r.ok() ? r.value() : SavedSession{};
    }
    CredentialSet set(const std::string& name, const std::string& user = "deploy", CredentialKind kind = CredentialKind::Password, bool ask = false) {
        CredentialSet c;
        c.name = name;
        c.username = user;
        c.kind = kind;
        c.alwaysAsk = ask;
        auto r = m().createCredentialSet(c);
        return r.ok() ? r.value() : CredentialSet{};
    }
    SavedSession use(SavedSession s, const std::optional<Id>& set) {
        s.credentialSetId = set;
        auto r = m().updateSession(s);
        return r.ok() ? r.value() : SavedSession{};
    }
    std::string secretOf(const Id& session) {
        auto r = m().loadSecret(session);
        if (!r.ok() || r.value().state != SecretState::Present || !r.value().secret) return "(none)";
        return std::string(r.value().secret->view());
    }
    // Every file next to the database (also the write-ahead log).
    bool onDisk(const QByteArray& text) {
        manager.reset();
        bool found = false;
        for (const QFileInfo& f : QDir(dir.path()).entryInfoList(QDir::Files)) {
            QFile in(f.filePath());
            if (in.open(QIODevice::ReadOnly) && in.readAll().contains(text)) found = true;
        }
        reopen();
        return found;
    }
};

}  // namespace

class SessionSetsTest : public QObject {
    Q_OBJECT
private slots:
    // ---------------------------------------------------------------------------------------- credential sets

    void aSetGivesSessionsTheirUserAndSecret() {
        Rig r;
        const auto set = r.set("ops", "deploy");
        OK(r.m().setCredentialSetSecret(set.id, SecureString("hunter2-set")));
        auto a = r.ssh("a"), b = r.ssh("b");
        OK(r.m().setSecret(a.id, SecureString("own-of-a")));
        QCOMPARE(r.store->size(), size_t(2));
        a = r.use(r.m().getSession(a.id).value(), set.id);
        b = r.use(b, set.id);
        QVERIFY(!a.credentialRef);               // never both
        QCOMPARE(r.store->size(), size_t(1));    // a's own secret went from the store, too
        QCOMPARE(S(r.secretOf(a.id)), QStringLiteral("hunter2-set"));
        QCOMPARE(S(r.secretOf(b.id)), QStringLiteral("hunter2-set"));
        QCOMPARE(r.m().secretState(a.id).value(), SecretState::Present);
        SessionLauncher launcher(r.m(), {});
        const auto plan = launcher.prepare(a.id);
        OK(plan);
        QCOMPARE(S(plan.value().ssh->username), QStringLiteral("deploy"));
        QCOMPARE(S(std::string(plan.value().password.view())), QStringLiteral("hunter2-set"));
        QCOMPARE(S(r.m().getSession(a.id).value().ssh.username), QStringLiteral("alice"));  // never stored back
        // The session's own password cannot be set while it uses the set.
        QVERIFY(!r.m().setSecret(a.id, SecureString("x")).ok());
        // In the store and nowhere else.
        QVERIFY(!r.onDisk("hunter2-set"));
        QVERIFY(!r.onDisk("own-of-a"));
    }

    void aSetThatAlwaysAsksStoresNothing() {
        Rig r;
        auto set = r.set("vault", "deploy", CredentialKind::Password, true);
        QVERIFY(!r.m().setCredentialSetSecret(set.id, SecureString("x")).ok());
        QCOMPARE(r.m().credentialSetSecretState(set.id).value(), SecretState::NotApplicable);
        const auto a = r.use(r.ssh("a"), set.id);
        QCOMPARE(S(r.secretOf(a.id)), QStringLiteral("(none)"));
        SessionLauncher launcher(r.m(), {});
        const auto plan = launcher.prepare(a.id);
        OK(plan);
        QVERIFY(plan.value().password.empty());
        QCOMPARE(S(plan.value().ssh->username), QStringLiteral("deploy"));
        QCOMPARE(r.store->size(), size_t(0));
        // Switching to it removes what was stored, and the table itself refuses a reference.
        auto stored = r.set("stored");
        OK(r.m().setCredentialSetSecret(stored.id, SecureString("y")));
        QCOMPARE(r.store->size(), size_t(1));
        stored = r.m().getCredentialSet(stored.id).value();
        stored.alwaysAsk = true;
        OK(r.m().updateCredentialSet(stored));
        QCOMPARE(r.store->size(), size_t(0));
        r.manager.reset();
        auto db = st::storage::Database::open(std::filesystem::path(r.file().toStdWString()));
        bool refused = false;
        try {
            db->exec("INSERT INTO credentials(ref, kind, created_at) VALUES ('" + newId() + "', 'password', 1)");
            db->exec("UPDATE credential_sets SET credential_ref = (SELECT ref FROM credentials) WHERE always_ask = 1");
        } catch (const std::exception&) {
            refused = true;
        }
        QVERIFY(refused);
    }

    void aSetOfTheWrongKindIsNotUsed() {
        Rig r;
        const auto set = r.set("key", "", CredentialKind::Passphrase);
        OK(r.m().setCredentialSetSecret(set.id, SecureString("phrase")));
        const auto a = r.use(r.ssh("a"), set.id);
        const auto b = r.use(r.ssh("b", SshAuthMethod::PublicKey), set.id);
        QCOMPARE(S(r.secretOf(a.id)), QStringLiteral("(none)"));  // a passphrase is never sent as a password
        QCOMPARE(S(r.secretOf(b.id)), QStringLiteral("phrase"));
        // Another kind: the old secret is removed, it has another role.
        auto edited = r.m().getCredentialSet(set.id).value();
        edited.kind = CredentialKind::Password;
        OK(r.m().updateCredentialSet(edited));
        QCOMPARE(r.store->size(), size_t(0));
    }

    void anotherProtocolDropsTheSet() {
        Rig r;
        const auto set = r.set("ops");
        auto a = r.use(r.ssh("a"), set.id);
        a.protocol = Protocol::Telnet;
        a.telnet.host = "old";
        const auto changed = r.m().updateSession(a);
        OK(changed);
        QVERIFY(!changed.value().credentialSetId);  // an SSH password must not go out in clear text by accident
        auto again = changed.value();
        again.credentialSetId = set.id;             // chosen on purpose
        OK(r.m().updateSession(again));
        QCOMPARE(r.m().getSession(a.id).value().credentialSetId, std::optional(set.id));
    }

    void namesAndUserNamesAreChecked() {
        Rig r;
        const auto set = r.set("ops", "");
        CredentialSet twin;
        twin.name = "OPS";
        QCOMPARE(r.m().createCredentialSet(twin).error().code, ErrorCode::Duplicate);
        twin.name = "  ";
        QCOMPARE(r.m().createCredentialSet(twin).error().code, ErrorCode::Validation);
        auto a = r.ssh("a");
        a.ssh.username.clear();
        a.credentialSetId = set.id;
        QVERIFY(!r.m().updateSession(a).ok());  // neither has a user name
        auto edited = set;
        edited.username = "deploy";
        OK(r.m().updateCredentialSet(edited));
        OK(r.m().updateSession(a));
        QCOMPARE(S(r.m().getSession(a.id).value().ssh.username), QStringLiteral("deploy"));  // kept for the day the set goes
        // The set decides while it is there: another name in it is used at once.
        edited.username = "release";
        OK(r.m().updateCredentialSet(edited));
        auto launch = r.m().getSession(a.id).value();
        r.m().resolveCredentialSet(launch);
        QCOMPARE(S(launch.ssh.username), QStringLiteral("release"));
    }

    void deletingASetKeepsItsSessionsUsable() {
        Rig r;
        const auto set = r.set("ops", "deploy");
        OK(r.m().setCredentialSetSecret(set.id, SecureString("x")));
        auto a = r.ssh("a");
        a.ssh.username.clear();
        a.credentialSetId = set.id;
        OK(r.m().updateSession(a));
        r.use(r.ssh("b"), set.id);
        QCOMPARE(r.m().sessionsUsing(set.id).value().size(), size_t(2));
        OK(r.m().deleteCredentialSet(set.id));
        QCOMPARE(r.store->size(), size_t(0));
        QCOMPARE(S(r.m().getSession(a.id).value().ssh.username), QStringLiteral("deploy"));
        QVERIFY(!r.m().getSession(a.id).value().credentialSetId);
        QCOMPARE(S(r.secretOf(a.id)), QStringLiteral("(none)"));
        QCOMPARE(r.m().listCredentialSets().value().size(), size_t(0));
    }

    void aStoreThatRefusesLeavesNoReference() {
        Rig r;
        const auto set = r.set("ops");
        r.store->failWith(CredentialStatus::AccessDenied);
        QVERIFY(!r.m().setCredentialSetSecret(set.id, SecureString("x")).ok());
        r.store->failWith(CredentialStatus::Ok);
        QVERIFY(!r.m().getCredentialSet(set.id).value().credentialRef);
        QCOMPARE(r.m().credentialSetSecretState(set.id).value(), SecretState::None);
    }

    void reconciliationKnowsSets() {
        Rig r;
        const auto set = r.set("ops"), gone = r.set("gone");
        OK(r.m().setCredentialSetSecret(set.id, SecureString("x")));
        OK(r.m().setCredentialSetSecret(gone.id, SecureString("y")));
        (void)r.store->store(r.m().keyFor(newId()), SecureString("orphan"));
        const auto ref = r.m().getCredentialSet(gone.id).value().credentialRef;
        (void)r.store->remove(r.m().keyFor(*ref));  // deleted in Windows' Credential Manager
        auto report = r.m().reconcileCredentials();
        OK(report);
        QCOMPARE(report.value().orphanSecretsRemoved, 1);
        QCOMPARE(report.value().orphanRecordsRemoved, 0);  // a set's record is in use
        QCOMPARE(report.value().setsWithMissingSecret, std::vector<Id>{gone.id});
        QCOMPARE(r.m().credentialSetSecretState(set.id).value(), SecretState::Present);
        QCOMPARE(r.m().credentialSetSecretState(gone.id).value(), SecretState::Missing);
    }

    void anExportHoldsTheNameOnly() {
        Rig r;
        const auto set = r.set("ops team", "set-user-name");
        OK(r.m().setCredentialSetSecret(set.id, SecureString("hunter2-set")));
        r.use(r.ssh("a"), set.id);
        const QByteArray json = exportSessions(r.m());
        QVERIFY(json.contains("ops team"));
        for (const QByteArray& never : {QByteArray("hunter2"), QByteArray("set-user-name"), QByteArray::fromStdString(set.id),
                                        QByteArray::fromStdString(*r.m().getCredentialSet(set.id).value().credentialRef)}) {
            QVERIFY2(!json.contains(never), never.constData());
        }
        const auto parsed = parseExport(json);
        QVERIFY2(parsed.bundle.has_value(), parsed.error.c_str());

        Rig with;  // has a set of that name (in other letters)
        const auto theirs = with.set("OPS Team", "their-user");
        auto report = applyImport(with.m(), *parsed.bundle, planImport(with.m(), *parsed.bundle));
        QCOMPARE(report.sessions, 1);
        QCOMPARE(with.m().listSessions().value().front().credentialSetId, std::optional(theirs.id));
        QVERIFY(report.notes.empty());

        Rig without;
        report = applyImport(without.m(), *parsed.bundle, planImport(without.m(), *parsed.bundle));
        QCOMPARE(report.sessions, 1);
        QVERIFY(!without.m().listSessions().value().front().credentialSetId);
        QCOMPARE(report.notes.size(), size_t(1));
        QVERIFY(S(report.notes.front()).contains(QStringLiteral("ops team")));
    }

    // ---------------------------------------------------------------------------------- several sessions at once

    void onlyCheckedSettingsThatApplyAreWritten() {
        Rig r;
        auto a = r.ssh("a");
        SavedSession telnet;
        telnet.name = "t";
        telnet.protocol = Protocol::Telnet;
        telnet.telnet.host = "t";
        telnet = r.m().createSession(telnet).value();
        BulkChange c;
        c.fields = {BulkField::Port, BulkField::Username, BulkField::TabColor};
        c.values.ssh.port = 2200;
        c.values.ssh.username = "ops";
        c.values.tabColor = TabColor::Teal;
        c.values.ssh.terminalType = "vt100";  // not checked
        const auto rows = previewBulk({a, telnet}, c, {});
        QCOMPARE(rows.size(), size_t(6));
        QCOMPARE(std::ranges::count_if(rows, [](const auto& x) { return !x.applies; }), 1);  // a user name for Telnet
        QCOMPARE(S(rows[1].before), QStringLiteral("22"));
        QCOMPARE(S(rows[1].after), QStringLiteral("2200"));
        OK(r.m().updateSessions({applyBulk(a, c), applyBulk(telnet, c)}));
        const auto a2 = r.m().getSession(a.id).value(), t2 = r.m().getSession(telnet.id).value();
        QCOMPARE(a2.ssh.port, 2200);
        QCOMPARE(S(a2.ssh.username), QStringLiteral("ops"));
        QCOMPARE(S(a2.ssh.terminalType), S(a.ssh.terminalType));
        QCOMPARE(t2.telnet.port, 2200);
        QCOMPARE(t2.tabColor, TabColor::Teal);
        OK(r.m().undoUpdateSessions());
        QCOMPARE(r.m().getSession(a.id).value().ssh.port, 22);
        QCOMPARE(r.m().getSession(telnet.id).value().telnet.port, 23);
        QCOMPARE(r.m().getSession(telnet.id).value().tabColor, TabColor::None);
        QCOMPARE(r.m().undoableSessions(), 0);
        QVERIFY(!r.m().undoUpdateSessions().ok());
    }

    void allOrNothing() {
        Rig r;
        auto a = r.ssh("a"), b = r.ssh("b");
        a.ssh.port = 2200;
        b.credentialSetId = newId();  // does not exist
        const auto status = r.m().updateSessions({a, b});
        QVERIFY(!status.ok());
        QVERIFY2(S(status.error().message).contains(QStringLiteral("\"b\"")), status.error().message.c_str());
        QCOMPARE(r.m().getSession(a.id).value().ssh.port, 22);
        QCOMPARE(r.m().undoableSessions(), 0);
        b.credentialSetId.reset();
        b.ssh.port = 0;  // refused by the validation
        QVERIFY(!r.m().updateSessions({a, b}).ok());
        QCOMPARE(r.m().getSession(a.id).value().ssh.port, 22);
    }

    void undoBringsAPasswordBack() {
        Rig r;
        auto a = r.ssh("a");
        OK(r.m().setSecret(a.id, SecureString("own-of-a")));
        const auto set = r.set("ops");
        OK(r.m().setCredentialSetSecret(set.id, SecureString("of-set")));
        a = r.m().getSession(a.id).value();
        a.credentialSetId = set.id;
        OK(r.m().updateSessions({a}));
        QCOMPARE(S(r.secretOf(a.id)), QStringLiteral("of-set"));
        QCOMPARE(r.store->size(), size_t(2));  // kept for the undo
        OK(r.m().reconcileCredentials());      // and not mistaken for an orphan
        OK(r.m().undoUpdateSessions());
        QCOMPARE(S(r.secretOf(a.id)), QStringLiteral("own-of-a"));
        // Not undone: gone at the latest when the manager closes.
        a = r.m().getSession(a.id).value();
        a.credentialSetId = set.id;
        OK(r.m().updateSessions({a}));
        QCOMPARE(r.store->size(), size_t(2));
        r.reopen();
        QCOMPARE(r.store->size(), size_t(1));
        QCOMPARE(S(r.secretOf(a.id)), QStringLiteral("of-set"));
    }

    void undoIsRefusedAfterALaterEdit() {
        Rig r;
        auto a = r.ssh("a"), b = r.ssh("b");
        a.ssh.port = b.ssh.port = 2200;
        OK(r.m().updateSessions({a, b}));
        OK(r.m().recordLastUsed(a.id));  // connecting is not an edit
        auto later = r.m().getSession(b.id).value();
        later.description = "changed by hand";
        OK(r.m().updateSession(later));
        const auto status = r.m().undoUpdateSessions();
        QVERIFY(!status.ok());
        QVERIFY(S(status.error().message).contains(QStringLiteral("\"b\"")) && !S(status.error().message).contains(QStringLiteral("\"a\"")));
        QCOMPARE(r.m().getSession(a.id).value().ssh.port, 2200);  // nothing changed
        QCOMPARE(S(r.m().getSession(b.id).value().description), QStringLiteral("changed by hand"));
    }

    // M2: one setting of 500 sessions, and undo: 1 s each (Release).
    void fiveHundredSessionsAreFast() {
        Rig r;
        std::vector<SavedSession> all;
        for (int i = 0; i < 500; ++i) all.push_back(r.ssh("host-" + std::to_string(i)));
        for (auto& s : all) s.ssh.port = 2200;
        QElapsedTimer t;
        t.start();
        OK(r.m().updateSessions(all));
        const double change = static_cast<double>(t.nsecsElapsed()) / 1e6;
        t.restart();
        OK(r.m().undoUpdateSessions());
        const double undo = static_cast<double>(t.nsecsElapsed()) / 1e6;
        QCOMPARE(r.m().listSessions().value().front().ssh.port, 22);
        qInfo("500 sessions: changed in %.1f ms, undone in %.1f ms", change, undo);
#ifdef NDEBUG
        QVERIFY2(change <= 1000.0 && undo <= 1000.0, qPrintable(QStringLiteral("%1 / %2").arg(change).arg(undo)));
#endif
    }

    // --------------------------------------------------------------------------------------- default session

    void theDefaultSessionKeepsItsValuesForEveryProtocol() {
        Rig r;
        QCOMPARE(r.m().defaultSession().value().ssh.port, 22);  // nothing stored: the built-in values
        const auto set = r.set("ops");
        SavedSession v;
        v.tabColor = TabColor::Blue;
        v.credentialSetId = set.id;
        v.ssh.port = 2200;
        v.ssh.username = "deploy";
        v.ssh.forwardAgent = true;
        v.ssh.keepaliveEnabled = true;
        v.ssh.keepaliveIntervalSeconds = 45;
        v.telnet.port = 2323;
        v.raw.localEcho = true;
        v.serial.baudRate = 115200;
        v.local.shell = LocalShellKind::WindowsPowerShell;
        OK(r.m().setDefaultSession(v));
        r.reopen();
        const auto d = r.m().defaultSession();
        OK(d);
        const SavedSession& s = d.value();
        QVERIFY(s.name.empty() && s.ssh.host.empty() && s.telnet.host.empty() && s.raw.host.empty() && s.serial.port.empty());
        QVERIFY(s.id.empty() && !s.folderId && !s.credentialRef);
        QCOMPARE(s.tabColor, TabColor::Blue);
        QCOMPARE(s.credentialSetId, std::optional(set.id));
        QCOMPARE(s.ssh.port, 2200);
        QCOMPARE(S(s.ssh.username), QStringLiteral("deploy"));
        QVERIFY(s.ssh.forwardAgent);
        QCOMPARE(s.ssh.keepaliveIntervalSeconds, 45);
        QCOMPARE(s.telnet.port, 2323);
        QVERIFY(s.raw.localEcho);
        QCOMPARE(s.raw.port, 0);
        QCOMPARE(s.serial.baudRate, 115200);
        QCOMPARE(s.local.shell, LocalShellKind::WindowsPowerShell);
        // What it refers to can go.
        OK(r.m().deleteCredentialSet(set.id));
        QVERIFY(!r.m().defaultSession().value().credentialSetId);
        v.ssh.keepaliveIntervalSeconds = -1;
        v.credentialSetId.reset();
        QVERIFY(!r.m().setDefaultSession(v).ok());
        OK(r.m().clearDefaultSession());
        QCOMPARE(r.m().defaultSession().value().ssh.port, 22);
    }

    // Phase 16 part 3: delays and the prompt to wait for belong to a session like its other settings.
    void sendDelaysTravelLikeEverySetting() {
        Rig r;
        SendPacing p;
        p.charDelayMs = 5;
        p.lineDelayMs = 250;
        p.prompt = "router[#>] $";
        p.promptRegex = true;
        p.promptTimeoutMs = 30000;
        auto a = r.ssh("a");
        QVERIFY(a.sendPacing == SendPacing{} && a.sendPacing.immediate());
        a.sendPacing = p;
        OK(r.m().updateSession(a));
        auto created = a;
        created.id.clear();
        created.name = "b";
        OK(r.m().createSession(created));
        r.reopen();
        for (const auto& s : r.m().listSessions().value()) QVERIFY(s.sendPacing == p);
        OK(r.m().duplicateSession(a.id));
        // Several at once, with a text for the preview.
        SavedSession shell;
        shell.name = "shell";
        shell.protocol = Protocol::LocalShell;
        shell = r.m().createSession(shell).value();
        BulkChange c;
        c.fields = {BulkField::Sending};
        c.values.sendPacing = p;
        const auto rows = previewBulk({shell}, c, {});
        QCOMPARE(S(rows[0].before), QStringLiteral("no delay"));
        QCOMPARE(S(rows[0].after), QStringLiteral("5 ms per character, 250 ms per line, waits for \"router[#>] $\""));
        QVERIFY(applyBulk(shell, c).sendPacing == p);
        // The default session, and an export with everything read back.
        SavedSession v;
        v.sendPacing = p;
        OK(r.m().setDefaultSession(v));
        QVERIFY(r.m().defaultSession().value().sendPacing == p);
        const auto parsed = parseExport(exportSessions(r.m()));
        QVERIFY2(parsed.bundle.has_value(), parsed.error.c_str());
        Rig other;
        (void)applyImport(other.m(), *parsed.bundle, planImport(other.m(), *parsed.bundle));
        int with = 0;
        for (const auto& s : other.m().listSessions().value()) with += s.sendPacing == p ? 1 : 0;
        QCOMPARE(with, 3);
        // What makes no sense is refused, as everywhere.
        for (const auto& [character, line, prompt, timeout] : std::vector<std::tuple<int, int, std::string, int>>{
                 {-1, 0, "", 10000}, {1001, 0, "", 10000}, {0, 60001, "", 10000}, {0, 0, "(", 10000}, {0, 0, "#", 50}, {0, 0, std::string(256, 'x'), 10000}}) {
            auto bad = a;
            bad.sendPacing = {character, line, prompt, true, timeout};
            QVERIFY(!r.m().updateSession(bad).ok());
        }
    }

    void aDamagedDefaultSessionIsIgnored() {
        Rig r;
        SavedSession v;
        v.ssh.port = 2200;
        OK(r.m().setDefaultSession(v));
        r.manager.reset();
        {
            auto db = st::storage::Database::open(std::filesystem::path(r.file().toStdWString()));
            db->exec("UPDATE session_defaults SET json = '{\"format\":\"something\"}'");
        }
        r.reopen();
        const auto d = r.m().defaultSession();
        OK(d);
        QCOMPARE(d.value().ssh.port, 22);
    }
};

QTEST_GUILESS_MAIN(SessionSetsTest)
#include "test_session_sets.moc"

// Phase 10 part 6: macros and buttons as data. The model through SessionManager (create, update, names, cascades), the
// vocabulary and its limits, schema v11 (a credential step can hold no text; migration from a version 10 database),
// export format 3 (macros and buttons, never a secret or a credential reference) and the strict importer.
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/Portability.h"
#include "sessions/Schema.h"
#include "sessions/SessionManager.h"
#include "storage/Database.h"
#include "storage/Migrations.h"

using namespace st::sessions;

namespace {

struct Db {
    QTemporaryDir dir;
    std::shared_ptr<st::security::InMemoryCredentialStore> store = std::make_shared<st::security::InMemoryCredentialStore>();
    std::unique_ptr<SessionManager> m;
    Db() {
        auto opened = SessionManager::open(std::filesystem::path(dir.path().toStdWString()) / L"m.db", store);
        m = std::move(opened).value();
    }
};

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

Macro sample(const std::string& name) {
    Macro m;
    m.name = name;
    m.description = "restart the service";
    m.steps = {text("sudo systemctl restart app"), wait("password for", false, 8000), of(MacroStepKind::SendCredential),
               wait("\\$ $", true), key("Ctrl+L"), of(MacroStepKind::Pause, 250), text("systemctl status app --no-pager"),
               of(MacroStepKind::Stop)};
    return m;
}

SavedSession rawSession(const std::string& name) {
    SavedSession s;
    s.name = name;
    s.protocol = Protocol::RawTcp;
    s.raw.host = "10.0.0.7";
    s.raw.port = 2323;
    return s;
}

bool hasError(const std::vector<Issue>& issues, const char* needle) {
    return std::any_of(issues.begin(), issues.end(), [&](const Issue& i) {
        return i.severity == Issue::Severity::Error && i.message.find(needle) != std::string::npos;
    });
}

}  // namespace

class TestMacros : public QObject {
    Q_OBJECT
private slots:
    void macrosAndButtonsAreStoredAndCascade() {
        Db d;
        auto created = d.m->createMacro(sample("Restart app"));
        QVERIFY2(created.ok(), created.ok() ? "" : created.error().message.c_str());
        const Macro m = created.value();
        QVERIFY(isValidId(m.id));
        auto loaded = d.m->getMacro(m.id);
        QVERIFY(loaded.ok());
        QCOMPARE(loaded.value().steps.size(), std::size_t(8));
        QVERIFY(loaded.value().steps == sample("x").steps);
        QCOMPARE(loaded.value().description, std::string("restart the service"));
        // Names are unique, case-insensitively.
        QVERIFY(d.m->createMacro(sample("restart APP")).error().code == ErrorCode::Duplicate);
        // Update replaces the steps.
        Macro edited = m;
        edited.name = "Restart app v2";
        edited.steps = {text("echo hi")};
        QVERIFY(d.m->updateMacro(edited).ok());
        QCOMPARE(d.m->getMacro(m.id).value().steps.size(), std::size_t(1));
        QCOMPARE(d.m->listMacros().value().size(), std::size_t(1));

        // Buttons: a global text button, a session button running the macro.
        const auto session = d.m->createSession(rawSession("router")).value();
        MacroButton global;
        global.label = "uptime";
        global.sendText = "uptime";
        global.appendEnter = true;
        QVERIFY(d.m->createButton(global).ok());
        MacroButton own;
        own.label = "Restart";
        own.action = ButtonAction::RunMacro;
        own.macroId = m.id;
        own.sessionId = session.id;
        auto ownCreated = d.m->createButton(own);
        QVERIFY2(ownCreated.ok(), ownCreated.ok() ? "" : ownCreated.error().message.c_str());
        auto buttons = d.m->listButtons().value();
        QCOMPARE(buttons.size(), std::size_t(2));
        QVERIFY(buttons[0].sortOrder < buttons[1].sortOrder);
        // References must exist.
        MacroButton dangling = own;
        dangling.macroId = newId();
        QCOMPARE(d.m->createButton(dangling).error().code, ErrorCode::NotFound);
        dangling = own;
        dangling.sessionId = newId();
        QCOMPARE(d.m->createButton(dangling).error().code, ErrorCode::NotFound);
        // Deleting the session deletes its buttons; deleting a macro deletes the buttons that run it.
        QVERIFY(d.m->deleteSession(session.id).ok());
        QCOMPARE(d.m->listButtons().value().size(), std::size_t(1));
        own.sessionId.reset();
        QVERIFY(d.m->createButton(own).ok());
        QCOMPARE(d.m->listButtons().value().size(), std::size_t(2));
        QVERIFY(d.m->deleteMacro(m.id).ok());
        QCOMPARE(d.m->listButtons().value().size(), std::size_t(1));
        QCOMPARE(d.m->listButtons().value()[0].label, std::string("uptime"));
    }

    // Only the vocabulary, with its limits: no control characters in text (keys are key steps), known key names only,
    // valid and fast wait patterns, a credential step that carries no text.
    void validationKeepsMacrosToTheVocabulary() {
        QVERIFY(!hasErrors(validate(sample("ok"))));
        Macro m;
        m.name = "m";
        QVERIFY(hasError(validate(m), "at least one step"));
        m.steps = {text("rm -rf /tmp/x\x1b[201~")};
        QVERIFY(hasError(validate(m), "control characters"));
        m.steps = {text("tab\tis fine")};
        QVERIFY(!hasErrors(validate(m)));
        m.steps = {key("Ctrl+Alt+Delete")};
        QVERIFY(hasError(validate(m), "unknown key"));
        for (const auto& name : macroKeyNames()) {
            m.steps = {key(name)};
            QVERIFY2(!hasErrors(validate(m)), name.c_str());
        }
        m.steps = {wait("")};
        QVERIFY(hasErrors(validate(m)));
        m.steps = {wait("(", true)};
        QVERIFY(hasErrors(validate(m)));
        m.steps = {wait("(a+)+$", true)};  // catastrophic backtracking: too slow on the adversarial rows
        QVERIFY(hasErrors(validate(m)));
        m.steps = {wait("ok", false, 50)};
        QVERIFY(hasError(validate(m), "timeout"));
        MacroStep secret = of(MacroStepKind::SendCredential);
        secret.text = "hunter2";
        m.steps = {secret};
        QVERIFY(hasError(validate(m), "credential step has no text"));
        m.steps = {of(MacroStepKind::Pause, 5)};
        QVERIFY(hasError(validate(m), "pause"));
        MacroStep keyEnter = key("Up");
        keyEnter.appendEnter = true;
        m.steps = {keyEnter};
        QVERIFY(hasError(validate(m), "add Enter"));
        m.steps.assign(kMaxMacroSteps + 1, text("x"));
        QVERIFY(hasError(validate(m), "at most 256"));
        // The manager refuses what validation refuses.
        Db d;
        m.steps = {secret};
        QCOMPARE(d.m->createMacro(m).error().code, ErrorCode::Validation);
        // Buttons: exactly one of macro or text.
        MacroButton b;
        b.label = "x";
        QVERIFY(hasError(validate(b), "empty"));
        b.sendText = "ls\x1b[A";
        QVERIFY(hasError(validate(b), "control characters"));
        b.sendText = "conf t\nexit";  // several lines are fine since 1.2
        QVERIFY(!hasError(validate(b), ""));
        b.sendText = "ls";
        b.macroId = newId();
        QVERIFY(hasError(validate(b), "runs no macro"));
        b.action = ButtonAction::RunMacro;
        QVERIFY(hasError(validate(b), "sends no text"));
        b.sendText.clear();
        QVERIFY(!hasErrors(validate(b)));
        b.label = std::string(256, 'x');
        QVERIFY(hasError(validate(b), "too long"));
    }

    // Schema v11: the database itself refuses a credential step with text and a button with both or neither action.
    void schemaElevenEnforcesItsRules() {
        QTemporaryDir dir;
        auto db = st::storage::Database::open(std::filesystem::path(dir.path().toStdWString()) / L"s.db");
        (void)st::storage::migrate(*db, sessionMigrations());
        const std::string m = newId();
        db->exec("INSERT INTO macros(id, name, created_at, modified_at) VALUES ('" + m + "', 'M', 1, 1)");
        db->exec("INSERT INTO macro_steps(macro_id, position, kind) VALUES ('" + m + "', 0, 'credential')");
        QVERIFY_THROWS_EXCEPTION(st::storage::StorageError,
                                 db->exec("INSERT INTO macro_steps(macro_id, position, kind, text) VALUES ('" + m + "', 1, 'credential', 'pw')"));
        QVERIFY_THROWS_EXCEPTION(st::storage::StorageError,
                                 db->exec("INSERT INTO macro_steps(macro_id, position, kind) VALUES ('" + m + "', 2, 'shell')"));
        QVERIFY_THROWS_EXCEPTION(st::storage::StorageError,
                                 db->exec("INSERT INTO macros(id, name, created_at, modified_at) VALUES ('" + newId() + "', 'm', 1, 1)"));  // NOCASE
        QVERIFY_THROWS_EXCEPTION(st::storage::StorageError,
                                 db->exec("INSERT INTO commands(id, folder_id, label, action, macro_id, send_text, created_at, modified_at) VALUES ('" +
                                          newId() + "', '" + kButtonBarFolderId + "', 'b', 'macro', '" + m + "', 'ls', 1, 1)"));
        QVERIFY_THROWS_EXCEPTION(st::storage::StorageError,
                                 db->exec("INSERT INTO commands(id, folder_id, label, action, created_at, modified_at) VALUES ('" + newId() + "', '" + kButtonBarFolderId +
                                          "', 'b', 'macro', 1, 1)"));
        db->exec("INSERT INTO commands(id, folder_id, label, action, macro_id, created_at, modified_at) VALUES ('" + newId() + "', '" + kButtonBarFolderId + "', 'b', 'macro', '" + m +
                 "', 1, 1)");  // and this is how it is right
        db->exec("DELETE FROM macros WHERE id = '" + m + "'");
        QCOMPARE(db->queryInt("SELECT count(*) FROM macro_steps").value_or(-1), std::int64_t(0));  // steps cascade
    }

    // A version 10 database (Phase 10 part 4) upgrades to v11 without touching its sessions.
    void versionTenUpgradesToEleven() {
        QTemporaryDir dir;
        const auto path = std::filesystem::path(dir.path().toStdWString()) / L"v10.db";
        const std::string session = newId();
        {
            auto db = st::storage::Database::open(path);
            auto all = sessionMigrations();
            all.resize(10);
            st::storage::migrate(*db, all);
            db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('" + session + "', 't', 'telnet', 1, 1)");
            db->exec("INSERT INTO telnet_settings(session_id, host, port, terminal_type, connect_timeout_s) VALUES ('" + session +
                     "', 'h', 23, 'vt100', 10)");
        }
        auto db = st::storage::Database::open(path);
        const auto r = st::storage::migrate(*db, sessionMigrations());
        QCOMPARE(r.fromVersion, 10);
        QCOMPARE(r.toVersion, static_cast<int>(sessionMigrations().size()));
        QCOMPARE(db->queryInt("SELECT count(*) FROM telnet_settings").value_or(-1), std::int64_t(1));
        for (const char* table : {"macros", "macro_steps", "commands", "command_folders"}) {
            QCOMPARE(db->queryInt(std::string("SELECT count(*) FROM sqlite_master WHERE type='table' AND name='") + table + "'").value_or(0),
                     std::int64_t(1));
        }
        QVERIFY(!db->queryText("PRAGMA foreign_key_check").has_value());
    }

    // Export format 3 carries macros and buttons and never a secret or a credential reference; an import recreates them
    // (a session button with its imported session) and importing the same file again adds nothing.
    void exportAndImportCarryMacrosAndButtonsWithoutSecrets() {
        Db a;
        const auto session = a.m->createSession(rawSession("router")).value();
        QVERIFY(a.m->setSecret(session.id, st::security::SecureString("SECRET-MACRO-77")).ok());
        const auto credentialRef = *a.m->getSession(session.id).value().credentialRef;
        const auto macro = a.m->createMacro(sample("Restart app")).value();
        MacroButton global;
        global.label = "uptime";
        global.sendText = "uptime";
        global.appendEnter = true;
        QVERIFY(a.m->createButton(global).ok());
        MacroButton own;
        own.label = "Restart";
        own.action = ButtonAction::RunMacro;
        own.macroId = macro.id;
        own.sessionId = session.id;
        QVERIFY(a.m->createButton(own).ok());

        const QByteArray json = exportSessions(*a.m);
        QVERIFY(!json.contains("SECRET-MACRO-77"));
        QVERIFY(!json.contains(QByteArray::fromStdString(credentialRef)));
        QVERIFY(json.contains("\"version\": " + QByteArray::number(kExportVersion)));
        QVERIFY(json.contains("\"kind\": \"credential\""));
        QVERIFY(json.contains("\"macro\": \"Restart app\""));

        Db b;
        auto parsed = parseExport(json);
        QVERIFY2(parsed.bundle, parsed.error.c_str());
        QCOMPARE(parsed.bundle->macros.size(), std::size_t(1));
        QCOMPARE(parsed.bundle->buttons.size(), std::size_t(2));
        QVERIFY(std::any_of(parsed.bundle->notes.begin(), parsed.bundle->notes.end(),
                            [](const std::string& n) { return n.find("Nothing runs now") != std::string::npos; }));
        const auto plan = planImport(*b.m, *parsed.bundle);
        const auto report = applyImport(*b.m, *parsed.bundle, plan);
        QVERIFY2(report.errors.empty(), report.errors.empty() ? "" : report.errors.front().c_str());
        QCOMPARE(report.macros, 1);
        QCOMPARE(report.buttons, 2);
        const auto imported = b.m->listMacros().value();
        QCOMPARE(imported.size(), std::size_t(1));
        QVERIFY(imported[0].steps == sample("x").steps);
        const auto importedSession = b.m->listSessions().value().at(0);
        QVERIFY(!importedSession.credentialRef);  // the secret stayed on the exporting machine
        const auto buttons = b.m->listButtons().value();
        const auto sessionButton = std::find_if(buttons.begin(), buttons.end(), [](const MacroButton& x) { return x.sessionId.has_value(); });
        QVERIFY(sessionButton != buttons.end());
        QCOMPARE(*sessionButton->sessionId, importedSession.id);
        QCOMPARE(*sessionButton->macroId, imported[0].id);

        // Again: the macro and the global button are already there, the session is a conflict (skipped by default) and
        // its button goes with it. Nothing is added.
        const auto again = planImport(*b.m, *parsed.bundle);
        const auto existing = std::count_if(again.items.begin(), again.items.end(), [](const ImportPlan::Item& i) {
            return (i.kind == ImportPlan::Kind::Macro || i.kind == ImportPlan::Kind::Button) && i.status == ImportPlan::Status::Existing;
        });
        QCOMPARE(existing, 2);  // the macro and the global button (the Default profile is "already there" too)
        const auto second = applyImport(*b.m, *parsed.bundle, again);
        QVERIFY(second.errors.empty());
        QCOMPARE(second.macros + second.buttons + second.sessions, 0);
        QCOMPARE(b.m->listButtons().value().size(), std::size_t(2));
        QCOMPARE(b.m->listMacros().value().size(), std::size_t(1));
    }

    // The importer is strict: a credential step with text, an unknown step kind, a button for a missing session, too
    // many steps are refused outright; a step outside the vocabulary limits is shown as invalid and never imported.
    // Phase 11 review fix 4: a "Send saved password" step sends a secret, so it must answer a prompt the macro waited
    // for: it has to come directly after a wait step. Validation, the manager and the import plan all refuse anything
    // else (a recorded macro, an edited one or a file from elsewhere).
    void credentialStepsMustDirectlyFollowAWait() {
        const MacroStep cred = of(MacroStepKind::SendCredential);
        Macro m;
        m.name = "m";
        for (const auto& steps : std::vector<std::vector<MacroStep>>{
                 {cred},
                 {text("sudo -v"), cred},
                 {wait("Password:"), of(MacroStepKind::Pause, 500), cred},
                 {wait("Password:"), key("Enter"), cred},
                 {wait("Password:"), cred, cred},
             }) {
            m.steps = steps;
            QVERIFY2(hasError(validate(m), "directly follow a wait step"), std::to_string(steps.size()).c_str());
        }
        m.steps = {text("sudo -v"), wait("password for"), cred, wait("password for"), cred};
        QVERIFY(!hasErrors(validate(m)));
        Db d;
        m.steps = {text("sudo -v"), cred};
        QCOMPARE(d.m->createMacro(m).error().code, ErrorCode::Validation);
        // An imported macro with a credential step that answers no prompt is listed as invalid and not imported.
        const QJsonObject imported{{"format", "securet-sessions"},
                                   {"version", 3},
                                   {"macros", QJsonArray{QJsonObject{{"name", "blind"},
                                                                     {"steps", QJsonArray{QJsonObject{{"kind", "text"}, {"text", "su -"}},
                                                                                          QJsonObject{{"kind", "credential"}}}}}}}};
        const auto parsed = parseExport(QJsonDocument(imported).toJson());
        QVERIFY2(parsed.bundle, parsed.error.c_str());
        const auto plan = planImport(*d.m, *parsed.bundle);
        QCOMPARE(plan.count(ImportPlan::Status::Invalid), 1);
        QVERIFY2(QString::fromStdString(plan.items.at(0).problem).contains("directly follow a wait step"), plan.items.at(0).problem.c_str());
        QCOMPARE(applyImport(*d.m, *parsed.bundle, plan).macros, 0);
    }

    void hostileImportsAreRefused() {
        auto reject = [](const char* json, const char* needle) {
            const auto r = parseExport(QByteArray(json));
            if (r.bundle) return false;
            return r.error.find(needle) != std::string::npos;
        };
        QVERIFY(reject(R"({"format":"securet-sessions","version":3,"macros":[{"name":"m","steps":[{"kind":"credential","text":"pw"}]}]})", "carries text"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":3,"macros":[{"name":"m","steps":[{"kind":"exec","text":"calc"}]}]})", "unknown value"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":3,"macros":[{"name":"m","steps":[{"text":"ls"}]}]})", "no kind"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":3,"buttons":[{"label":"b","action":"text","text":"x","session":"nope"}]})", "missing session"));
        QVERIFY(reject(R"({"format":"securet-sessions","version":3,"macros":[{"name":"m"},{"name":"M"}]})", "duplicate macro"));
        QByteArray many = R"({"format":"securet-sessions","version":3,"macros":[{"name":"m","steps":[)";
        for (int i = 0; i < 300; ++i) many += QByteArray(i ? "," : "") + R"({"kind":"stop"})";
        many += "]}]}";
        QVERIFY(reject(many.constData(), "too many entries"));
        // Parsed, but invalid by the vocabulary: listed as invalid and skipped.
        const QJsonObject badStep{{"kind", "text"}, {"text", QStringLiteral("ls") + QChar(0x1b) + QStringLiteral("[201~")}};  // ESC in text
        const QJsonObject invalid{{"format", "securet-sessions"},
                                  {"version", 3},
                                  {"macros", QJsonArray{QJsonObject{{"name", "bad"}, {"steps", QJsonArray{badStep}}}}},
                                  {"buttons", QJsonArray{QJsonObject{{"label", "b"}, {"action", "macro"}, {"macro", "missing"}}}}};
        const auto parsed = parseExport(QJsonDocument(invalid).toJson());
        QVERIFY2(parsed.bundle, parsed.error.c_str());
        Db d;
        const auto plan = planImport(*d.m, *parsed.bundle);
        QCOMPARE(plan.count(ImportPlan::Status::Invalid), 2);
        const auto report = applyImport(*d.m, *parsed.bundle, plan);
        QCOMPARE(report.macros + report.buttons, 0);
        QVERIFY(d.m->listMacros().value().empty());
    }
};

QTEST_GUILESS_MAIN(TestMacros)
#include "test_macros.moc"

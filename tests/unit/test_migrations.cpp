// Migration mechanism and the real v1 schema: new database, upgrade paths, rollback, refusal of
// incompatible databases, and the integrity rules the schema enforces itself.
#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>
#include <map>

#include "sessions/Model.h"
#include "sessions/Schema.h"
#include "storage/Migrations.h"

using namespace st::storage;

namespace {

int latestVersion() { return static_cast<int>(st::sessions::sessionMigrations().size()); }

std::filesystem::path pathIn(const QTemporaryDir& dir, const char* name) { return std::filesystem::path(dir.filePath(name).toStdWString()); }

QByteArray hashOf(const std::filesystem::path& p) {
    QFile f(QString::fromStdWString(p.wstring()));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
}

std::vector<Migration> chain(int upTo, bool breakLast = false) {
    std::vector<Migration> all = {
        {1, "create items", [](Database& db) { db.exec("CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT NOT NULL)"); }},
        {2, "add colour and backfill",
         [](Database& db) {
             db.exec("ALTER TABLE items ADD COLUMN colour TEXT");
             db.exec("UPDATE items SET colour = 'red' WHERE colour IS NULL");
         }},
        {3, "index on colour", [](Database& db) { db.exec("CREATE INDEX idx_items_colour ON items(colour)"); }},
        {4, "second table",
         [](Database& db) { db.exec("CREATE TABLE tags(id INTEGER PRIMARY KEY, item_id INTEGER NOT NULL REFERENCES items(id))"); }},
    };
    all.resize(static_cast<std::size_t>(upTo));
    if (breakLast) {
        all.back().apply = [](Database& db) {
            db.exec("CREATE TABLE half_done(x INTEGER)");  // must be rolled back together with the failure
            db.exec("THIS IS NOT SQL");
        };
    }
    return all;
}

QString text(Database& db, const char* sql) { return QString::fromStdString(db.queryText(sql).value_or("<null>")); }
QString text(Database& db, const std::string& sql) { return text(db, sql.c_str()); }

template <class F>
ErrorKind kindOf(F&& f) {
    try {
        f();
    } catch (const StorageError& e) {
        return e.kind();
    }
    return static_cast<ErrorKind>(-1);
}

}  // namespace

class TestMigrations : public QObject {
    Q_OBJECT
private slots:
    void newDatabaseIsBuiltToTheLatestVersion() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        QCOMPARE(currentSchemaVersion(*db), 0);
        const auto r = migrate(*db, chain(3));
        QCOMPARE(r.fromVersion, 0);
        QCOMPARE(r.toVersion, 3);
        QCOMPARE(r.applied, (std::vector<int>{1, 2, 3}));
        QVERIFY(r.backup.empty());  // nothing to protect in a brand-new database
        QCOMPARE(currentSchemaVersion(*db), 3);
        QCOMPARE(db->queryInt("PRAGMA application_id").value_or(0), std::int64_t(kApplicationId));
        QCOMPARE(db->queryInt("SELECT count(*) FROM schema_version").value_or(0), std::int64_t(3));
    }

    void rerunningDoesNothing() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        (void)migrate(*db, chain(3));
        const auto again = migrate(*db, chain(3));
        QVERIFY(again.applied.empty());
        QCOMPARE(again.toVersion, 3);
    }

    void upgradeKeepsDataTransformsItAndTakesABackup() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "a.db");
        {
            auto db = Database::open(path);
            (void)migrate(*db, chain(1));
            db->exec("INSERT INTO items(name) VALUES ('a'), ('b'), ('c')");
        }
        auto db = Database::open(path);
        const auto r = migrate(*db, chain(4));
        QCOMPARE(r.fromVersion, 1);
        QCOMPARE(r.applied, (std::vector<int>{2, 3, 4}));
        QCOMPARE(db->queryInt("SELECT count(*) FROM items WHERE colour = 'red'").value_or(0), std::int64_t(3));  // data migrated
        QCOMPARE(text(*db, "SELECT name FROM sqlite_master WHERE name = 'idx_items_colour'"), QString("idx_items_colour"));
        QVERIFY(!r.backup.empty());
        QVERIFY(r.backup.filename().string().find(".bak-v1-") != std::string::npos);
        // The backup is the pre-upgrade database: it still has three rows and no 'colour' column.
        OpenOptions ro;
        ro.readOnly = true;
        auto backup = Database::open(r.backup, ro);
        QCOMPARE(backup->queryInt("SELECT count(*) FROM items").value_or(0), std::int64_t(3));
        QCOMPARE(currentSchemaVersion(*backup), 1);
        QVERIFY(kindOf([&] { (void)backup->queryInt("SELECT count(colour) FROM items"); }) != static_cast<ErrorKind>(-1));
    }

    void backupsAreLimited() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "a.db");
        {
            auto db = Database::open(path);
            (void)migrate(*db, chain(1));
        }
        MigrationOptions o;
        o.keepBackups = 2;
        for (int v = 2; v <= 4; ++v) {
            auto db = Database::open(path);
            (void)migrate(*db, chain(v), o);
        }
        int backups = 0;
        for (const auto& e : std::filesystem::directory_iterator(path.parent_path())) {
            if (e.path().filename().string().find("a.db.bak-v") == 0) ++backups;
        }
        QCOMPARE(backups, 2);
    }

    void failingStepIsRolledBackAndEarlierStepsStay() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "a.db");
        {
            auto db = Database::open(path);
            (void)migrate(*db, chain(1));
            db->exec("INSERT INTO items(name) VALUES ('keep me')");
        }
        {
            auto db = Database::open(path);
            try {
                (void)migrate(*db, chain(3, /*breakLast=*/true));
                QFAIL("expected the migration to fail");
            } catch (const StorageError& e) {
                QCOMPARE(e.kind(), ErrorKind::Migration);
                QVERIFY(std::string(e.what()).find("version 3") != std::string::npos);
            }
            QCOMPARE(currentSchemaVersion(*db), 2);  // v2 was committed before v3 failed
            QCOMPARE(db->queryInt("SELECT count(*) FROM sqlite_master WHERE name = 'half_done'").value_or(1), std::int64_t(0));
            QVERIFY(!db->inTransaction());
            QCOMPARE(db->queryInt("SELECT count(*) FROM items").value_or(0), std::int64_t(1));
        }
        // After the cause is fixed the same database continues from where it stopped.
        auto db = Database::open(path);
        const auto r = migrate(*db, chain(4));
        QCOMPARE(r.applied, (std::vector<int>{3, 4}));
        QCOMPARE(currentSchemaVersion(*db), 4);
    }

    void databaseFromANewerVersionIsRefusedAndNotModified() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "a.db");
        {
            auto db = Database::open(path);
            (void)migrate(*db, chain(4));
        }
        const auto before = hashOf(path);
        {
            auto db = Database::open(path);
            QCOMPARE(kindOf([&] { (void)migrate(*db, chain(2)); }), ErrorKind::IncompatibleSchema);
        }
        QCOMPARE(hashOf(path), before);
    }

    void partiallyMigratedOrTamperedHistoryIsRefused() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        (void)migrate(*db, chain(3));
        db->exec("DELETE FROM schema_version WHERE version = 2");  // gap in the history
        QCOMPARE(kindOf([&] { (void)migrate(*db, chain(3)); }), ErrorKind::IncompatibleSchema);
        QCOMPARE(kindOf([&] { (void)currentSchemaVersion(*db); }), ErrorKind::IncompatibleSchema);
        db->exec("DELETE FROM schema_version");
        QCOMPARE(kindOf([&] { (void)currentSchemaVersion(*db); }), ErrorKind::IncompatibleSchema);
    }

    void foreignDatabasesAreNeverTouched() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "other.db");
        {
            OpenOptions plain;
            plain.preferWal = false;  // someone else's database: ordinary rollback-journal mode
            auto db = Database::open(path, plain);
            db->exec("CREATE TABLE someone_elses(id INTEGER PRIMARY KEY, data TEXT)");
            db->exec("INSERT INTO someone_elses(data) VALUES ('precious')");
        }
        const auto before = hashOf(path);
        auto db = Database::open(path);
        QCOMPARE(kindOf([&] { (void)migrate(*db, chain(1)); }), ErrorKind::IncompatibleSchema);
        db.reset();
        QCOMPARE(hashOf(path), before);  // not even converted to WAL
        auto again = Database::open(path);
        QCOMPARE(QString::fromStdString(again->journalMode()), QString("delete"));
        QCOMPARE(again->queryInt("SELECT count(*) FROM someone_elses").value_or(0), std::int64_t(1));
        QCOMPARE(again->queryInt("SELECT count(*) FROM sqlite_master WHERE name = 'schema_version'").value_or(1), std::int64_t(0));
    }

    void differentApplicationIdIsRefused() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        (void)migrate(*db, chain(1));
        db->exec("PRAGMA application_id = 12345");
        QCOMPARE(kindOf([&] { (void)migrate(*db, chain(1)); }), ErrorKind::IncompatibleSchema);
    }

    void invalidMigrationListsAreProgrammingErrors() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        auto gap = chain(3);
        gap.erase(gap.begin() + 1);  // versions 1, 3
        QCOMPARE(kindOf([&] { (void)migrate(*db, gap); }), ErrorKind::Misuse);
        auto noFn = chain(2);
        noFn[1].apply = nullptr;
        QCOMPARE(kindOf([&] { (void)migrate(*db, noFn); }), ErrorKind::Misuse);
        QCOMPARE(currentSchemaVersion(*db), 0);  // nothing was applied
    }

    // ----------------------------------------------------- the real schema (version 1)
    void realSchemaUpgradesFromVersionOneKeepingData() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "v1.db");
        {
            auto db = Database::open(path);
            auto all = st::sessions::sessionMigrations();
            all.resize(1);  // a database as Phase 4 created it
            migrate(*db, all);
            db->exec("INSERT INTO application_settings(key, value, modified_at) VALUES ('keep', 'me', 0)");
        }
        auto db = Database::open(path);
        const auto r = migrate(*db, st::sessions::sessionMigrations());
        QCOMPARE(r.fromVersion, 1);
        QCOMPARE(r.toVersion, latestVersion());
        QVERIFY(!r.backup.empty());
        QCOMPARE(db->queryInt("SELECT count(*) FROM pragma_table_info('ssh_settings') WHERE name='sftp_start_path'").value_or(0), std::int64_t(1));  // a backup of the v1 file was taken first
        QCOMPARE(db->queryInt("SELECT count(*) FROM application_settings WHERE key='keep'").value_or(0), std::int64_t(1));
        QCOMPARE(db->queryInt("SELECT count(*) FROM workspace_state").value_or(-1), std::int64_t(0));
        QCOMPARE(db->queryInt("SELECT count(*) FROM pragma_table_info('ssh_settings') WHERE name='forwarding_autostart'").value_or(0), std::int64_t(1));
        QCOMPARE(db->queryInt("SELECT count(*) FROM pragma_table_info('sessions') WHERE name='favorite'").value_or(0), std::int64_t(1));
        for (const char* table : {"forwarding_rules", "jump_hops"}) {
            QCOMPARE(db->queryInt(std::string("SELECT count(*) FROM sqlite_master WHERE type='table' AND name='") + table + "'").value_or(0), std::int64_t(1));
        }
    }

    void phase6DatabaseWithSessionsMigratesToVersionFiveWithoutLosingAnything() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "v3.db");
        {
            auto db = Database::open(path);
            auto all = st::sessions::sessionMigrations();
            all.resize(3);  // exactly what Phase 6 created
            migrate(*db, all);
            const auto now = 1000;
            db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('11111111-1111-1111-1111-111111111111', 'old', 'ssh', " + std::to_string(now) + ", " + std::to_string(now) + ")");
            db->exec("INSERT INTO ssh_settings(session_id, host, port, username, auth_method, host_key_policy, terminal_type, connect_timeout_s, keepalive_enabled, keepalive_interval_s, keepalive_count_max, sftp_start_path) VALUES ('11111111-1111-1111-1111-111111111111', 'h', 22, 'u', 'automatic', 'ask', 'xterm', 15, 1, 30, 3, '/srv')");
        }
        auto db = Database::open(path);
        const auto r = migrate(*db, st::sessions::sessionMigrations());
        QCOMPARE(r.fromVersion, 3);
        QCOMPARE(r.toVersion, latestVersion());
        QVERIFY(!r.backup.empty());
        QCOMPARE(text(*db, "SELECT sftp_start_path FROM ssh_settings"), QString("/srv"));
        QCOMPARE(db->queryInt("SELECT favorite FROM sessions WHERE id='11111111-1111-1111-1111-111111111111'").value_or(-1), std::int64_t(0));
        QCOMPARE(db->queryInt("SELECT forwarding_autostart FROM ssh_settings").value_or(-1), std::int64_t(0));  // listeners are opt-in
        QCOMPARE(db->queryInt("SELECT count(*) FROM forwarding_rules").value_or(-1), std::int64_t(0));
        QVERIFY(!db->queryText("PRAGMA foreign_key_check").has_value());
    }

    // Migration 7 (Phase 9): reconnect policy columns. Existing SSH sessions keep today's behaviour (off, 8 attempts).
    void version7AddsReconnectPolicyWithOffAsDefault() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "v6.db");
        {
            auto db = Database::open(path);
            auto all = st::sessions::sessionMigrations();
            all.resize(6);  // exactly what Phase 8b created
            migrate(*db, all);
            db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('44444444-4444-4444-8444-444444444444', 'srv', 'ssh', 1, 1)");
            db->exec("INSERT INTO ssh_settings(session_id, host, port, username, auth_method, host_key_policy, terminal_type, connect_timeout_s, keepalive_enabled, keepalive_interval_s, keepalive_count_max) VALUES ('44444444-4444-4444-8444-444444444444', 'h', 22, 'u', 'automatic', 'ask', 'xterm', 15, 1, 30, 3)");
        }
        auto db = Database::open(path);
        const auto r = migrate(*db, st::sessions::sessionMigrations());
        QCOMPARE(r.fromVersion, 6);
        QVERIFY(r.toVersion >= 7);
        QCOMPARE(text(*db, "SELECT reconnect_mode FROM ssh_settings"), QString("off"));
        QCOMPARE(db->queryInt("SELECT reconnect_max_attempts FROM ssh_settings").value_or(-1), std::int64_t(8));
        bool rejected = false;
        try {
            db->exec("UPDATE ssh_settings SET reconnect_mode = 'always'");
        } catch (const std::exception&) {
            rejected = true;
        }
        QVERIFY2(rejected, "the CHECK constraint must reject unknown modes");
        // Migration 8: agent forwarding, off for every existing session.
        QCOMPARE(db->queryInt("SELECT forward_agent FROM ssh_settings").value_or(-1), std::int64_t(0));
    }

    // Migration 6 rebuilds terminal_profiles (a CHECK constraint cannot be widened in SQLite). With foreign keys
    // enforced, dropping the old table would set every sessions.profile_id to NULL; the migration must put them back.
    void version6KeepsProfileAssignmentsAndAddsDefaults() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "v5.db");
        const std::string sessionId = "22222222-2222-4222-8222-222222222222";
        const std::string profileId = "33333333-3333-4333-8333-333333333333";
        {
            auto db = Database::open(path);
            auto all = st::sessions::sessionMigrations();
            all.resize(5);  // exactly what Phase 8a created
            migrate(*db, all);
            db->exec("INSERT INTO terminal_profiles(id, name, font_family, font_point_size, scrollback_lines, copy_on_select, color_scheme, "
                     "created_at, modified_at) VALUES ('" + profileId + "', 'Ops', 'Consolas', 13.5, 5000, 1, 'light', 1, 2)");
            db->exec("INSERT INTO sessions(id, name, protocol, profile_id, created_at, modified_at) VALUES ('" + sessionId +
                     "', 'uses ops', 'local', '" + profileId + "', 1, 1)");
        }
        auto db = Database::open(path);
        const auto r = migrate(*db, st::sessions::sessionMigrations());
        QCOMPARE(r.fromVersion, 5);
        QCOMPARE(r.toVersion, latestVersion());
        QCOMPARE(text(*db, "SELECT profile_id FROM sessions WHERE id='" + sessionId + "'"), QString::fromStdString(profileId));
        QCOMPARE(text(*db, "SELECT font_family || '/' || font_point_size || '/' || scrollback_lines || '/' || copy_on_select || '/' || "
                           "color_scheme FROM terminal_profiles WHERE id='" + profileId + "'"),
                 QString("Consolas/13.5/5000/1/light"));
        QCOMPARE(text(*db, "SELECT cursor_shape || '/' || cursor_blink || '/' || bell_mode || '/' || terminal_type || '/' || "
                           "log_auto_start || '/' || log_format || '/' || log_timestamps || '/' || log_file_template "
                           "FROM terminal_profiles WHERE id='" + profileId + "'"),
                 QString("block/1/visual/xterm-256color/0/raw/0/%S_%Y%M%D-%h%m%s.log"));
        QCOMPARE(db->queryInt("SELECT count(*) FROM sqlite_master WHERE type='index' AND name='uq_profiles_name'").value_or(0), std::int64_t(1));
        QCOMPARE(db->queryInt("SELECT count(*) FROM sqlite_master WHERE name LIKE '%v6%'").value_or(-1), std::int64_t(0));
        QVERIFY(!db->queryText("PRAGMA foreign_key_check").has_value());
        // The widened and the new CHECKs hold.
        db->exec("UPDATE terminal_profiles SET color_scheme = 'solarized-dark', bell_mode = 'audible' WHERE id='" + profileId + "'");
        QVERIFY_THROWS_EXCEPTION(StorageError, db->exec("UPDATE terminal_profiles SET color_scheme = 'neon' WHERE id='" + profileId + "'"));
        QVERIFY_THROWS_EXCEPTION(StorageError, db->exec("UPDATE terminal_profiles SET terminal_type = 'linux' WHERE id='" + profileId + "'"));
        QVERIFY_THROWS_EXCEPTION(StorageError, db->exec("UPDATE terminal_profiles SET log_file_template = '' WHERE id='" + profileId + "'"));
        // Deleting the profile still releases the session (ON DELETE SET NULL survived the rebuild).
        db->exec("DELETE FROM terminal_profiles WHERE id='" + profileId + "'");
        QCOMPARE(db->queryInt("SELECT count(*) FROM sessions WHERE id='" + sessionId + "' AND profile_id IS NULL").value_or(0), std::int64_t(1));
    }

    // Migration 10 (Phase 10) rebuilds `sessions` to widen its protocol CHECK. Every table that refers to a session
    // cascades on delete, so the rebuild runs with foreign keys off; nothing may be lost and enforcement must be back on.
    void version10RebuildsSessionsWithoutLosingChildRows() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "v9.db");
        const std::string ssh = "55555555-5555-4555-8555-555555555555";
        const std::string local = "66666666-6666-4666-8666-666666666666";
        const std::string profile = "77777777-7777-4777-8777-777777777777";
        {
            auto db = Database::open(path);
            auto all = st::sessions::sessionMigrations();
            all.resize(9);  // exactly what Phase 9 created
            migrate(*db, all);
            db->exec("INSERT INTO terminal_profiles(id, name, created_at, modified_at) VALUES ('" + profile + "', 'P', 1, 1)");
            db->exec("INSERT INTO sessions(id, name, protocol, profile_id, favorite, last_used_at, created_at, modified_at) VALUES ('" + ssh +
                     "', 'srv', 'ssh', '" + profile + "', 1, 42, 1, 2)");
            db->exec("INSERT INTO ssh_settings(session_id, host, port, username, auth_method, host_key_policy, terminal_type, connect_timeout_s, "
                     "keepalive_enabled, keepalive_interval_s, keepalive_count_max, reconnect_mode, startup_command) VALUES ('" + ssh +
                     "', 'h', 2222, 'u', 'password', 'ask', 'xterm', 15, 1, 30, 3, 'automatic', 'top')");
            db->exec("INSERT INTO session_environment(session_id, position, name, value) VALUES ('" + ssh + "', 0, 'LANG', 'C')");
            db->exec("INSERT INTO logon_actions(session_id, position, expect, send_kind, send_text) VALUES ('" + ssh + "', 0, 'login:', 'text', 'me')");
            db->exec("INSERT INTO forwarding_rules(id, session_id, name, kind, bind_address, bind_port, dest_host, dest_port, enabled, "
                     "allow_external_bind, sort_order, created_at, modified_at) VALUES ('" + st::sessions::newId() + "', '" + ssh +
                     "', 'db', 'local', '127.0.0.1', 5432, 'db', 5432, 1, 0, 0, 1, 1)");
            db->exec("INSERT INTO jump_hops(session_id, position, host, port, username, auth_methods) VALUES ('" + ssh + "', 0, 'bastion', 22, 'j', 'agent')");
            db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('" + local + "', 'sh', 'local', 1, 1)");
            db->exec("INSERT INTO local_settings(session_id, shell_kind, working_dir_mode) VALUES ('" + local + "', 'cmd', 'home')");
            db->exec("INSERT INTO session_environment(session_id, position, name, value) VALUES ('" + local + "', 0, 'X', NULL)");
        }
        auto db = Database::open(path);
        const auto r = migrate(*db, st::sessions::sessionMigrations());
        QCOMPARE(r.fromVersion, 9);
        QCOMPARE(r.toVersion, latestVersion());
        for (const char* table : {"ssh_settings", "local_settings", "logon_actions", "forwarding_rules", "jump_hops"}) {
            QCOMPARE(db->queryInt(std::string("SELECT count(*) FROM ") + table).value_or(-1), std::int64_t(1));
        }
        QCOMPARE(db->queryInt("SELECT count(*) FROM session_environment").value_or(-1), std::int64_t(2));
        QCOMPARE(text(*db, "SELECT name || '/' || protocol || '/' || profile_id || '/' || favorite || '/' || last_used_at FROM sessions WHERE id='" + ssh + "'"),
                 QString::fromStdString("srv/ssh/" + profile + "/1/42"));
        QCOMPARE(text(*db, "SELECT port || '/' || reconnect_mode || '/' || startup_command FROM ssh_settings"), QString("2222/automatic/top"));
        QVERIFY(!db->queryText("PRAGMA foreign_key_check").has_value());
        QCOMPARE(db->queryInt("PRAGMA foreign_keys").value_or(0), std::int64_t(1));  // enforcement is back on
        for (const char* index : {"idx_sessions_folder", "idx_sessions_favorite", "uq_sessions_folder_name", "idx_sessions_profile"}) {
            QCOMPARE(db->queryInt(std::string("SELECT count(*) FROM sqlite_master WHERE type='index' AND name='") + index + "'").value_or(0),
                     std::int64_t(1));
        }
        QCOMPARE(db->queryInt("SELECT count(*) FROM sqlite_master WHERE name LIKE '%v10%'").value_or(-1), std::int64_t(0));
        // The widened CHECK accepts the new protocols and still rejects unknown ones.
        const std::string telnet = st::sessions::newId();
        db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('" + telnet + "', 't', 'telnet', 1, 1)");
        db->exec("INSERT INTO telnet_settings(session_id, host, port, terminal_type, connect_timeout_s) VALUES ('" + telnet + "', 'h', 23, 'vt100', 10)");
        QCOMPARE(kindOf([&] {
                     db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('" + st::sessions::newId() + "', 'g', 'gopher', 1, 1)");
                 }),
                 ErrorKind::Constraint);
        QCOMPARE(kindOf([&] {
                     db->exec("INSERT INTO serial_settings(session_id, port_name, baud_rate, data_bits, parity, stop_bits, flow_control) VALUES ('" +
                              telnet + "', 'COM1', 9600, 9, 'none', '1', 'none')");
                 }),
                 ErrorKind::Constraint);  // 9 data bits
        // Cascades still work on the rebuilt table.
        db->exec("DELETE FROM sessions WHERE id='" + ssh + "'");
        for (const char* table : {"ssh_settings", "logon_actions", "forwarding_rules", "jump_hops"}) {
            QCOMPARE(db->queryInt(std::string("SELECT count(*) FROM ") + table).value_or(-1), std::int64_t(0));
        }
        db->exec("DELETE FROM sessions WHERE id='" + telnet + "'");
        QCOMPARE(db->queryInt("SELECT count(*) FROM telnet_settings").value_or(-1), std::int64_t(0));
    }

    // Phase 15: a database of 1.0.0 (schema 11) opens with every row as it was; the new tables are empty and the new
    // column has its default.
    void aDatabaseOf10KeepsEveryRow() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "v11.db");
        const auto all = st::sessions::sessionMigrations();
        const std::vector<st::storage::Migration> old(all.begin(), all.begin() + 11);
        const std::string folder = st::sessions::newId(), ssh = st::sessions::newId(), raw = st::sessions::newId();
        // Every row of every table of 1.0.0, read with the columns 1.0.0 had.
        std::map<std::string, std::string> columns;
        const auto rows = [&](Database& db, bool learn) {
            for (int t = 0; learn; ++t) {
                const auto table = db.queryText("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' AND name <> 'schema_version' "
                                                "ORDER BY name LIMIT 1 OFFSET " + std::to_string(t));
                if (!table) break;
                columns[*table] = db.queryText("SELECT group_concat('quote(' || name || ')', '||''|''||') FROM pragma_table_info('" + *table + "')").value_or("");
            }
            QStringList out;
            for (const auto& [table, list] : columns) {
                // Buttons are commands since schema 17.
                const std::string now = !learn && table == "macro_buttons" ? "commands" : table;
                out << QString::fromStdString(table + ": " + db.queryText("SELECT coalesce(group_concat(r, char(10)), '') FROM (SELECT " + list + " AS r FROM " + now + " ORDER BY 1)").value_or("?"));
            }
            return out;
        };
        QStringList before;
        {
            auto db = Database::open(path);
            QCOMPARE(migrate(*db, old).toVersion, 11);
            db->exec("INSERT INTO folders(id, name, sort_order, created_at, modified_at) VALUES ('" + folder + "', 'Production', 0, 1, 2)");
            db->exec("INSERT INTO sessions(id, name, protocol, folder_id, favorite, created_at, modified_at, last_used_at) VALUES ('" + ssh +
                     "', 'web', 'ssh', '" + folder + "', 1, 3, 4, 42)");
            db->exec("INSERT INTO ssh_settings(session_id, host, port, username, auth_method, host_key_policy, terminal_type, connect_timeout_s, "
                     "keepalive_enabled, keepalive_interval_s, keepalive_count_max, startup_command) VALUES ('" + ssh +
                     "', 'web.example', 2222, 'deploy', 'automatic', 'ask', 'xterm', 15, 1, 30, 3, 'top')");
            db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('" + raw + "', 'printer', 'raw', 5, 6)");
            before = rows(*db, true);
            QVERIFY(before.size() > 10);
            QVERIFY(before.join(QLatin1Char('\n')).contains(QStringLiteral("web.example")));
        }
        auto db = Database::open(path);
        const auto r = migrate(*db, all);
        QCOMPARE(r.fromVersion, 11);
        QCOMPARE(r.toVersion, latestVersion());
        QCOMPARE(rows(*db, false), before);
        QCOMPARE(db->queryInt("SELECT count(*) FROM sessions WHERE tab_color = ''").value_or(-1), std::int64_t(2));
        for (const char* table : {"workspace_snapshots", "auto_start", "recent_targets"}) {
            QCOMPARE(db->queryInt(std::string("SELECT count(*) FROM ") + table).value_or(-1), std::int64_t(0));
        }
        QCOMPARE(db->queryText("SELECT uuid FROM database_identity").value_or("").size(), size_t(36));
        QVERIFY(!db->queryText("PRAGMA foreign_key_check").has_value());
        // An auto-start entry names exactly one thing, and goes with it.
        QCOMPARE(kindOf([&] { db->exec("INSERT INTO auto_start(position) VALUES (0)"); }), ErrorKind::Constraint);
        QCOMPARE(kindOf([&] { db->exec("INSERT INTO auto_start(position, session_id, folder_id) VALUES (0, '" + ssh + "', '" + folder + "')"); }),
                 ErrorKind::Constraint);
        db->exec("INSERT INTO auto_start(position, session_id) VALUES (0, '" + ssh + "')");
        db->exec("INSERT INTO auto_start(position, session_id) VALUES (1, '" + raw + "')");
        db->exec("DELETE FROM sessions WHERE id='" + ssh + "'");
        QCOMPARE(db->queryInt("SELECT count(*) FROM auto_start").value_or(-1), std::int64_t(1));
    }

    // Phase 16: a database of 1.1.0 (schema 15) opens with every row as it was. What 1.2 adds has the value that changes nothing.
    void aDatabaseOf110KeepsEveryRow() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "v15.db");
        const auto all = st::sessions::sessionMigrations();
        const std::vector<st::storage::Migration> old(all.begin(), all.begin() + 15);
        const std::string ssh = st::sessions::newId(), shell = st::sessions::newId(), set = st::sessions::newId();
        std::map<std::string, std::string> columns;
        const auto rows = [&](Database& db, bool learn) {
            QStringList out;
            for (const char* table : {"sessions", "ssh_settings", "folders", "terminal_profiles", "credential_sets", "session_defaults", "database_identity",
                                      "application_settings", "logon_actions", "macros", "macro_steps", "macro_buttons"}) {
                const std::string now = !learn && std::string(table) == "macro_buttons" ? "commands" : table;  // since schema 17
                if (learn) {
                    columns[table] = db.queryText(std::string("SELECT group_concat('quote(' || name || ')', '||''|''||') FROM pragma_table_info('") + table + "')").value_or("");
                }
                out << QString::fromStdString(std::string(table) + ": " + db.queryText("SELECT coalesce(group_concat(r, char(10)), '') FROM (SELECT " + columns[table] +
                                                                                     " AS r FROM " + now + " ORDER BY 1)").value_or("?"));
            }
            return out;
        };
        QStringList before;
        {
            auto db = Database::open(path);
            QCOMPARE(migrate(*db, old).toVersion, 15);
            db->exec("INSERT INTO macro_buttons(id, label, action, send_text, append_enter, sort_order, created_at, modified_at) VALUES ('" + st::sessions::newId() + "', 'uptime', 'text', 'uptime', 1, 3, 8, 9)");
            db->exec("INSERT INTO credential_sets(id, name, username, kind, always_ask, created_at, modified_at) VALUES ('" + set + "', 'ops', 'ops', 'password', 1, 1, 1)");
            db->exec("INSERT INTO sessions(id, name, protocol, tab_color, credential_set_id, created_at, modified_at) VALUES ('" + ssh + "', 'web', 'ssh', 'red', '" + set + "', 3, 4)");
            db->exec("INSERT INTO ssh_settings(session_id, host, port, username, auth_method, host_key_policy, terminal_type, connect_timeout_s, "
                     "keepalive_enabled, keepalive_interval_s, keepalive_count_max) VALUES ('" + ssh + "', 'web.example', 22, 'ops', 'automatic', 'ask', 'xterm', 15, 1, 30, 3)");
            db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('" + shell + "', 'shell', 'local', 5, 6)");
            db->exec("INSERT INTO session_defaults(id, json, modified_at) VALUES (1, '{\"format\":\"securet-session-template\"}', 7)");
            before = rows(*db, true);
            QVERIFY(before.join(QLatin1Char('\n')).contains(QStringLiteral("web.example")));
        }
        auto db = Database::open(path);
        const auto r = migrate(*db, all);
        QCOMPARE(r.fromVersion, 15);
        QCOMPARE(r.toVersion, latestVersion());
        QCOMPARE(rows(*db, false), before);
        QVERIFY(!db->queryText("PRAGMA foreign_key_check").has_value());
        // Schema 17: the button is a command in the one folder there is, for the active pane.
        QCOMPARE(db->queryInt("SELECT count(*) FROM commands c JOIN command_folders f ON f.id = c.folder_id WHERE f.name = 'Button Bar' AND c.target = 'active'").value_or(-1), std::int64_t(1));
        QCOMPARE(db->queryInt("SELECT count(*) FROM sqlite_master WHERE name = 'macro_buttons'").value_or(-1), std::int64_t(0));
        // Schema 16: no delay, and nothing to wait for.
        QCOMPARE(db->queryInt("SELECT count(*) FROM sessions WHERE send_char_delay_ms = 0 AND send_line_delay_ms = 0 AND send_prompt = '' AND "
                              "send_prompt_regex = 0 AND send_prompt_timeout_ms = 10000").value_or(-1), std::int64_t(2));
        QCOMPARE(kindOf([&] { db->exec("UPDATE sessions SET send_char_delay_ms = 1001"); }), ErrorKind::Constraint);
        QCOMPARE(kindOf([&] { db->exec("UPDATE sessions SET send_prompt_timeout_ms = 1"); }), ErrorKind::Constraint);
    }

    void realSchemaBuildsAndHasItsIndexesAndDefaults() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        const auto r = migrate(*db, st::sessions::sessionMigrations());
        QCOMPARE(r.toVersion, latestVersion());
        for (const char* table : {"workspace_state", "folders", "sessions", "ssh_settings", "local_settings", "session_environment", "terminal_profiles",
                                  "credentials", "application_settings", "schema_version"}) {
            QCOMPARE(db->queryInt(std::string("SELECT count(*) FROM sqlite_master WHERE type='table' AND name='") + table + "'").value_or(0),
                     std::int64_t(1));
        }
        for (const char* index : {"idx_folders_parent", "idx_sessions_folder", "idx_sessions_modified", "idx_sessions_last_used",
                                  "idx_sessions_favorite", "uq_sessions_folder_name", "uq_folders_parent_name"}) {
            QCOMPARE(db->queryInt(std::string("SELECT count(*) FROM sqlite_master WHERE type='index' AND name='") + index + "'").value_or(0),
                     std::int64_t(1));
        }
        QCOMPARE(text(*db, "SELECT name FROM terminal_profiles"), QString("Default"));
        QCOMPARE(text(*db, "SELECT id FROM terminal_profiles"), QString(st::sessions::kDefaultProfileId));
        QCOMPARE(text(*db, "SELECT value FROM application_settings WHERE key='default_profile_id'"), QString(st::sessions::kDefaultProfileId));
        QVERIFY(!db->queryText("PRAGMA foreign_key_check").has_value());
    }

    void realSchemaEnforcesItsRules() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        (void)migrate(*db, st::sessions::sessionMigrations());
        const std::string a = st::sessions::newId(), b = st::sessions::newId(), c = st::sessions::newId();
        auto folder = [&](const std::string& id, const char* name, const std::string& parent) {
            db->exec("INSERT INTO folders(id, name, parent_id, created_at, modified_at) VALUES ('" + id + "', '" + name + "', " +
                     (parent.empty() ? "NULL" : "'" + parent + "'") + ", 0, 0)");
        };
        folder(a, "A", "");
        folder(b, "B", a);
        folder(c, "C", b);

        // names: unique per parent, case-insensitive, and the root counts as one parent
        QCOMPARE(kindOf([&] { folder(st::sessions::newId(), "a", ""); }), ErrorKind::Constraint);
        folder(st::sessions::newId(), "A", b);  // same name under another parent is fine
        // cycles: the trigger is the database-level backstop for the domain-level check
        QCOMPARE(kindOf([&] { db->exec("UPDATE folders SET parent_id = '" + c + "' WHERE id = '" + a + "'"); }), ErrorKind::Constraint);
        QCOMPARE(kindOf([&] { db->exec("UPDATE folders SET parent_id = id WHERE id = '" + a + "'"); }), ErrorKind::Constraint);
        // foreign keys
        QCOMPARE(kindOf([&] { folder(st::sessions::newId(), "Orphan", st::sessions::newId()); }), ErrorKind::Constraint);
        QCOMPARE(kindOf([&] { db->exec("DELETE FROM folders WHERE id = '" + a + "'"); }), ErrorKind::Constraint);  // has children: RESTRICT
        // UUID uniqueness / shape
        QCOMPARE(kindOf([&] { folder(a, "Dup", ""); }), ErrorKind::Constraint);
        QCOMPARE(kindOf([&] { folder("short", "Bad", ""); }), ErrorKind::Constraint);

        // sessions: unique names per folder, CHECKs, cascade to protocol rows, SET NULL on profile delete
        const std::string s1 = st::sessions::newId();
        db->exec("INSERT INTO sessions(id, name, folder_id, protocol, created_at, modified_at) VALUES ('" + s1 + "', 'srv', '" + a + "', 'ssh', 0, 0)");
        db->exec("INSERT INTO ssh_settings(session_id, host, port, username, auth_method, host_key_policy, terminal_type, connect_timeout_s, "
                 "keepalive_enabled, keepalive_interval_s, keepalive_count_max) VALUES ('" + s1 + "', 'h', 22, 'u', 'password', 'ask', 'xterm', 15, 1, 30, 3)");
        QCOMPARE(kindOf([&] {
                     db->exec("INSERT INTO sessions(id, name, folder_id, protocol, created_at, modified_at) VALUES ('" + st::sessions::newId() +
                              "', 'SRV', '" + a + "', 'local', 0, 0)");
                 }),
                 ErrorKind::Constraint);
        QCOMPARE(kindOf([&] { db->exec("UPDATE ssh_settings SET port = 70000 WHERE session_id = '" + s1 + "'"); }), ErrorKind::Constraint);
        QCOMPARE(kindOf([&] { db->exec("UPDATE ssh_settings SET auth_method = 'telepathy' WHERE session_id = '" + s1 + "'"); }), ErrorKind::Constraint);
        QCOMPARE(kindOf([&] { db->exec("DELETE FROM folders WHERE id = '" + a + "'"); }), ErrorKind::Constraint);
        db->exec("DELETE FROM sessions WHERE id = '" + s1 + "'");
        QCOMPARE(db->queryInt("SELECT count(*) FROM ssh_settings").value_or(1), std::int64_t(0));  // cascaded
    }
};

QTEST_APPLESS_MAIN(TestMigrations)
#include "test_migrations.moc"

#include "storage/Migrations.h"

#include <algorithm>
#include <chrono>
#include <ctime>

namespace st::storage {

namespace {

std::string stamp() {
    const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%Y%m%d%H%M%S", &tm);
    return buffer;
}

bool tableExists(Database& db, const char* name) {
    Statement s = db.prepare("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?1");
    s.bind(1, name);
    return s.step();
}

void validateList(const std::vector<Migration>& migrations) {
    for (std::size_t i = 0; i < migrations.size(); ++i) {
        if (migrations[i].version != static_cast<int>(i) + 1 || !migrations[i].apply) {
            throw StorageError(ErrorKind::Misuse, "the migration list must be consecutive from version 1 and every step needs an apply function");
        }
    }
}

void pruneBackups(const std::filesystem::path& db, int keep) {
    std::error_code ec;
    const std::string prefix = db.filename().string() + ".bak-v";
    std::vector<std::filesystem::path> backups;
    for (const auto& entry : std::filesystem::directory_iterator(db.parent_path(), ec)) {
        if (entry.path().filename().string().rfind(prefix, 0) == 0) {
            backups.push_back(entry.path());
        }
    }
    std::sort(backups.begin(), backups.end());  // the stamp makes lexical order chronological per version
    while (static_cast<int>(backups.size()) > keep) {
        std::filesystem::remove(backups.front(), ec);
        backups.erase(backups.begin());
    }
}

}  // namespace

int currentSchemaVersion(Database& db) {
    const auto userTables = db.queryInt("SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'").value_or(0);
    if (userTables == 0) {
        return 0;
    }
    if (!tableExists(db, "schema_version")) {
        throw StorageError(ErrorKind::IncompatibleSchema,
                           "the database file contains tables but no schema_version table: it was not created by this application "
                           "(it has not been modified)");
    }
    const auto appId = db.queryInt("PRAGMA application_id").value_or(0);
    if (appId != kApplicationId) {
        throw StorageError(ErrorKind::IncompatibleSchema, "the database belongs to a different application (application_id mismatch)");
    }
    Statement s = db.prepare("SELECT version FROM schema_version ORDER BY version");
    int expected = 0;
    while (s.step()) {
        if (s.columnInt(0) != ++expected) {
            throw StorageError(ErrorKind::IncompatibleSchema,
                               "the schema version history is inconsistent (gap or duplicate near version " + std::to_string(expected) +
                                   "): the database may be partially migrated or damaged");
        }
    }
    if (expected == 0) {
        throw StorageError(ErrorKind::IncompatibleSchema, "schema_version is empty but the database contains tables");
    }
    return expected;
}

MigrationResult migrate(Database& db, const std::vector<Migration>& migrations, const MigrationOptions& options) {
    validateList(migrations);
    const int latest = static_cast<int>(migrations.size());
    MigrationResult result;
    result.fromVersion = currentSchemaVersion(db);
    result.toVersion = result.fromVersion;
    if (result.fromVersion > latest) {
        throw StorageError(ErrorKind::IncompatibleSchema,
                           "the database has schema version " + std::to_string(result.fromVersion) +
                               " but this version of the application only understands up to " + std::to_string(latest) +
                               "; it was created by a newer version and has not been modified");
    }
    if (result.fromVersion == latest) {
        return result;
    }

    if (options.backupBeforeUpgrade && result.fromVersion > 0) {
        result.backup = db.path();
        result.backup += ".bak-v" + std::to_string(result.fromVersion) + "-" + stamp();
        db.backupTo(result.backup);
        pruneBackups(db.path(), options.keepBackups);
    }

    for (int v = result.fromVersion + 1; v <= latest; ++v) {
        const Migration& step = migrations[static_cast<std::size_t>(v - 1)];
        // Restores enforcement however the step ends (PRAGMA foreign_keys has no effect inside a transaction).
        struct ForeignKeysOff {
            Database& db;
            bool active;
            ForeignKeysOff(Database& d, bool on) : db(d), active(on) {
                if (active) db.exec("PRAGMA foreign_keys = OFF");
            }
            ~ForeignKeysOff() {
                if (active) {
                    try {
                        db.exec("PRAGMA foreign_keys = ON");
                    } catch (...) {
                    }
                }
            }
        } fkGuard(db, step.rebuildsReferencedTable);
        try {
            Transaction tx(db);
            if (v == 1) {
                db.exec("CREATE TABLE schema_version (version INTEGER PRIMARY KEY NOT NULL, name TEXT NOT NULL, applied_at INTEGER NOT NULL)");
                db.exec("PRAGMA application_id = " + std::to_string(kApplicationId));
            }
            step.apply(db);
            if (step.rebuildsReferencedTable) {
                Statement check = db.prepare("PRAGMA foreign_key_check");
                if (check.step()) {
                    throw StorageError(ErrorKind::Corrupt, "the rebuilt tables violate a foreign key (table " + check.columnText(0) + ")");
                }
            }
            Statement s = db.prepare("INSERT INTO schema_version(version, name, applied_at) VALUES (?1, ?2, ?3)");
            s.bind(1, v).bind(2, step.name).bind(3, static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                                       std::chrono::system_clock::now().time_since_epoch())
                                                                                       .count()));
            s.run();
            tx.commit();
        } catch (const std::exception& e) {
            throw StorageError(ErrorKind::Migration,
                               "migration to schema version " + std::to_string(v) + " (" + step.name + ") failed and was rolled back; the database remains at version " +
                                   std::to_string(v - 1) + (result.backup.empty() ? std::string() : "; a backup was written before the upgrade") + ": " + e.what());
        }
        result.applied.push_back(v);
        result.toVersion = v;
    }
    return result;
}

}  // namespace st::storage

#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "storage/Database.h"

namespace st::storage {

/// PRAGMA application_id written into every database created by this application ("STTR").
inline constexpr int kApplicationId = 0x53545452;

/// One schema step. `apply` runs inside its own transaction together with the schema_version bookkeeping,
/// so a failing step leaves the database exactly at the previous version (SQLite DDL is transactional).
struct Migration {
    int version = 0;  // consecutive, starting at 1
    std::string name;
    std::function<void(Database&)> apply;
    /// The step rebuilds a table that others reference (SQLite cannot widen a CHECK in place). It then runs with
    /// foreign-key enforcement switched off around its transaction, as SQLite's documented rebuild procedure requires
    /// (otherwise DROP TABLE would cascade into the child tables), and PRAGMA foreign_key_check must find nothing
    /// before it commits.
    bool rebuildsReferencedTable = false;
};

struct MigrationOptions {
    bool backupBeforeUpgrade = true;  // copy an existing, non-empty database before the first upgrade step
    int keepBackups = 3;
};

struct MigrationResult {
    int fromVersion = 0;
    int toVersion = 0;
    std::vector<int> applied;
    std::filesystem::path backup;  // empty when none was made
};

/// Schema version recorded in the database: 0 for a brand-new (empty) database. Throws
/// StorageError(IncompatibleSchema) for a database that is not ours or whose version history has gaps.
[[nodiscard]] int currentSchemaVersion(Database& db);

/// Brings the database to the newest version in `migrations`. Throws StorageError:
///  - IncompatibleSchema: database is newer than this build, not ours, or partially migrated
///  - Migration: a step failed (earlier steps stay applied; the failing one was rolled back)
/// The caller must treat any exception as "do not operate on this database".
MigrationResult migrate(Database& db, const std::vector<Migration>& migrations, const MigrationOptions& options = {});

}  // namespace st::storage

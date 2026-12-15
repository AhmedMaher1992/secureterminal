#include "storage/Database.h"

#include <sqlite3.h>

#include <algorithm>
#include <system_error>
#include <utility>

#include "storage/Migrations.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace st::storage {

namespace {

// SQLite releases that contain the fix for the WAL-reset database corruption bug (3.7.0 - 3.51.2):
// 3.44.6 on the 3.44 line, 3.50.7 on the 3.50 line and 3.51.3 or later. WAL is only enabled on those.
bool walIsSafe(int version) {
    return version >= 3051003 || (version >= 3050007 && version < 3051000) || (version >= 3044006 && version < 3045000);
}

std::string toUtf8(const std::filesystem::path& path) {
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool isNetworkPath(const std::filesystem::path& path) {
#ifdef _WIN32
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(path, ec);
    if (ec) {
        return false;
    }
    const std::wstring text = absolute.native();
    if (text.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        return true;
    }
    if (text.rfind(L"\\\\", 0) == 0 && text.rfind(L"\\\\?\\", 0) != 0 && text.rfind(L"\\\\.\\", 0) != 0) {
        return true;
    }
    const std::wstring root = absolute.root_path().native();
    return !root.empty() && GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
#else
    (void)path;
    return false;
#endif
}

ErrorKind kindFor(int rc) {
    switch (rc & 0xff) {
        case SQLITE_BUSY:
        case SQLITE_LOCKED: return ErrorKind::Locked;
        case SQLITE_READONLY:
        case SQLITE_PERM: return ErrorKind::ReadOnly;
        case SQLITE_CORRUPT: return ErrorKind::Corrupt;
        case SQLITE_NOTADB: return ErrorKind::NotADatabase;
        case SQLITE_CANTOPEN: return ErrorKind::Open;
        case SQLITE_CONSTRAINT: return ErrorKind::Constraint;
        case SQLITE_IOERR:
        case SQLITE_FULL: return ErrorKind::Io;
        case SQLITE_MISUSE: return ErrorKind::Misuse;
        default: return ErrorKind::Io;
    }
}

}  // namespace

const char* toString(ErrorKind kind) noexcept {
    switch (kind) {
        case ErrorKind::Open: return "Open";
        case ErrorKind::NotADatabase: return "NotADatabase";
        case ErrorKind::Corrupt: return "Corrupt";
        case ErrorKind::Locked: return "Locked";
        case ErrorKind::ReadOnly: return "ReadOnly";
        case ErrorKind::Constraint: return "Constraint";
        case ErrorKind::Io: return "Io";
        case ErrorKind::Migration: return "Migration";
        case ErrorKind::IncompatibleSchema: return "IncompatibleSchema";
        case ErrorKind::Misuse: return "Misuse";
    }
    return "?";
}

// ---------------------------------------------------------------- Statement

Statement::~Statement() {
    if (m_stmt != nullptr) {
        sqlite3_finalize(m_stmt);
    }
}

Statement::Statement(Statement&& other) noexcept : m_db(other.m_db), m_stmt(std::exchange(other.m_stmt, nullptr)) {}

Statement& Statement::operator=(Statement&& other) noexcept {
    if (this != &other) {
        if (m_stmt != nullptr) {
            sqlite3_finalize(m_stmt);
        }
        m_db = other.m_db;
        m_stmt = std::exchange(other.m_stmt, nullptr);
    }
    return *this;
}

#define ST_CHECK_BIND(call)                                       \
    do {                                                          \
        m_db->assertOwnerThread();                                \
        const int rc = (call);                                    \
        if (rc != SQLITE_OK) {                                    \
            m_db->throwError("cannot bind a parameter", rc);      \
        }                                                         \
    } while (false)

Statement& Statement::bind(int index, std::int64_t value) {
    ST_CHECK_BIND(sqlite3_bind_int64(m_stmt, index, value));
    return *this;
}

Statement& Statement::bind(int index, double value) {
    ST_CHECK_BIND(sqlite3_bind_double(m_stmt, index, value));
    return *this;
}

Statement& Statement::bind(int index, std::string_view value) {
    ST_CHECK_BIND(sqlite3_bind_text64(m_stmt, index, value.data(), static_cast<sqlite3_uint64>(value.size()), SQLITE_TRANSIENT, SQLITE_UTF8));
    return *this;
}

Statement& Statement::bind(int index, std::nullopt_t) {
    ST_CHECK_BIND(sqlite3_bind_null(m_stmt, index));
    return *this;
}

bool Statement::step() {
    m_db->assertOwnerThread();
    const int rc = sqlite3_step(m_stmt);
    if (rc == SQLITE_ROW) {
        return true;
    }
    if (rc == SQLITE_DONE) {
        return false;
    }
    sqlite3_reset(m_stmt);
    m_db->throwError("statement failed", rc);
}

void Statement::run() {
    while (step()) {
    }
}

void Statement::reset() {
    sqlite3_reset(m_stmt);
    sqlite3_clear_bindings(m_stmt);
}

std::int64_t Statement::columnInt64(int column) const { return sqlite3_column_int64(m_stmt, column); }
double Statement::columnDouble(int column) const { return sqlite3_column_double(m_stmt, column); }
bool Statement::columnIsNull(int column) const { return sqlite3_column_type(m_stmt, column) == SQLITE_NULL; }

std::string Statement::columnText(int column) const {
    const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(m_stmt, column));
    const int bytes = sqlite3_column_bytes(m_stmt, column);
    return text != nullptr ? std::string(text, static_cast<std::size_t>(bytes)) : std::string();
}

std::optional<std::string> Statement::columnOptionalText(int column) const {
    return columnIsNull(column) ? std::nullopt : std::optional<std::string>(columnText(column));
}

std::optional<std::int64_t> Statement::columnOptionalInt64(int column) const {
    return columnIsNull(column) ? std::nullopt : std::optional<std::int64_t>(columnInt64(column));
}

// ----------------------------------------------------------------- Database

std::string Database::sqliteVersion() { return sqlite3_libversion(); }

void Database::assertOwnerThread() const {
    if (m_owner != std::this_thread::get_id()) {
        throw StorageError(ErrorKind::Misuse, "a database connection was used from a thread other than the one that opened it");
    }
}

void Database::throwError(const char* what, int rc) const {
    const int code = m_db != nullptr ? sqlite3_extended_errcode(m_db) : rc;
    std::string detail = m_db != nullptr ? sqlite3_errmsg(m_db) : sqlite3_errstr(rc);
    throw StorageError(kindFor(rc), std::string(what) + ": " + detail, code != 0 ? code : rc);
}

std::unique_ptr<Database> Database::open(const std::filesystem::path& path, const OpenOptions& options) {
    std::error_code ec;
    if (options.createIfMissing && !options.readOnly && path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::unique_ptr<Database> db(new Database());
    db->m_path = path;
    db->m_owner = std::this_thread::get_id();
    int flags = SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_EXRESCODE;
    flags |= options.readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE;
    if (options.createIfMissing && !options.readOnly) {
        flags |= SQLITE_OPEN_CREATE;
    }
    const std::string utf8 = toUtf8(path);
    const int rc = sqlite3_open_v2(utf8.c_str(), &db->m_db, flags, nullptr);
    if (rc != SQLITE_OK) {
        const std::string detail = db->m_db != nullptr ? sqlite3_errmsg(db->m_db) : sqlite3_errstr(rc);
        if (db->m_db != nullptr) {
            sqlite3_close_v2(db->m_db);
            db->m_db = nullptr;
        }
        throw StorageError(kindFor(rc) == ErrorKind::Io ? ErrorKind::Open : kindFor(rc), "cannot open the database file: " + detail, rc);
    }
    try {
        db->configure(options);
    } catch (...) {
        sqlite3_close_v2(db->m_db);
        db->m_db = nullptr;
        throw;
    }
    return db;
}

void Database::configure(const OpenOptions& options) {
    sqlite3_extended_result_codes(m_db, 1);
    sqlite3_busy_timeout(m_db, options.busyTimeoutMs);
    if (options.sqlTrace) {
        m_trace = std::make_unique<std::function<void(const std::string&)>>(options.sqlTrace);
        sqlite3_trace_v2(
            m_db, SQLITE_TRACE_STMT,
            [](unsigned, void* context, void* statement, void*) -> int {
                char* expanded = sqlite3_expanded_sql(static_cast<sqlite3_stmt*>(statement));
                if (expanded != nullptr) {
                    (*static_cast<std::function<void(const std::string&)>*>(context))(expanded);
                    sqlite3_free(expanded);
                }
                return 0;
            },
            m_trace.get());
    }

    // The first read of the file: this is where a non-database or a damaged file is detected.
    (void)queryInt("SELECT count(*) FROM sqlite_master");

    exec("PRAGMA trusted_schema = OFF");
    exec("PRAGMA foreign_keys = ON");
    if (queryInt("PRAGMA foreign_keys").value_or(0) != 1) {
        throw StorageError(ErrorKind::Misuse, "foreign key enforcement could not be enabled");
    }
    exec("PRAGMA temp_store = MEMORY");
    exec("PRAGMA cache_size = -4096");

    if (!options.readOnly) {
        // WAL changes the file header, so it is only enabled on a new (empty) database or one that carries our
        // application id; a foreign database keeps whatever journal mode its owner chose.
        const auto userTables = queryInt("SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'").value_or(0);
        const bool ours = userTables == 0 || queryInt("PRAGMA application_id").value_or(0) == kApplicationId;
        const bool wal = ours && options.preferWal && walIsSafe(sqlite3_libversion_number()) && !isNetworkPath(m_path);
        // WAL is not used on network filesystems (its shared-memory index needs a local filesystem) or on an
        // SQLite build older than the WAL-reset fix. DELETE is the conservative rollback-journal fallback.
        if (ours) {
            m_journalMode = queryText(wal ? "PRAGMA journal_mode = WAL" : "PRAGMA journal_mode = DELETE").value_or("");
        } else {
            m_journalMode = queryText("PRAGMA journal_mode").value_or("");
        }
        m_synchronousFull = options.synchronousFull;
        exec(m_synchronousFull ? "PRAGMA synchronous = FULL" : "PRAGMA synchronous = NORMAL");
    } else {
        m_journalMode = queryText("PRAGMA journal_mode").value_or("");
    }

    if (options.quickCheck) {
        const auto result = queryText("PRAGMA quick_check(1)").value_or("");
        if (result != "ok") {
            throw StorageError(ErrorKind::Corrupt, "the database failed its integrity check (" + result + "); it was not modified");
        }
    }
}

Database::~Database() {
    if (m_db == nullptr) {
        return;
    }
    if (m_journalMode == "wal") {
        try {
            sqlite3_wal_checkpoint_v2(m_db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
        } catch (...) {
        }
    }
    sqlite3_close_v2(m_db);
}

Statement Database::prepare(std::string_view sql) {
    assertOwnerThread();
    sqlite3_stmt* stmt = nullptr;
    const int rc = sqlite3_prepare_v3(m_db, sql.data(), static_cast<int>(sql.size()), 0, &stmt, nullptr);
    if (rc != SQLITE_OK) {
        throwError("cannot prepare a statement", rc);
    }
    return Statement(this, stmt);
}

void Database::exec(std::string_view sql) {
    assertOwnerThread();
    const std::string text(sql);
    char* error = nullptr;
    const int rc = sqlite3_exec(m_db, text.c_str(), nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        const std::string detail = error != nullptr ? error : sqlite3_errstr(rc);
        sqlite3_free(error);
        throw StorageError(kindFor(rc), "statement failed: " + detail, sqlite3_extended_errcode(m_db));
    }
}

std::optional<std::int64_t> Database::queryInt(std::string_view sql) {
    Statement s = prepare(sql);
    return s.step() ? s.columnOptionalInt64(0) : std::nullopt;
}

std::optional<std::string> Database::queryText(std::string_view sql) {
    Statement s = prepare(sql);
    return s.step() ? s.columnOptionalText(0) : std::nullopt;
}

std::int64_t Database::lastInsertRowId() const { return sqlite3_last_insert_rowid(m_db); }
int Database::changes() const { return sqlite3_changes(m_db); }

void Database::backupTo(const std::filesystem::path& destination) {
    assertOwnerThread();
    sqlite3* target = nullptr;
    const std::string utf8 = toUtf8(destination);
    int rc = sqlite3_open_v2(utf8.c_str(), &target, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr);
    if (rc != SQLITE_OK) {
        sqlite3_close_v2(target);
        throw StorageError(ErrorKind::Open, "cannot create the backup file", rc);
    }
    sqlite3_backup* backup = sqlite3_backup_init(target, "main", m_db, "main");
    if (backup == nullptr) {
        const int code = sqlite3_errcode(target);
        sqlite3_close_v2(target);
        throw StorageError(ErrorKind::Io, "cannot start the backup", code);
    }
    rc = sqlite3_backup_step(backup, -1);
    sqlite3_backup_finish(backup);
    sqlite3_close_v2(target);
    if (rc != SQLITE_DONE) {
        throw StorageError(kindFor(rc), "the backup did not complete", rc);
    }
}

void Database::checkpoint(bool truncate) {
    assertOwnerThread();
    if (m_journalMode != "wal") {
        return;
    }
    const int rc = sqlite3_wal_checkpoint_v2(m_db, nullptr, truncate ? SQLITE_CHECKPOINT_TRUNCATE : SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr);
    if (rc != SQLITE_OK) {
        throwError("checkpoint failed", rc);
    }
}

void Database::startLog() {
    if (m_journalMode != "wal") return;
    Transaction tx(*this);
    exec("PRAGMA user_version = " + std::to_string(queryInt("PRAGMA user_version").value_or(0)));
    tx.commit();
}

// -------------------------------------------------------------- Transaction

namespace {
// Pages in the write-ahead log before a commit folds them back into the database, which waits for the disk twice. SQLite's
// own value for durable commits; a relaxed one leaves the work to them or to closing, up to 32 MB.
constexpr int kCheckpointPages = 1000;
constexpr int kRelaxedCheckpointPages = 8000;
}  // namespace

Transaction::Transaction(Database& db, Durability durability) : m_db(db) {
    m_db.assertOwnerThread();
    if (m_db.m_txDepth == 0) {
        // SQLite takes this setting only outside a transaction.
        if (durability == Durability::Relaxed && m_db.m_synchronousFull && m_db.m_journalMode == "wal") {
            m_db.exec("PRAGMA synchronous = NORMAL");
            sqlite3_wal_autocheckpoint(m_db.m_db, kRelaxedCheckpointPages);
            m_relaxed = true;
        }
        try {
            m_db.exec("BEGIN IMMEDIATE");
        } catch (...) {
            restoreDurability();
            throw;
        }
    } else {
        m_savepoint = ++m_db.m_savepointCounter;
        m_db.exec("SAVEPOINT sp" + std::to_string(m_savepoint));
    }
    ++m_db.m_txDepth;
}

void Transaction::restoreDurability() noexcept {
    if (!m_relaxed) return;
    m_relaxed = false;
    sqlite3_wal_autocheckpoint(m_db.m_db, kCheckpointPages);
    (void)sqlite3_exec(m_db.m_db, "PRAGMA synchronous = FULL", nullptr, nullptr, nullptr);
}

void Transaction::commit() {
    if (m_done) {
        throw StorageError(ErrorKind::Misuse, "transaction already finished");
    }
    if (m_savepoint == 0) {
        m_db.exec("COMMIT");
    } else {
        m_db.exec("RELEASE sp" + std::to_string(m_savepoint));
    }
    m_done = true;
    --m_db.m_txDepth;
    restoreDurability();
}

Transaction::~Transaction() {
    if (m_done) {
        return;
    }
    try {
        if (m_savepoint == 0) {
            m_db.exec("ROLLBACK");
        } else {
            m_db.exec("ROLLBACK TO sp" + std::to_string(m_savepoint));
            m_db.exec("RELEASE sp" + std::to_string(m_savepoint));
        }
    } catch (...) {
        // Nothing sensible can be done in a destructor; SQLite rolls back an open transaction on close.
    }
    --m_db.m_txDepth;
    restoreDurability();
}

}  // namespace st::storage

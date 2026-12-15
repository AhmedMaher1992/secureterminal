#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

struct sqlite3;
struct sqlite3_stmt;

namespace st::storage {

enum class ErrorKind {
    Open,                // file cannot be opened/created (path, permissions)
    NotADatabase,        // the file is not an SQLite database
    Corrupt,             // malformed database image / failed integrity check
    Locked,              // another connection holds a lock past the busy timeout
    ReadOnly,            // the database or its directory cannot be written
    Constraint,          // UNIQUE / FOREIGN KEY / CHECK / NOT NULL violation
    Io,                  // disk I/O error, disk full
    Migration,           // a schema migration failed (database left at the previous version)
    IncompatibleSchema,  // newer than this application, partially migrated, or not one of ours
    Misuse               // programming error (wrong thread, statement used after close, ...)
};

[[nodiscard]] const char* toString(ErrorKind kind) noexcept;

/// Thrown by the storage layer. `sqliteCode` is the extended SQLite result code (0 when not applicable).
/// Messages never contain bound parameter values.
class StorageError : public std::runtime_error {
public:
    StorageError(ErrorKind kind, std::string message, int sqliteCode = 0)
        : std::runtime_error(std::move(message)), m_kind(kind), m_code(sqliteCode) {}
    [[nodiscard]] ErrorKind kind() const noexcept { return m_kind; }
    [[nodiscard]] int sqliteCode() const noexcept { return m_code; }

private:
    ErrorKind m_kind;
    int m_code;
};

struct OpenOptions {
    bool createIfMissing = true;
    bool readOnly = false;
    int busyTimeoutMs = 5000;
    bool preferWal = true;        // falls back to DELETE journaling on network paths / old SQLite
    bool quickCheck = true;       // PRAGMA quick_check after opening
    bool synchronousFull = true;  // FULL (durable commits); NORMAL trades durability for speed
    // Diagnostics/tests: receives every executed statement with its bound values expanded. Never enable in production logs.
    std::function<void(const std::string& expandedSql)> sqlTrace;
};

class Database;

/// A prepared statement. Parameters are bound by 1-based index; values are never spliced into SQL.
class Statement {
public:
    Statement() = default;
    ~Statement();
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    Statement(Statement&& other) noexcept;
    Statement& operator=(Statement&& other) noexcept;

    Statement& bind(int index, std::int64_t value);
    Statement& bind(int index, int value) { return bind(index, static_cast<std::int64_t>(value)); }
    Statement& bind(int index, bool value) { return bind(index, static_cast<std::int64_t>(value ? 1 : 0)); }
    Statement& bind(int index, double value);
    Statement& bind(int index, std::string_view value);
    Statement& bind(int index, const std::string& value) { return bind(index, std::string_view(value)); }
    Statement& bind(int index, const char* value) { return bind(index, std::string_view(value)); }
    Statement& bind(int index, std::nullopt_t);
    template <class T>
    Statement& bind(int index, const std::optional<T>& value) {
        return value ? bind(index, *value) : bind(index, std::nullopt);
    }

    // Executes up to the next row. Returns true when a row is available, false when done.
    bool step();
    // Executes a statement that returns no rows.
    void run();
    void reset();

    [[nodiscard]] std::int64_t columnInt64(int column) const;
    [[nodiscard]] int columnInt(int column) const { return static_cast<int>(columnInt64(column)); }
    [[nodiscard]] bool columnBool(int column) const { return columnInt64(column) != 0; }
    [[nodiscard]] double columnDouble(int column) const;
    [[nodiscard]] std::string columnText(int column) const;
    [[nodiscard]] bool columnIsNull(int column) const;
    [[nodiscard]] std::optional<std::string> columnOptionalText(int column) const;
    [[nodiscard]] std::optional<std::int64_t> columnOptionalInt64(int column) const;

private:
    friend class Database;
    Statement(Database* db, sqlite3_stmt* stmt) noexcept : m_db(db), m_stmt(stmt) {}
    Database* m_db = nullptr;
    sqlite3_stmt* m_stmt = nullptr;
};

/// One SQLite connection, confined to the thread that opened it (a use from another thread throws
/// ErrorKind::Misuse instead of corrupting state). Separate threads open separate connections; with
/// WAL they read concurrently with one writer. See docs/storage/architecture.md.
class Database {
public:
    // Opens (creating if allowed), validates and configures the connection. Never deletes or
    // overwrites an existing file that is not a database; throws StorageError instead.
    [[nodiscard]] static std::unique_ptr<Database> open(const std::filesystem::path& path, const OpenOptions& options = {});
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    [[nodiscard]] Statement prepare(std::string_view sql);
    void exec(std::string_view sql);  // statements without parameters or results
    [[nodiscard]] std::optional<std::int64_t> queryInt(std::string_view sql);
    [[nodiscard]] std::optional<std::string> queryText(std::string_view sql);

    [[nodiscard]] std::int64_t lastInsertRowId() const;
    [[nodiscard]] int changes() const;
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_path; }
    [[nodiscard]] const std::string& journalMode() const noexcept { return m_journalMode; }
    [[nodiscard]] bool inTransaction() const noexcept { return m_txDepth > 0; }
    [[nodiscard]] static std::string sqliteVersion();

    // Consistent online copy (sqlite3_backup) to `destination`.
    void backupTo(const std::filesystem::path& destination);
    // Writes the WAL back into the main database file (no-op outside WAL).
    void checkpoint(bool truncate);
    /// Begins the write-ahead log with a write that changes nothing. The first write to a new log waits for the disk whatever
    /// its durability is; after this, at the start of the program, no relaxed commit does.
    void startLog();

    [[nodiscard]] sqlite3* handle() noexcept { return m_db; }
    void assertOwnerThread() const;
    [[noreturn]] void throwError(const char* what, int rc) const;

private:
    friend class Transaction;
    friend class Statement;
    Database() = default;
    void configure(const OpenOptions& options);

    sqlite3* m_db = nullptr;
    std::filesystem::path m_path;
    std::string m_journalMode;
    std::thread::id m_owner;
    std::unique_ptr<std::function<void(const std::string&)>> m_trace;
    int m_txDepth = 0;
    int m_savepointCounter = 0;
    bool m_synchronousFull = true;
};

/// RAII transaction. The outermost one is BEGIN IMMEDIATE (takes the write lock up front so busy
/// handling cannot deadlock a read-to-write upgrade); nested ones are SAVEPOINTs. Destruction without
/// commit() rolls back.
enum class Durability {
    Durable,  ///< commit() returns when the data is physically stored: what a person saves
    /// commit() does not wait for the disk, which can take a second on a slow one: what the program notes on its own. After
    /// a power failure the last of these can be missing; the database stays consistent, and the end of the program, a crash
    /// of it or the next durable commit loses nothing. Inside another transaction the outer one decides. Without WAL a
    /// commit always waits.
    Relaxed
};

class Transaction {
public:
    explicit Transaction(Database& db, Durability durability = Durability::Durable);
    ~Transaction();
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit();

private:
    void restoreDurability() noexcept;
    Database& m_db;
    int m_savepoint = 0;  // 0: outermost
    bool m_done = false;
    bool m_relaxed = false;
};

}  // namespace st::storage

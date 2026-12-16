#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "sessions/Model.h"
#include "storage/Database.h"

namespace st::sessions {

// Repositories translate between domain objects and SQL. They contain all SQL of the application (all of it
// parameterized), know nothing about the UI, credentials or business rules, and throw storage::StorageError.
// They never open transactions themselves: SessionManager composes them inside one transaction per operation.

class SessionRepository {
public:
    explicit SessionRepository(storage::Database& db) : m_db(db) {}

    /// Sessions and credential sets that refer to the secret.
    // Batched: four statements in total regardless of the number of sessions (no per-row queries).
    [[nodiscard]] std::vector<SavedSession> loadAll();
    [[nodiscard]] std::optional<SavedSession> get(const Id& id);
    void insert(const SavedSession& session);
    void update(const SavedSession& session);  // replaces all columns and protocol rows
    bool remove(const Id& id);
    void touchLastUsed(const Id& id, Timestamp when);
    void setCredentialRef(const Id& id, const std::optional<std::string>& ref);
    [[nodiscard]] std::int64_t nextSortOrder(const std::optional<Id>& folder);
    [[nodiscard]] bool nameExists(const std::optional<Id>& folder, const std::string& name, const std::optional<Id>& excluding);
    [[nodiscard]] std::vector<Id> idsInFolder(const Id& folder);
    [[nodiscard]] std::int64_t countReferencing(const std::string& credentialRef);
    [[nodiscard]] std::int64_t count();

private:
    [[nodiscard]] std::vector<SavedSession> query(const std::optional<Id>& only);
    void insertProtocolRows(const SavedSession& session);
    void insertForwarding(const SavedSession& session);
    void insertLogonActions(const SavedSession& session);
    void loadForwarding(std::vector<SavedSession>& sessions, const std::map<Id, std::size_t>& index, const std::optional<Id>& only);
    storage::Database& m_db;
};

class FolderRepository {
public:
    explicit FolderRepository(storage::Database& db) : m_db(db) {}
    [[nodiscard]] std::vector<Folder> loadAll();
    [[nodiscard]] std::optional<Folder> get(const Id& id);
    void insert(const Folder& folder);
    void update(const Folder& folder);  // name, parent, order, modified_at
    bool remove(const Id& id);
    [[nodiscard]] std::int64_t nextSortOrder(const std::optional<Id>& parent);
    [[nodiscard]] bool nameExists(const std::optional<Id>& parent, const std::string& name, const std::optional<Id>& excluding);
    [[nodiscard]] std::vector<Id> childIds(const Id& id);
    // The folder and all its descendants with their depth (0 for the folder itself), deepest first.
    [[nodiscard]] std::vector<std::pair<Id, int>> subtreeDeepestFirst(const Id& id);

private:
    storage::Database& m_db;
};

class ProfileRepository {
public:
    explicit ProfileRepository(storage::Database& db) : m_db(db) {}
    [[nodiscard]] std::vector<TerminalProfile> loadAll();
    [[nodiscard]] std::optional<TerminalProfile> get(const Id& id);
    void insert(const TerminalProfile& profile);
    void update(const TerminalProfile& profile);
    bool remove(const Id& id);
    [[nodiscard]] bool nameExists(const std::string& name, const std::optional<Id>& excluding);

private:
    storage::Database& m_db;
};

class SettingsRepository {
public:
    explicit SettingsRepository(storage::Database& db) : m_db(db) {}
    [[nodiscard]] std::optional<std::string> get(const std::string& key);
    void set(const std::string& key, const std::string& value, Timestamp when);
    bool remove(const std::string& key);

private:
    storage::Database& m_db;
};

/// The single stored workspace layout (opaque text; the workspace layer owns its format).
class WorkspaceStateRepository {
public:
    explicit WorkspaceStateRepository(storage::Database& db) : m_db(db) {}
    [[nodiscard]] std::optional<std::string> load();
    void save(const std::string& json, Timestamp when);
    void clear();

private:
    storage::Database& m_db;
};

/// Named snapshots, the auto-start list and recent Quick Connect targets (Phase 15, schema v13).
class StartupRepository {
public:
    explicit StartupRepository(storage::Database& db) : m_db(db) {}
    [[nodiscard]] std::vector<StoredSnapshot> snapshots();  // by name
    [[nodiscard]] std::optional<StoredSnapshot> snapshot(const Id& id);
    void insertSnapshot(const StoredSnapshot& s);
    void updateSnapshot(const StoredSnapshot& s);
    bool removeSnapshot(const Id& id);
    [[nodiscard]] std::vector<AutoStartItem> autoStart();
    void setAutoStart(const std::vector<AutoStartItem>& items);
    [[nodiscard]] std::vector<RecentTarget> recentTargets();  // newest first
    void touchRecentTarget(const RecentTarget& target);       // inserts or refreshes, then drops the oldest beyond the limit
    void clearRecentTargets();

private:
    storage::Database& m_db;
};

/// Credential sets and the default session (Phase 15, schema v14).
class CredentialSetRepository {
public:
    explicit CredentialSetRepository(storage::Database& db) : m_db(db) {}
    [[nodiscard]] std::vector<CredentialSet> loadAll();  // by name
    [[nodiscard]] std::optional<CredentialSet> get(const Id& id);
    void insert(const CredentialSet& set);
    void update(const CredentialSet& set);
    bool remove(const Id& id);
    [[nodiscard]] std::optional<std::string> defaultSession();
    void setDefaultSession(const std::optional<std::string>& json, Timestamp when);

private:
    storage::Database& m_db;
};

/// Macros and their steps (Phase 10, schema v11). Two statements per load regardless of the number of macros.
class MacroRepository {
public:
    explicit MacroRepository(storage::Database& db) : m_db(db) {}
    [[nodiscard]] std::vector<Macro> loadAll();
    [[nodiscard]] std::optional<Macro> get(const Id& id);
    void insert(const Macro& macro);
    void update(const Macro& macro);  // name, description, modified_at and all steps
    bool remove(const Id& id);
    [[nodiscard]] bool nameExists(const std::string& name, const std::optional<Id>& excluding);

private:
    void saveSteps(const Macro& macro);
    storage::Database& m_db;
};

/// Buttons of the button bar (Phase 10, schema v11).
class ButtonRepository {
public:
    explicit ButtonRepository(storage::Database& db) : m_db(db) {}
    [[nodiscard]] std::vector<MacroButton> loadAll();  // ordered by sort_order
    [[nodiscard]] std::optional<MacroButton> get(const Id& id);
    void insert(const MacroButton& button);
    void update(const MacroButton& button);
    bool remove(const Id& id);
    [[nodiscard]] std::int64_t nextSortOrder();
    [[nodiscard]] std::int64_t count();
    /// Puts a command into a folder at a place; nothing else of it changes.
    void place(const Id& command, const Id& folder, std::int64_t sortOrder);

    [[nodiscard]] std::vector<CommandFolder> folders();  // ordered
    void insertFolder(const CommandFolder& folder);
    bool updateFolder(const CommandFolder& folder);
    bool removeFolder(const Id& id);  // with its commands (CASCADE)

private:
    storage::Database& m_db;
};

struct CredentialRecord {
    std::string ref;
    CredentialKind kind = CredentialKind::Password;
    Timestamp createdAt = 0;
};

// Bookkeeping of which opaque credential references exist. The secrets themselves live only in the
// operating system's credential store.
class CredentialRepository {
public:
    explicit CredentialRepository(storage::Database& db) : m_db(db) {}
    void insert(const CredentialRecord& record);
    bool remove(const std::string& ref);
    [[nodiscard]] std::optional<CredentialRecord> get(const std::string& ref);
    [[nodiscard]] std::vector<CredentialRecord> all();
    void setKind(const std::string& ref, CredentialKind kind);

private:
    storage::Database& m_db;
};

}  // namespace st::sessions

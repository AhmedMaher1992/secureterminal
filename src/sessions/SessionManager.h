#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "security/CredentialStore.h"
#include "sessions/Model.h"
#include "sessions/Repositories.h"
#include "sessions/Result.h"
#include "sessions/Validation.h"
#include "storage/Migrations.h"

namespace st::sessions {

enum class FolderDeleteMode {
    MoveContentsToParent,  // sessions and sub-folders move up one level (refused if names would collide)
    DeleteContents         // the whole subtree is deleted, including its sessions and their stored secrets
};

enum class SecretState {
    NotApplicable,     // the session's authentication does not use a stored secret
    None,              // none saved
    Present,           // saved and found in the credential store
    Missing,           // referenced but absent from the store (deleted in Credential Manager, other machine, ...)
    StoreUnavailable   // the credential store could not be queried
};

struct LoadedSecret {
    std::optional<st::security::SecureString> secret;  // wiped when it goes out of scope
    SecretState state = SecretState::None;
};

struct ReconcileReport {
    int orphanRecordsRemoved = 0;  // credential references no session uses any more
    int orphanSecretsRemoved = 0;  // secrets in the store that no reference record points to
    std::vector<Id> sessionsWithMissingSecret;
    std::vector<Id> setsWithMissingSecret;  // credential sets (Phase 15)
    bool storeAvailable = true;
};

struct Change {
    enum class Kind { Sessions, Folders, Profiles, Settings, Macros, Buttons, Snapshots, AutoStart, Recent, CredentialSets };
    Kind kind = Kind::Sessions;
};

struct ManagerOptions {
    storage::OpenOptions database;
    storage::MigrationOptions migration;
    std::function<Timestamp()> clock;                 // default: system clock (tests inject a fake)
    ValidationContext validation;                     // default: probes the file system for warnings
    std::vector<storage::Migration> migrations;       // default: sessionMigrations() (tests inject longer chains)
    std::string credentialService = kCredentialService;  // namespace of this application's secrets in the credential store
};

/// Application-level operations on saved sessions, folders, terminal profiles, settings and the references
/// to stored credentials. It is the only component the UI talks to; it owns the database connection and
/// returns domain objects. Every operation is one transaction; expected failures are returned as Error and
/// never as exceptions.
///
/// Threading: confined to the thread that opened it (the GUI thread). Operations are short (batched,
/// indexed; see docs/storage/performance.md), so they are executed synchronously.
/// Observers are called synchronously on that thread after a change has been committed.
class SessionManager {
public:
    [[nodiscard]] static Result<std::unique_ptr<SessionManager>> open(const std::filesystem::path& databasePath,
                                                                      std::shared_ptr<st::security::CredentialStore> credentials,
                                                                      ManagerOptions options = {});
    ~SessionManager();
    SessionManager(const SessionManager&) = delete;
    SessionManager& operator=(const SessionManager&) = delete;

    // --- sessions
    [[nodiscard]] Result<std::vector<SavedSession>> listSessions();
    [[nodiscard]] Result<SavedSession> getSession(const Id& id);
    [[nodiscard]] Result<std::vector<SavedSession>> findSessions(const std::string& idOrName);
    [[nodiscard]] Result<SavedSession> createSession(SavedSession draft);
    [[nodiscard]] Result<SavedSession> updateSession(SavedSession edited);
    [[nodiscard]] Status deleteSession(const Id& id);
    [[nodiscard]] Status moveSession(const Id& id, const std::optional<Id>& folder);
    [[nodiscard]] Result<SavedSession> duplicateSession(const Id& id);
    [[nodiscard]] Status recordLastUsed(const Id& id);

    // --- several sessions at once (Phase 15, docs/sessions/session-manager.md)
    /// Stores all of them or none (one transaction); the error names the first session that cannot be stored. Can be undone
    /// as one step: what the change made meaningless (a stored password) is kept until then.
    [[nodiscard]] Status updateSessions(std::vector<SavedSession> edited);
    /// How many sessions undoUpdateSessions() would put back (0: nothing to undo).
    [[nodiscard]] int undoableSessions() const noexcept { return static_cast<int>(m_undo.size()); }
    /// Puts the sessions of the last updateSessions() back. Refused, changing nothing, when one was edited or deleted since.
    [[nodiscard]] Status undoUpdateSessions();

    // --- the values a new session starts with (Phase 15)
    /// Without stored values: those of a plain SavedSession. Never carries a name, folder, id or secret.
    [[nodiscard]] Result<SavedSession> defaultSession();
    [[nodiscard]] Status setDefaultSession(const SavedSession& values);
    [[nodiscard]] Status clearDefaultSession();

    // --- credential sets (Phase 15)
    [[nodiscard]] Result<std::vector<CredentialSet>> listCredentialSets();
    [[nodiscard]] Result<CredentialSet> getCredentialSet(const Id& id);
    [[nodiscard]] Result<CredentialSet> createCredentialSet(CredentialSet draft);
    /// Switching to "always ask", or to the other kind, removes the stored secret.
    [[nodiscard]] Result<CredentialSet> updateCredentialSet(CredentialSet edited);
    /// Its sessions stay and ask for their password afterwards; the UI asks before (sessionsUsing).
    [[nodiscard]] Status deleteCredentialSet(const Id& id);
    [[nodiscard]] Result<std::vector<SavedSession>> sessionsUsing(const Id& credentialSetId);
    [[nodiscard]] Status setCredentialSetSecret(const Id& id, const st::security::SecureString& secret);
    [[nodiscard]] Status clearCredentialSetSecret(const Id& id);
    [[nodiscard]] Result<SecretState> credentialSetSecretState(const Id& id);
    /// Puts the set's user name into the session's settings, for a launch (never stored back).
    void resolveCredentialSet(SavedSession& session);

    // --- folders
    [[nodiscard]] Result<std::vector<Folder>> listFolders();
    [[nodiscard]] Result<Folder> createFolder(const std::string& name, const std::optional<Id>& parent);
    [[nodiscard]] Status renameFolder(const Id& id, const std::string& name);
    [[nodiscard]] Status moveFolder(const Id& id, const std::optional<Id>& newParent);
    [[nodiscard]] Status deleteFolder(const Id& id, FolderDeleteMode mode);

    // --- terminal profiles
    [[nodiscard]] Result<std::vector<TerminalProfile>> listProfiles();
    [[nodiscard]] Result<TerminalProfile> getProfile(const Id& id);
    [[nodiscard]] Result<TerminalProfile> createProfile(TerminalProfile draft);
    [[nodiscard]] Status updateProfile(TerminalProfile edited);
    [[nodiscard]] Status deleteProfile(const Id& id);
    // The profile a session uses: its own, else the default profile.
    [[nodiscard]] Result<TerminalProfile> profileFor(const SavedSession& session);

    // ---- macros and the button bar (Phase 10). Configuration only: a credential step references the pane's own
    // saved secret and stores nothing. Deleting a macro deletes the buttons that run it.
    [[nodiscard]] Result<std::vector<Macro>> listMacros();
    [[nodiscard]] Result<Macro> getMacro(const Id& id);
    [[nodiscard]] Result<Macro> createMacro(Macro draft);
    [[nodiscard]] Result<Macro> updateMacro(Macro edited);
    [[nodiscard]] Status deleteMacro(const Id& id);
    [[nodiscard]] Result<std::vector<MacroButton>> listButtons();
    [[nodiscard]] Result<MacroButton> createButton(MacroButton draft);
    [[nodiscard]] Result<MacroButton> updateButton(MacroButton edited);
    [[nodiscard]] Status deleteButton(const Id& id);

    // ---- folders of commands (Phase 16, docs/productivity/commands.md). A command without a folder goes into the first one.
    [[nodiscard]] Result<std::vector<CommandFolder>> listCommandFolders();
    [[nodiscard]] Result<CommandFolder> createCommandFolder(const std::string& name);
    [[nodiscard]] Status renameCommandFolder(const Id& id, const std::string& name);
    /// `keepIn`: its commands move there first; without it they are deleted with the folder.
    [[nodiscard]] Status deleteCommandFolder(const Id& id, const std::optional<Id>& keepIn);
    /// Every folder, in the order they are to be shown.
    [[nodiscard]] Status orderCommandFolders(const std::vector<Id>& ids);
    /// Puts the commands into the folder, in this order, before the one at `index` (-1: at the end).
    [[nodiscard]] Status placeCommands(const std::vector<Id>& commands, const Id& folder, int index = -1);

    // --- application settings
    [[nodiscard]] Result<ApplicationSettings> applicationSettings();
    [[nodiscard]] Status updateApplicationSettings(const ApplicationSettings& settings);

    // --- workspace layout snapshot (opaque text owned by the workspace layer; never contains secrets)
    [[nodiscard]] Result<std::optional<std::string>> loadWorkspaceState();
    [[nodiscard]] Status saveWorkspaceState(const std::string& json);
    [[nodiscard]] Status clearWorkspaceState();

    // --- named snapshots, auto sessions, recent targets (Phase 15)
    [[nodiscard]] Result<std::vector<StoredSnapshot>> listSnapshots();
    [[nodiscard]] Result<StoredSnapshot> getSnapshot(const Id& id);
    /// A new snapshot, or with `replace` new content for the one of that name. The name is trimmed and unique.
    [[nodiscard]] Result<StoredSnapshot> saveSnapshot(const std::string& name, const std::string& json, bool replace = false);
    [[nodiscard]] Status renameSnapshot(const Id& id, const std::string& name);
    [[nodiscard]] Status deleteSnapshot(const Id& id);
    [[nodiscard]] Result<std::vector<AutoStartItem>> autoStart();
    /// At most one snapshot; duplicates and things that do not exist are refused.
    [[nodiscard]] Status setAutoStart(const std::vector<AutoStartItem>& items);
    [[nodiscard]] Result<std::vector<RecentTarget>> recentTargets();
    [[nodiscard]] Status recordRecentTarget(RecentTarget target);
    [[nodiscard]] Status clearRecentTargets();

    // --- credentials. The secret is passed in, handed to the credential store and never kept.
    [[nodiscard]] Status setSecret(const Id& sessionId, const st::security::SecureString& secret);
    [[nodiscard]] Status clearSecret(const Id& sessionId);
    [[nodiscard]] Result<SecretState> secretState(const Id& sessionId);
    [[nodiscard]] Result<LoadedSecret> loadSecret(const Id& sessionId);
    /// Cleans up only what is this database's own.
    [[nodiscard]] Result<ReconcileReport> reconcileCredentials();
    /// The name of a secret in the credential store: "SecureTerminal/<id of this database>/<ref>".
    [[nodiscard]] st::security::CredentialKey keyFor(const std::string& ref) const;

    // --- change notification (GUI thread)
    int addObserver(std::function<void(const Change&)> observer);
    void removeObserver(int token);

    // --- diagnostics
    [[nodiscard]] const std::filesystem::path& databasePath() const;
    [[nodiscard]] std::string journalMode() const;
    [[nodiscard]] int schemaVersion() const noexcept { return m_schemaVersion; }
    [[nodiscard]] const storage::MigrationResult& lastMigration() const noexcept { return m_migration; }
    [[nodiscard]] const ValidationContext& validationContext() const noexcept { return m_validation; }
    [[nodiscard]] Timestamp now() const { return m_clock(); }

private:
    SessionManager() = default;

    std::unique_ptr<storage::Database> m_db;
    std::shared_ptr<st::security::CredentialStore> m_credentials;
    std::unique_ptr<SessionRepository> m_sessions;
    std::unique_ptr<FolderRepository> m_folders;
    std::unique_ptr<ProfileRepository> m_profiles;
    std::unique_ptr<MacroRepository> m_macros;
    std::unique_ptr<ButtonRepository> m_buttons;
    std::unique_ptr<SettingsRepository> m_settings;
    std::unique_ptr<WorkspaceStateRepository> m_workspaceState;
    std::unique_ptr<StartupRepository> m_startup;
    std::unique_ptr<CredentialSetRepository> m_sets;
    struct Undo {
        SavedSession before;
        Timestamp writtenAt = 0;  // modified_at of our change: a later edit has another one
    };
    std::vector<Undo> m_undo;
    std::vector<std::string> m_heldRefs;  // secrets only the undo still needs
    void dropUndo();
    /// The first folder; a new one when there is none (inside a transaction).
    [[nodiscard]] Id defaultCommandFolder();
    /// Checks of a session against the database, inside a transaction: folder, profile, credential set, name.
    [[nodiscard]] std::optional<Error> checkReferences(const SavedSession& session, const std::optional<Id>& self);
    /// An SSH session without a user name of its own gets that of its credential set. A connection asks the set anyway
    /// (resolveCredentialSet); this is what remains when the set is deleted.
    void takeUserFromSet(SavedSession& session);
    /// Which stored secret or set survives an edit (role and protocol rules).
    void settleCredentials(SavedSession& edited, const SavedSession& existing);
    [[nodiscard]] Status storeSecret(const std::string& ref, const st::security::SecureString& secret, const std::function<void()>& compensate);
    std::unique_ptr<CredentialRepository> m_credentialRecords;
    std::function<Timestamp()> m_clock;
    ValidationContext m_validation;
    std::string m_service;
    int m_schemaVersion = 0;
    storage::MigrationResult m_migration;
    std::vector<std::pair<int, std::function<void(const Change&)>>> m_observers;
    int m_nextToken = 1;

    void notify(Change::Kind kind);
    /// "SecureTerminal/<ref>", the name 1.0 gave a secret: still read, and removed with its session, but never cleaned up
    /// when it is unknown, because it can belong to another copy's database.
    [[nodiscard]] st::security::CredentialKey oldKeyFor(const std::string& ref) const;
    [[nodiscard]] st::security::CredentialStatus storeStored(const std::string& ref, const st::security::SecureString& secret);
    [[nodiscard]] st::security::CredentialResult loadStored(const std::string& ref);
    /// Every reference whose secret is in the store, under either name; nullopt: the store cannot be read.
    [[nodiscard]] std::optional<std::set<std::string>> storedRefs();
    [[nodiscard]] SecretState stateOf(const std::optional<std::string>& ref);
    std::string m_identity;  // of this database (schema v15); empty: a database without one (tests)
    // Deletes the secret behind `ref` (if the DB no longer references it). Best effort; failures are logged and left to reconcile.
    void eraseSecret(const std::string& ref);
    [[nodiscard]] std::optional<std::string> releaseCredentialIfUnused(const std::optional<std::string>& ref);
    [[nodiscard]] std::string uniqueSessionName(const std::optional<Id>& folder, const std::string& base);
    template <class F>
    auto guarded(F&& f) -> decltype(f());
};

}  // namespace st::sessions

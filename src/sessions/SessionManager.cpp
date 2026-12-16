#include "sessions/ManagerInternal.h"
#include "sessions/SessionManager.h"

#include <algorithm>
#include <chrono>
#include <set>

#include "common/Logger.h"
#include "sessions/Schema.h"

namespace st::sessions {

using storage::ErrorKind;
using storage::StorageError;
using storage::Transaction;
using st::security::CredentialStatus;

namespace {

constexpr const char* kLog = "sessions";

Error makeError(ErrorCode code, std::string message) { return Error{code, std::move(message), {}}; }

Error validationError(std::vector<Issue> issues) {
    Error e;
    e.code = ErrorCode::Validation;
    e.message = summarize(issues);
    e.issues = std::move(issues);
    return e;
}

std::filesystem::path pathFromUtf8(const std::string& s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

Timestamp systemNow() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

}  // namespace

// ------------------------------------------------------------------- open

Result<std::unique_ptr<SessionManager>> SessionManager::open(const std::filesystem::path& databasePath,
                                                             std::shared_ptr<st::security::CredentialStore> credentials,
                                                             ManagerOptions options) {
    const auto started = std::chrono::steady_clock::now();
    std::unique_ptr<SessionManager> m(new SessionManager());
    m->m_credentials = std::move(credentials);
    m->m_clock = options.clock ? std::move(options.clock) : std::function<Timestamp()>(systemNow);
    m->m_validation = options.validation;
    m->m_service = options.credentialService;
    if (!m->m_validation.fileExists) {
        m->m_validation.fileExists = [](const std::string& p) {
            std::error_code ec;
            return std::filesystem::is_regular_file(pathFromUtf8(p), ec);
        };
    }
    if (!m->m_validation.directoryExists) {
        m->m_validation.directoryExists = [](const std::string& p) {
            std::error_code ec;
            return std::filesystem::is_directory(pathFromUtf8(p), ec);
        };
    }
    try {
        m->m_db = storage::Database::open(databasePath, options.database);
        const auto& list = options.migrations.empty() ? sessionMigrations() : options.migrations;
        m->m_migration = storage::migrate(*m->m_db, list, options.migration);
        m->m_schemaVersion = m->m_migration.toVersion;
        if (m->m_db->queryInt("SELECT count(*) FROM sqlite_master WHERE type='table' AND name='database_identity'").value_or(0) == 1) {
            m->m_identity = m->m_db->queryText("SELECT uuid FROM database_identity WHERE id = 1").value_or("");
        }
        m->m_db->startLog();
    } catch (const StorageError& e) {
        ST_ERROR(kLog, "cannot open the session database ({}): {}", storage::toString(e.kind()), e.what());
        Error err = fromStorage(e);
        err.message = "Cannot use the session database '" + databasePath.string() + "': " + err.message +
                      ". The file has not been modified or deleted.";
        return err;
    }
    m->m_sessions = std::make_unique<SessionRepository>(*m->m_db);
    m->m_folders = std::make_unique<FolderRepository>(*m->m_db);
    m->m_profiles = std::make_unique<ProfileRepository>(*m->m_db);
    m->m_macros = std::make_unique<MacroRepository>(*m->m_db);
    m->m_buttons = std::make_unique<ButtonRepository>(*m->m_db);
    m->m_settings = std::make_unique<SettingsRepository>(*m->m_db);
    m->m_workspaceState = std::make_unique<WorkspaceStateRepository>(*m->m_db);
    m->m_startup = std::make_unique<StartupRepository>(*m->m_db);
    m->m_sets = std::make_unique<CredentialSetRepository>(*m->m_db);
    m->m_credentialRecords = std::make_unique<CredentialRepository>(*m->m_db);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    ST_INFO(kLog, "session database ready: schema v{} (migrated from v{}), journal {}, SQLite {}, {} ms", m->m_schemaVersion,
            m->m_migration.fromVersion, m->m_db->journalMode(), storage::Database::sqliteVersion(), ms);
    return m;
}

SessionManager::~SessionManager() { dropUndo(); }  // secrets that only the undo still needed

const std::filesystem::path& SessionManager::databasePath() const { return m_db->path(); }
std::string SessionManager::journalMode() const { return m_db->journalMode(); }

int SessionManager::addObserver(std::function<void(const Change&)> observer) {
    m_observers.emplace_back(m_nextToken, std::move(observer));
    return m_nextToken++;
}

void SessionManager::removeObserver(int token) {
    std::erase_if(m_observers, [token](const auto& o) { return o.first == token; });
}

void SessionManager::notify(Change::Kind kind) {
    const auto observers = m_observers;  // an observer may add/remove observers
    for (const auto& o : observers) {
        o.second(Change{kind});
    }
}

st::security::CredentialKey SessionManager::oldKeyFor(const std::string& ref) const { return {m_service, ref}; }

st::security::CredentialKey SessionManager::keyFor(const std::string& ref) const {
    return m_identity.empty() ? oldKeyFor(ref) : st::security::CredentialKey{m_service, m_identity + "/" + ref};
}

CredentialStatus SessionManager::storeStored(const std::string& ref, const st::security::SecureString& secret) {
    const auto status = m_credentials->store(keyFor(ref), secret);
    if (status == CredentialStatus::Ok && !m_identity.empty()) (void)m_credentials->remove(oldKeyFor(ref));  // replaced
    return status;
}

st::security::CredentialResult SessionManager::loadStored(const std::string& ref) {
    auto own = m_credentials->load(keyFor(ref));
    if (own.status != CredentialStatus::NotFound || m_identity.empty()) return own;
    return m_credentials->load(oldKeyFor(ref));
}

std::optional<std::set<std::string>> SessionManager::storedRefs() {
    const auto list = m_credentials->listAccounts(m_service);
    if (list.status != CredentialStatus::Ok) return std::nullopt;
    const std::string mine = m_identity + "/";
    std::set<std::string> refs;
    for (const auto& account : list.accounts) {
        if (!m_identity.empty() && account.rfind(mine, 0) == 0) refs.insert(account.substr(mine.size()));
        else refs.insert(account);
    }
    return refs;
}

SecretState SessionManager::stateOf(const std::optional<std::string>& ref) {
    if (!ref) return SecretState::None;
    const auto refs = storedRefs();
    if (!refs) return SecretState::StoreUnavailable;
    return refs->contains(*ref) ? SecretState::Present : SecretState::Missing;
}

void SessionManager::eraseSecret(const std::string& ref) {
    auto status = m_credentials->remove(keyFor(ref));
    if (!m_identity.empty()) {
        const auto old = m_credentials->remove(oldKeyFor(ref));
        if (status == CredentialStatus::NotFound) status = old;
    }
    if (status != CredentialStatus::Ok && status != CredentialStatus::NotFound) {
        ST_WARN(kLog, "could not delete the stored secret for credential {} ({}); reconciliation will retry", ref, st::security::toString(status));
    }
}

std::optional<std::string> SessionManager::releaseCredentialIfUnused(const std::optional<std::string>& ref) {
    if (!ref || m_sessions->countReferencing(*ref) > 0) {
        return std::nullopt;
    }
    m_credentialRecords->remove(*ref);
    return ref;
}

std::string SessionManager::uniqueSessionName(const std::optional<Id>& folder, const std::string& base) {
    std::string candidate = base + " (copy)";
    for (int n = 2; m_sessions->nameExists(folder, candidate, std::nullopt) && n < 10000; ++n) {
        candidate = base + " (copy " + std::to_string(n) + ")";
    }
    return candidate;
}

// ---------------------------------------------------------------- sessions

Result<std::vector<SavedSession>> SessionManager::listSessions() {
    return guarded([&]() -> Result<std::vector<SavedSession>> { return m_sessions->loadAll(); });
}

Result<SavedSession> SessionManager::getSession(const Id& id) {
    return guarded([&]() -> Result<SavedSession> {
        auto s = m_sessions->get(id);
        if (!s) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        return std::move(*s);
    });
}

Result<std::vector<SavedSession>> SessionManager::findSessions(const std::string& idOrName) {
    return guarded([&]() -> Result<std::vector<SavedSession>> {
        std::vector<SavedSession> found;
        if (isValidId(idOrName)) {
            if (auto s = m_sessions->get(idOrName)) {
                found.push_back(std::move(*s));
                return found;
            }
        }
        auto lower = [](std::string x) {
            std::transform(x.begin(), x.end(), x.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return x;
        };
        const std::string wanted = lower(trimmed(idOrName));
        for (auto& s : m_sessions->loadAll()) {
            if (lower(s.name) == wanted) {
                found.push_back(std::move(s));
            }
        }
        return found;
    });
}

Result<SavedSession> SessionManager::createSession(SavedSession s) {
    s.name = trimmed(s.name);
    if (auto issues = validate(s, m_validation); hasErrors(issues)) {
        return validationError(std::move(issues));
    }
    auto result = guarded([&]() -> Result<SavedSession> {
        Transaction tx(*m_db);
        takeUserFromSet(s);
        if (auto problem = checkReferences(s, std::nullopt)) return std::move(*problem);
        s.id = newId();
        s.createdAt = s.modifiedAt = m_clock();
        s.lastUsedAt.reset();
        s.credentialRef.reset();  // secrets are attached only through setSecret()
        s.sortOrder = m_sessions->nextSortOrder(s.folderId);
        m_sessions->insert(s);
        tx.commit();
        ST_INFO(kLog, "created session {} ({})", s.id, toDb(s.protocol));
        return s;
    });
    if (result.ok()) {
        notify(Change::Kind::Sessions);
    }
    return result;
}

Result<SavedSession> SessionManager::updateSession(SavedSession s) {
    s.name = trimmed(s.name);
    if (auto issues = validate(s, m_validation); hasErrors(issues)) {
        return validationError(std::move(issues));
    }
    std::optional<std::string> erase;
    auto result = guarded([&]() -> Result<SavedSession> {
        Transaction tx(*m_db);
        auto existing = m_sessions->get(s.id);
        if (!existing) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        s.createdAt = existing->createdAt;
        s.lastUsedAt = existing->lastUsedAt;
        s.sortOrder = s.folderId == existing->folderId ? existing->sortOrder : m_sessions->nextSortOrder(s.folderId);
        s.modifiedAt = m_clock();
        settleCredentials(s, *existing);
        takeUserFromSet(s);
        if (auto problem = checkReferences(s, s.id)) return std::move(*problem);
        m_sessions->update(s);
        erase = releaseCredentialIfUnused(existing->credentialRef != s.credentialRef ? existing->credentialRef : std::nullopt);
        tx.commit();
        ST_INFO(kLog, "updated session {}", s.id);
        return s;
    });
    if (erase) {
        eraseSecret(*erase);
    }
    if (result.ok()) {
        notify(Change::Kind::Sessions);
    }
    return result;
}

std::optional<Error> SessionManager::checkReferences(const SavedSession& s, const std::optional<Id>& self) {
    if (s.folderId && !m_folders->get(*s.folderId)) return makeError(ErrorCode::NotFound, "The destination folder no longer exists.");
    if (s.profileId && !m_profiles->get(*s.profileId)) return makeError(ErrorCode::NotFound, "The terminal profile no longer exists.");
    if (s.credentialSetId) {
        const auto set = m_sets->get(*s.credentialSetId);
        if (!set) return makeError(ErrorCode::NotFound, "The credential set no longer exists.");
        if (s.protocol == Protocol::LocalShell) return makeError(ErrorCode::Validation, "A local shell uses no credential set.");
        if (s.protocol == Protocol::Ssh && trimmed(s.ssh.username).empty() && set->username.empty()) {
            return makeError(ErrorCode::Validation, "A user name is required: neither the session nor the credential set '" + set->name + "' has one.");
        }
    }
    if (m_sessions->nameExists(s.folderId, s.name, self)) {
        return makeError(ErrorCode::Duplicate, "A session named '" + s.name + "' already exists in this folder.");
    }
    return std::nullopt;
}

void SessionManager::takeUserFromSet(SavedSession& s) {
    if (s.protocol != Protocol::Ssh || !s.credentialSetId || !trimmed(s.ssh.username).empty()) return;
    if (const auto set = m_sets->get(*s.credentialSetId)) s.ssh.username = set->username;
}

void SessionManager::settleCredentials(SavedSession& s, const SavedSession& existing) {
    s.credentialRef = existing.credentialRef;
    // A stored secret only makes sense for the role it was saved for (password vs key passphrase), and for the
    // protocol it was saved for: an SSH password must never become a Telnet logon secret sent in clear text. The same
    // for a credential set, unless the edit chose another one for the new protocol.
    if (s.protocol != existing.protocol && s.credentialSetId && s.credentialSetId == existing.credentialSetId) s.credentialSetId.reset();
    if (s.credentialSetId) {
        s.credentialRef.reset();  // the set replaces the session's own secret
    } else if (s.credentialRef) {
        const auto record = m_credentialRecords->get(*s.credentialRef);
        if (!record || credentialKindFor(s) != std::optional<CredentialKind>(record->kind) || s.protocol != existing.protocol) {
            s.credentialRef.reset();
        }
    }
}

Status SessionManager::deleteSession(const Id& id) {
    std::optional<std::string> erase;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto existing = m_sessions->get(id);
        if (!existing) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        m_sessions->remove(id);
        erase = releaseCredentialIfUnused(existing->credentialRef);
        tx.commit();
        ST_INFO(kLog, "deleted session {}", id);
        return Status();
    });
    if (erase) {
        eraseSecret(*erase);
    }
    if (status.ok()) {
        notify(Change::Kind::Sessions);
    }
    return status;
}

Status SessionManager::moveSession(const Id& id, const std::optional<Id>& folder) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto s = m_sessions->get(id);
        if (!s) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        if (folder && !m_folders->get(*folder)) {
            return makeError(ErrorCode::NotFound, "The destination folder no longer exists.");
        }
        if (s->folderId == folder) {
            return Status();
        }
        if (m_sessions->nameExists(folder, s->name, id)) {
            return makeError(ErrorCode::Duplicate, "The destination folder already contains a session named '" + s->name + "'.");
        }
        s->folderId = folder;
        s->sortOrder = m_sessions->nextSortOrder(folder);
        s->modifiedAt = m_clock();
        m_sessions->update(*s);
        tx.commit();
        ST_INFO(kLog, "moved session {}", id);
        return Status();
    });
    if (status.ok()) {
        notify(Change::Kind::Sessions);
    }
    return status;
}

Result<SavedSession> SessionManager::duplicateSession(const Id& id) {
    std::optional<std::string> sourceRef;
    auto result = guarded([&]() -> Result<SavedSession> {
        Transaction tx(*m_db);
        auto source = m_sessions->get(id);
        if (!source) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        sourceRef = source->credentialRef;
        SavedSession copy = *source;
        copy.id = newId();
        copy.name = uniqueSessionName(copy.folderId, source->name);
        copy.createdAt = copy.modifiedAt = m_clock();
        copy.lastUsedAt.reset();
        copy.favorite = false;
        copy.credentialRef.reset();
        for (auto& rule : copy.ssh.forwards) {
            rule.id = newId();  // rule ids are primary keys: the copy needs its own
        }
        copy.sortOrder = m_sessions->nextSortOrder(copy.folderId);
        m_sessions->insert(copy);
        tx.commit();
        ST_INFO(kLog, "duplicated session {} as {}", id, copy.id);
        return copy;
    });
    if (result.ok() && sourceRef) {
        // The copy gets its own credential reference holding a copy of the secret, so later edits of one
        // session's secret never silently change the other's.
        auto loaded = loadStored(*sourceRef);
        if (loaded.status == CredentialStatus::Ok && loaded.secret) {
            if (auto st = setSecret(result.value().id, *loaded.secret); !st.ok()) {
                ST_WARN(kLog, "the duplicate was created but its secret could not be copied: {}", st.error().message);
            } else if (auto fresh = getSession(result.value().id); fresh.ok()) {
                result = std::move(fresh);
            }
        }
    }
    if (result.ok()) {
        notify(Change::Kind::Sessions);
    }
    return result;
}

Status SessionManager::recordLastUsed(const Id& id) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db, storage::Durability::Relaxed);  // written while sessions connect
        if (!m_sessions->get(id)) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        m_sessions->touchLastUsed(id, m_clock());
        tx.commit();
        return Status();
    });
    if (status.ok()) {
        notify(Change::Kind::Sessions);
    }
    return status;
}

// ----------------------------------------------------------------- folders

Result<std::vector<Folder>> SessionManager::listFolders() {
    return guarded([&]() -> Result<std::vector<Folder>> { return m_folders->loadAll(); });
}

Result<Folder> SessionManager::createFolder(const std::string& rawName, const std::optional<Id>& parent) {
    const std::string name = trimmed(rawName);
    if (auto issues = validateFolderName(name); hasErrors(issues)) {
        return validationError(std::move(issues));
    }
    auto result = guarded([&]() -> Result<Folder> {
        Transaction tx(*m_db);
        if (parent && !m_folders->get(*parent)) {
            return makeError(ErrorCode::NotFound, "The parent folder no longer exists.");
        }
        if (m_folders->nameExists(parent, name, std::nullopt)) {
            return makeError(ErrorCode::Duplicate, "A folder named '" + name + "' already exists here.");
        }
        Folder f;
        f.id = newId();
        f.name = name;
        f.parentId = parent;
        f.sortOrder = m_folders->nextSortOrder(parent);
        f.createdAt = f.modifiedAt = m_clock();
        m_folders->insert(f);
        tx.commit();
        ST_INFO(kLog, "created folder {}", f.id);
        return f;
    });
    if (result.ok()) {
        notify(Change::Kind::Folders);
    }
    return result;
}

Status SessionManager::renameFolder(const Id& id, const std::string& rawName) {
    const std::string name = trimmed(rawName);
    if (auto issues = validateFolderName(name); hasErrors(issues)) {
        return validationError(std::move(issues));
    }
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto f = m_folders->get(id);
        if (!f) {
            return makeError(ErrorCode::NotFound, "The folder no longer exists.");
        }
        if (m_folders->nameExists(f->parentId, name, id)) {
            return makeError(ErrorCode::Duplicate, "A folder named '" + name + "' already exists here.");
        }
        f->name = name;
        f->modifiedAt = m_clock();
        m_folders->update(*f);
        tx.commit();
        ST_INFO(kLog, "renamed folder {}", id);
        return Status();
    });
    if (status.ok()) {
        notify(Change::Kind::Folders);
    }
    return status;
}

Status SessionManager::moveFolder(const Id& id, const std::optional<Id>& newParent) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto f = m_folders->get(id);
        if (!f) {
            return makeError(ErrorCode::NotFound, "The folder no longer exists.");
        }
        if (newParent && !m_folders->get(*newParent)) {
            return makeError(ErrorCode::NotFound, "The destination folder no longer exists.");
        }
        if (f->parentId == newParent) {
            return Status();
        }
        if (wouldCreateCycle(m_folders->loadAll(), id, newParent)) {
            return makeError(ErrorCode::Cycle, "A folder cannot be moved into itself or one of its sub-folders.");
        }
        if (m_folders->nameExists(newParent, f->name, id)) {
            return makeError(ErrorCode::Duplicate, "The destination already contains a folder named '" + f->name + "'.");
        }
        f->parentId = newParent;
        f->sortOrder = m_folders->nextSortOrder(newParent);
        f->modifiedAt = m_clock();
        m_folders->update(*f);
        tx.commit();
        ST_INFO(kLog, "moved folder {}", id);
        return Status();
    });
    if (status.ok()) {
        notify(Change::Kind::Folders);
    }
    return status;
}

Status SessionManager::deleteFolder(const Id& id, FolderDeleteMode mode) {
    std::vector<std::string> erase;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto folder = m_folders->get(id);
        if (!folder) {
            return makeError(ErrorCode::NotFound, "The folder no longer exists.");
        }
        if (mode == FolderDeleteMode::DeleteContents) {
            for (const auto& [folderId, depth] : m_folders->subtreeDeepestFirst(id)) {
                (void)depth;
                for (const Id& sid : m_sessions->idsInFolder(folderId)) {
                    auto s = m_sessions->get(sid);
                    m_sessions->remove(sid);
                    if (s) {
                        if (auto ref = releaseCredentialIfUnused(s->credentialRef)) {
                            erase.push_back(*ref);
                        }
                    }
                }
                m_folders->remove(folderId);
            }
        } else {
            const std::optional<Id> parent = folder->parentId;
            // Free the name first so a child with the same name can move up into the parent.
            folder->name = id;
            m_folders->update(*folder);
            for (const Id& childId : m_folders->childIds(id)) {
                auto child = m_folders->get(childId);
                if (m_folders->nameExists(parent, child->name, std::nullopt)) {
                    return makeError(ErrorCode::Duplicate, "Cannot move the contents up: the parent already contains a folder named '" + child->name + "'.");
                }
                child->parentId = parent;
                child->sortOrder = m_folders->nextSortOrder(parent);
                child->modifiedAt = m_clock();
                m_folders->update(*child);
            }
            for (const Id& sid : m_sessions->idsInFolder(id)) {
                auto s = m_sessions->get(sid);
                if (m_sessions->nameExists(parent, s->name, std::nullopt)) {
                    return makeError(ErrorCode::Duplicate, "Cannot move the contents up: the parent already contains a session named '" + s->name + "'.");
                }
                s->folderId = parent;
                s->sortOrder = m_sessions->nextSortOrder(parent);
                s->modifiedAt = m_clock();
                m_sessions->update(*s);
            }
            m_folders->remove(id);
        }
        tx.commit();
        ST_INFO(kLog, "deleted folder {} ({})", id, mode == FolderDeleteMode::DeleteContents ? "with contents" : "contents moved up");
        return Status();
    });
    for (const auto& ref : erase) {
        eraseSecret(ref);
    }
    if (status.ok()) {
        notify(Change::Kind::Folders);
        notify(Change::Kind::Sessions);
    }
    return status;
}

// ---------------------------------------------------------------- profiles

Result<std::vector<TerminalProfile>> SessionManager::listProfiles() {
    return guarded([&]() -> Result<std::vector<TerminalProfile>> { return m_profiles->loadAll(); });
}

Result<TerminalProfile> SessionManager::getProfile(const Id& id) {
    return guarded([&]() -> Result<TerminalProfile> {
        auto p = m_profiles->get(id);
        if (!p) {
            return makeError(ErrorCode::NotFound, "The terminal profile no longer exists.");
        }
        return std::move(*p);
    });
}

Result<TerminalProfile> SessionManager::createProfile(TerminalProfile p) {
    p.name = trimmed(p.name);
    if (auto issues = validate(p); hasErrors(issues)) {
        return validationError(std::move(issues));
    }
    auto result = guarded([&]() -> Result<TerminalProfile> {
        Transaction tx(*m_db);
        if (m_profiles->nameExists(p.name, std::nullopt)) {
            return makeError(ErrorCode::Duplicate, "A profile named '" + p.name + "' already exists.");
        }
        p.id = newId();
        p.createdAt = p.modifiedAt = m_clock();
        m_profiles->insert(p);
        tx.commit();
        ST_INFO(kLog, "created terminal profile {}", p.id);
        return p;
    });
    if (result.ok()) {
        notify(Change::Kind::Profiles);
    }
    return result;
}

Status SessionManager::updateProfile(TerminalProfile p) {
    p.name = trimmed(p.name);
    if (auto issues = validate(p); hasErrors(issues)) {
        return validationError(std::move(issues));
    }
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        if (!m_profiles->get(p.id)) {
            return makeError(ErrorCode::NotFound, "The terminal profile no longer exists.");
        }
        if (m_profiles->nameExists(p.name, p.id)) {
            return makeError(ErrorCode::Duplicate, "A profile named '" + p.name + "' already exists.");
        }
        p.modifiedAt = m_clock();
        m_profiles->update(p);
        tx.commit();
        ST_INFO(kLog, "updated terminal profile {}", p.id);
        return Status();
    });
    if (status.ok()) {
        notify(Change::Kind::Profiles);
    }
    return status;
}

Status SessionManager::deleteProfile(const Id& id) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        if (!m_profiles->get(id)) {
            return makeError(ErrorCode::NotFound, "The terminal profile no longer exists.");
        }
        const std::string current = m_settings->get("default_profile_id").value_or(kDefaultProfileId);
        if (id == current || id == kDefaultProfileId) {
            return makeError(ErrorCode::InUse, "The default terminal profile cannot be deleted. Choose another default first.");
        }
        m_profiles->remove(id);  // sessions that used it fall back to the default profile (ON DELETE SET NULL)
        tx.commit();
        ST_INFO(kLog, "deleted terminal profile {}", id);
        return Status();
    });
    if (status.ok()) {
        notify(Change::Kind::Profiles);
        notify(Change::Kind::Sessions);
    }
    return status;
}

// ------------------------------------------------------------------------------------------- macros, buttons

Result<std::vector<Macro>> SessionManager::listMacros() {
    return guarded([&]() -> Result<std::vector<Macro>> { return m_macros->loadAll(); });
}

Result<Macro> SessionManager::getMacro(const Id& id) {
    return guarded([&]() -> Result<Macro> {
        if (auto m = m_macros->get(id)) return std::move(*m);
        return makeError(ErrorCode::NotFound, "The macro no longer exists.");
    });
}

Result<Macro> SessionManager::createMacro(Macro m) {
    m.name = trimmed(m.name);
    if (auto issues = validate(m); hasErrors(issues)) return validationError(std::move(issues));
    auto result = guarded([&]() -> Result<Macro> {
        Transaction tx(*m_db);
        if (m_macros->nameExists(m.name, std::nullopt)) return makeError(ErrorCode::Duplicate, "A macro named '" + m.name + "' already exists.");
        m.id = newId();
        m.createdAt = m.modifiedAt = m_clock();
        m_macros->insert(m);
        tx.commit();
        ST_INFO(kLog, "created macro {} ({} steps)", m.id, m.steps.size());
        return m;
    });
    if (result.ok()) notify(Change::Kind::Macros);
    return result;
}

Result<Macro> SessionManager::updateMacro(Macro m) {
    m.name = trimmed(m.name);
    if (auto issues = validate(m); hasErrors(issues)) return validationError(std::move(issues));
    auto result = guarded([&]() -> Result<Macro> {
        Transaction tx(*m_db);
        const auto old = m_macros->get(m.id);
        if (!old) return makeError(ErrorCode::NotFound, "The macro no longer exists.");
        if (m_macros->nameExists(m.name, m.id)) return makeError(ErrorCode::Duplicate, "A macro named '" + m.name + "' already exists.");
        m.createdAt = old->createdAt;
        m.modifiedAt = m_clock();
        m_macros->update(m);
        tx.commit();
        ST_INFO(kLog, "updated macro {} ({} steps)", m.id, m.steps.size());
        return m;
    });
    if (result.ok()) notify(Change::Kind::Macros);
    return result;
}

Status SessionManager::deleteMacro(const Id& id) {
    bool hadButtons = false;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        const auto buttons = m_buttons->loadAll();
        hadButtons = std::any_of(buttons.begin(), buttons.end(), [&](const MacroButton& b) { return b.macroId == id; });
        if (!m_macros->remove(id)) return makeError(ErrorCode::NotFound, "The macro no longer exists.");  // its buttons go with it (CASCADE)
        tx.commit();
        ST_INFO(kLog, "deleted macro {}", id);
        return Status();
    });
    if (status.ok()) {
        notify(Change::Kind::Macros);
        if (hadButtons) notify(Change::Kind::Buttons);
    }
    return status;
}

Result<std::vector<MacroButton>> SessionManager::listButtons() {
    return guarded([&]() -> Result<std::vector<MacroButton>> { return m_buttons->loadAll(); });
}

namespace {
bool hasFolder(const std::vector<CommandFolder>& folders, const Id& id) {
    return std::any_of(folders.begin(), folders.end(), [&](const CommandFolder& f) { return f.id == id; });
}

// The references of a button must exist (the foreign keys would refuse it too, with a less helpful message).
std::optional<Error> missingButtonTarget(SessionRepository& sessions, MacroRepository& macros, const MacroButton& b) {
    if (b.sessionId && !sessions.get(*b.sessionId)) return makeError(ErrorCode::NotFound, "The session of this button no longer exists.");
    if (b.macroId && !macros.get(*b.macroId)) return makeError(ErrorCode::NotFound, "The macro of this button no longer exists.");
    return std::nullopt;
}
}  // namespace

Result<MacroButton> SessionManager::createButton(MacroButton b) {
    b.label = trimmed(b.label);
    if (auto issues = validate(b); hasErrors(issues)) return validationError(std::move(issues));
    auto result = guarded([&]() -> Result<MacroButton> {
        Transaction tx(*m_db);
        if (auto missing = missingButtonTarget(*m_sessions, *m_macros, b)) return std::move(*missing);
        if (m_buttons->count() >= static_cast<std::int64_t>(kMaxButtons)) return makeError(ErrorCode::Validation, "There can be at most 2000 commands.");
        if (b.folderId.empty()) b.folderId = defaultCommandFolder();
        else if (!hasFolder(m_buttons->folders(), b.folderId)) return makeError(ErrorCode::NotFound, "The folder of this command no longer exists.");
        b.id = newId();
        b.sortOrder = m_buttons->nextSortOrder();
        b.createdAt = b.modifiedAt = m_clock();
        m_buttons->insert(b);
        tx.commit();
        ST_INFO(kLog, "created button {}", b.id);
        return b;
    });
    if (result.ok()) notify(Change::Kind::Buttons);
    return result;
}

Result<MacroButton> SessionManager::updateButton(MacroButton b) {
    b.label = trimmed(b.label);
    if (auto issues = validate(b); hasErrors(issues)) return validationError(std::move(issues));
    auto result = guarded([&]() -> Result<MacroButton> {
        Transaction tx(*m_db);
        const auto old = m_buttons->get(b.id);
        if (!old) return makeError(ErrorCode::NotFound, "The button no longer exists.");
        if (auto missing = missingButtonTarget(*m_sessions, *m_macros, b)) return std::move(*missing);
        if (b.folderId.empty()) b.folderId = old->folderId;
        else if (!hasFolder(m_buttons->folders(), b.folderId)) return makeError(ErrorCode::NotFound, "The folder of this command no longer exists.");
        b.createdAt = old->createdAt;
        b.modifiedAt = m_clock();
        m_buttons->update(b);
        tx.commit();
        return b;
    });
    if (result.ok()) notify(Change::Kind::Buttons);
    return result;
}

Id SessionManager::defaultCommandFolder() {
    const auto folders = m_buttons->folders();
    if (!folders.empty()) return folders.front().id;
    CommandFolder f;
    f.id = newId();
    f.name = "Commands";
    f.createdAt = f.modifiedAt = m_clock();
    m_buttons->insertFolder(f);
    return f.id;
}

Result<std::vector<CommandFolder>> SessionManager::listCommandFolders() {
    return guarded([&]() -> Result<std::vector<CommandFolder>> { return m_buttons->folders(); });
}

namespace {
std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::optional<Error> folderNameProblem(const std::vector<CommandFolder>& folders, const std::string& name, const std::optional<Id>& self) {
    if (name.empty()) return makeError(ErrorCode::Validation, "A folder needs a name.");
    if (name.size() > kMaxCommandName) return makeError(ErrorCode::Validation, "The name is too long (255 bytes at most).");
    if (std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; })) return makeError(ErrorCode::Validation, "The name contains control characters.");
    const auto same = [&](const CommandFolder& f) { return lowerAscii(f.name) == lowerAscii(name) && (!self || f.id != *self); };
    if (std::any_of(folders.begin(), folders.end(), same)) return makeError(ErrorCode::Duplicate, "A folder with this name exists already.");
    return std::nullopt;
}
}  // namespace

Result<CommandFolder> SessionManager::createCommandFolder(const std::string& rawName) {
    auto result = guarded([&]() -> Result<CommandFolder> {
        Transaction tx(*m_db);
        const auto folders = m_buttons->folders();
        CommandFolder f;
        f.name = trimmed(rawName);
        if (auto problem = folderNameProblem(folders, f.name, std::nullopt)) return std::move(*problem);
        if (folders.size() >= kMaxCommandFolders) return makeError(ErrorCode::Validation, "There can be at most 100 folders.");
        f.id = newId();
        f.sortOrder = folders.empty() ? 0 : folders.back().sortOrder + 1;
        f.createdAt = f.modifiedAt = m_clock();
        m_buttons->insertFolder(f);
        tx.commit();
        return f;
    });
    if (result.ok()) notify(Change::Kind::Buttons);
    return result;
}

Status SessionManager::renameCommandFolder(const Id& id, const std::string& rawName) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        const auto folders = m_buttons->folders();
        const auto it = std::find_if(folders.begin(), folders.end(), [&](const CommandFolder& f) { return f.id == id; });
        if (it == folders.end()) return makeError(ErrorCode::NotFound, "The folder no longer exists.");
        CommandFolder f = *it;
        f.name = trimmed(rawName);
        if (auto problem = folderNameProblem(folders, f.name, id)) return std::move(*problem);
        f.modifiedAt = m_clock();
        (void)m_buttons->updateFolder(f);
        tx.commit();
        return Status();
    });
    if (status.ok()) notify(Change::Kind::Buttons);
    return status;
}

Status SessionManager::deleteCommandFolder(const Id& id, const std::optional<Id>& keepIn) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        const auto folders = m_buttons->folders();
        if (!hasFolder(folders, id)) return makeError(ErrorCode::NotFound, "The folder no longer exists.");
        if (keepIn) {
            if (*keepIn == id || !hasFolder(folders, *keepIn)) return makeError(ErrorCode::NotFound, "The folder for its commands no longer exists.");
            std::int64_t next = m_buttons->nextSortOrder();
            for (const MacroButton& b : m_buttons->loadAll()) {
                if (b.folderId == id) m_buttons->place(b.id, *keepIn, next++);
            }
        }
        (void)m_buttons->removeFolder(id);
        tx.commit();
        ST_INFO(kLog, "deleted command folder {}", id);
        return Status();
    });
    if (status.ok()) notify(Change::Kind::Buttons);
    return status;
}

Status SessionManager::orderCommandFolders(const std::vector<Id>& ids) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto folders = m_buttons->folders();
        if (ids.size() != folders.size()) return makeError(ErrorCode::Validation, "The order must name every folder once.");
        for (CommandFolder& f : folders) {
            const auto at = std::find(ids.begin(), ids.end(), f.id);
            if (at == ids.end()) return makeError(ErrorCode::Validation, "The order must name every folder once.");
            f.sortOrder = at - ids.begin();
            (void)m_buttons->updateFolder(f);
        }
        tx.commit();
        return Status();
    });
    if (status.ok()) notify(Change::Kind::Buttons);
    return status;
}

Status SessionManager::placeCommands(const std::vector<Id>& commands, const Id& folder, int index) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        if (!hasFolder(m_buttons->folders(), folder)) return makeError(ErrorCode::NotFound, "The folder no longer exists.");
        const auto all = m_buttons->loadAll();
        for (const Id& id : commands) {
            if (std::none_of(all.begin(), all.end(), [&](const MacroButton& b) { return b.id == id; })) return makeError(ErrorCode::NotFound, "The command no longer exists.");
        }
        const auto moves = [&](const Id& id) { return std::find(commands.begin(), commands.end(), id) != commands.end(); };
        std::vector<Id> order;
        std::size_t at = std::size_t(-1);
        int position = 0;
        for (const MacroButton& b : all) {
            if (b.folderId != folder) continue;
            if (position++ == index) at = order.size();
            if (!moves(b.id)) order.push_back(b.id);
        }
        order.insert(at == std::size_t(-1) ? order.end() : order.begin() + static_cast<std::ptrdiff_t>(at), commands.begin(), commands.end());
        for (std::size_t i = 0; i < order.size(); ++i) m_buttons->place(order[i], folder, static_cast<std::int64_t>(i));
        tx.commit();
        return Status();
    });
    if (status.ok()) notify(Change::Kind::Buttons);
    return status;
}

Status SessionManager::deleteButton(const Id& id) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        if (!m_buttons->remove(id)) return makeError(ErrorCode::NotFound, "The button no longer exists.");
        tx.commit();
        return Status();
    });
    if (status.ok()) notify(Change::Kind::Buttons);
    return status;
}

Result<TerminalProfile> SessionManager::profileFor(const SavedSession& session) {
    return guarded([&]() -> Result<TerminalProfile> {
        if (session.profileId) {
            if (auto p = m_profiles->get(*session.profileId)) {
                return std::move(*p);
            }
        }
        const std::string defaultId = m_settings->get("default_profile_id").value_or(kDefaultProfileId);
        if (auto p = m_profiles->get(defaultId)) {
            return std::move(*p);
        }
        TerminalProfile fallback;  // the stored default vanished (manual database editing): use built-in values
        fallback.id = kDefaultProfileId;
        return fallback;
    });
}

// ---------------------------------------------------------------- settings

Result<ApplicationSettings> SessionManager::applicationSettings() {
    return guarded([&]() -> Result<ApplicationSettings> {
        ApplicationSettings a;
        if (auto v = m_settings->get("default_profile_id"); v && isValidId(*v)) {
            a.defaultProfileId = *v;
        }
        if (auto v = m_settings->get("default_local_shell")) {
            a.defaultLocalShell = shellKindFromDb(*v).value_or(LocalShellKind::Default);
        }
        if (auto v = m_settings->get("startup_behavior")) {
            a.openLocalShellAtStartup = *v != "none";
            a.restoreWorkspaceAtStartup = *v == "restore-workspace";
        }
        return a;
    });
}

Status SessionManager::updateApplicationSettings(const ApplicationSettings& a) {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        if (!m_profiles->get(a.defaultProfileId)) {
            return makeError(ErrorCode::NotFound, "The selected default terminal profile does not exist.");
        }
        if (a.defaultLocalShell == LocalShellKind::Custom) {
            return makeError(ErrorCode::Validation, "The default local shell must be one of the discovered shells.");
        }
        const Timestamp t = m_clock();
        m_settings->set("default_profile_id", a.defaultProfileId, t);
        m_settings->set("default_local_shell", toDb(a.defaultLocalShell), t);
        m_settings->set("startup_behavior",
                        a.restoreWorkspaceAtStartup ? "restore-workspace" : (a.openLocalShellAtStartup ? "local-shell" : "none"), t);
        tx.commit();
        return Status();
    });
    if (status.ok()) {
        notify(Change::Kind::Settings);
    }
    return status;
}

// ----------------------------------------------------------- workspace state

Result<std::optional<std::string>> SessionManager::loadWorkspaceState() {
    return guarded([&]() -> Result<std::optional<std::string>> { return m_workspaceState->load(); });
}

Status SessionManager::saveWorkspaceState(const std::string& json) {
    return guarded([&]() -> Status {
        Transaction tx(*m_db, storage::Durability::Relaxed);  // written while somebody types
        m_workspaceState->save(json, m_clock());
        tx.commit();
        return Status();
    });
}

Status SessionManager::clearWorkspaceState() {
    return guarded([&]() -> Status {
        Transaction tx(*m_db);
        m_workspaceState->clear();
        tx.commit();
        return Status();
    });
}

// -------------------------------------------------------------- credentials
//
// Lifecycle (docs/security/credentials.md): a secret is created only through setSecret() (typed by the user,
// handed straight to the credential store); it is read only by loadSecret() at connection time and travels to
// the SSH layer as a SecureString that is wiped after use; it is replaced by another setSecret(), detached by
// clearSecret(), and deleted from the store when the last session referencing it is deleted or its role changes.

Status SessionManager::setSecret(const Id& sessionId, const st::security::SecureString& secret) {
    if (secret.empty()) {
        return makeError(ErrorCode::Validation, "The secret is empty.");
    }
    std::string ref;
    bool created = false;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto s = m_sessions->get(sessionId);
        if (!s) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        const auto kind = credentialKindFor(*s);
        if (!kind) {
            return makeError(ErrorCode::Validation, "This session's authentication method does not use a stored password or passphrase.");
        }
        if (s->credentialSetId) {
            return makeError(ErrorCode::Validation, "This session uses a credential set; change the password there.");
        }
        if (s->credentialRef && m_credentialRecords->get(*s->credentialRef)) {
            ref = *s->credentialRef;
            m_credentialRecords->setKind(ref, *kind);
        } else {
            ref = newId();
            created = true;
            m_credentialRecords->insert({ref, *kind, m_clock()});
            m_sessions->setCredentialRef(sessionId, ref);
        }
        tx.commit();
        return Status();
    });
    if (!status.ok()) {
        return status;
    }
    const auto stored = storeStored(ref, secret);
    if (stored != CredentialStatus::Ok) {
        ST_ERROR(kLog, "storing the secret for session {} failed: {}", sessionId, st::security::toString(stored));
        if (created) {  // compensate: do not leave a reference to a secret that was never stored
            (void)guarded([&]() -> Status {
                Transaction tx(*m_db);
                m_sessions->setCredentialRef(sessionId, std::nullopt);
                m_credentialRecords->remove(ref);
                tx.commit();
                return Status();
            });
        }
        return makeError(ErrorCode::Credential, std::string("The Windows credential store refused the secret (") + st::security::toString(stored) + ").");
    }
    ST_INFO(kLog, "stored a secret for session {} (credential {})", sessionId, ref);
    notify(Change::Kind::Sessions);
    return Status();
}

Status SessionManager::clearSecret(const Id& sessionId) {
    std::optional<std::string> erase;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto s = m_sessions->get(sessionId);
        if (!s) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        if (!s->credentialRef) {
            return Status();
        }
        m_sessions->setCredentialRef(sessionId, std::nullopt);
        erase = releaseCredentialIfUnused(s->credentialRef);
        tx.commit();
        return Status();
    });
    if (erase) {
        eraseSecret(*erase);
    }
    if (status.ok()) {
        ST_INFO(kLog, "cleared the stored secret of session {}", sessionId);
        notify(Change::Kind::Sessions);
    }
    return status;
}

Result<SecretState> SessionManager::secretState(const Id& sessionId) {
    return guarded([&]() -> Result<SecretState> {
        auto s = m_sessions->get(sessionId);
        if (!s) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        if (!credentialKindFor(*s)) {
            return SecretState::NotApplicable;
        }
        auto ref = s->credentialRef;
        if (s->credentialSetId) {
            const auto set = m_sets->get(*s->credentialSetId);
            ref = set && credentialKindFor(*s) == std::optional<CredentialKind>(set->kind) ? set->credentialRef : std::nullopt;
        }
        return stateOf(ref);
    });
}

Result<LoadedSecret> SessionManager::loadSecret(const Id& sessionId) {
    return guarded([&]() -> Result<LoadedSecret> {
        auto s = m_sessions->get(sessionId);
        if (!s) {
            return makeError(ErrorCode::NotFound, "The session no longer exists.");
        }
        LoadedSecret out;
        if (!credentialKindFor(*s)) {
            out.state = SecretState::NotApplicable;
            return out;
        }
        auto ref = s->credentialRef;
        if (s->credentialSetId) {
            // The set's secret, if it is of the kind this session's authentication needs; "always ask" has none.
            const auto set = m_sets->get(*s->credentialSetId);
            ref = set && credentialKindFor(*s) == std::optional<CredentialKind>(set->kind) ? set->credentialRef : std::nullopt;
        }
        if (!ref) {
            out.state = SecretState::None;
            return out;
        }
        auto loaded = loadStored(*ref);
        switch (loaded.status) {
            case CredentialStatus::Ok:
                out.secret = std::move(loaded.secret);
                out.state = SecretState::Present;
                break;
            case CredentialStatus::NotFound:
                out.state = SecretState::Missing;
                ST_WARN(kLog, "session {} references credential {} that is not in the credential store", sessionId, *ref);
                break;
            default:
                out.state = SecretState::StoreUnavailable;
                ST_WARN(kLog, "the credential store could not be read for session {}: {}", sessionId, st::security::toString(loaded.status));
                break;
        }
        return out;
    });
}

Result<ReconcileReport> SessionManager::reconcileCredentials() {
    ReconcileReport report;
    std::vector<std::string> orphanRefs;
    auto db = guarded([&]() -> Status {
        Transaction tx(*m_db);
        for (const auto& record : m_credentialRecords->all()) {
            const bool held = std::find(m_heldRefs.begin(), m_heldRefs.end(), record.ref) != m_heldRefs.end();  // undo may need it
            if (!held && m_sessions->countReferencing(record.ref) == 0) {
                m_credentialRecords->remove(record.ref);
                orphanRefs.push_back(record.ref);
                ++report.orphanRecordsRemoved;
            }
        }
        tx.commit();
        return Status();
    });
    if (!db.ok()) {
        return db.error();
    }
    for (const auto& ref : orphanRefs) {
        eraseSecret(ref);
    }
    const auto list = m_credentials->listAccounts(m_service);
    if (list.status != CredentialStatus::Ok) {
        report.storeAvailable = false;
        return report;
    }
    auto known = guarded([&]() -> Result<std::set<std::string>> {
        std::set<std::string> refs;
        for (const auto& r : m_credentialRecords->all()) {
            refs.insert(r.ref);
        }
        return refs;
    });
    if (!known.ok()) {
        return known.error();
    }
    const std::set<std::string> stored = storedRefs().value_or(std::set<std::string>{});
    if (auto sets = listCredentialSets(); sets.ok()) {
        for (const auto& set : sets.value()) {
            if (set.credentialRef && !stored.contains(*set.credentialRef)) report.setsWithMissingSecret.push_back(set.id);
        }
    }
    // Only names that carry the id of this database. Until 1.0 every unknown one was removed, also the secrets of another
    // copy of SecureTerminal with a data folder of its own (Phase 15).
    const std::string mine = m_identity + "/";
    for (const auto& account : list.accounts) {
        if (m_identity.empty() || account.rfind(mine, 0) != 0) continue;
        const std::string ref = account.substr(mine.size());
        if (isValidId(ref) && !known.value().contains(ref)) {
            eraseSecret(ref);
            ++report.orphanSecretsRemoved;
        }
    }
    auto sessions = listSessions();
    if (sessions.ok()) {
        for (const auto& s : sessions.value()) {
            if (s.credentialRef && !stored.contains(*s.credentialRef)) {
                report.sessionsWithMissingSecret.push_back(s.id);
            }
        }
    }
    ST_INFO(kLog, "credential reconciliation: {} unused references, {} unreferenced secrets removed, {} sessions with a missing secret",
            report.orphanRecordsRemoved, report.orphanSecretsRemoved, report.sessionsWithMissingSecret.size());
    return report;
}

}  // namespace st::sessions

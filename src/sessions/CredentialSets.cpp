// Credential sets, the default session, and editing several sessions as one step (Phase 15, schema v14;
// docs/sessions/session-manager.md).
#include <algorithm>
#include <set>

#include "common/Logger.h"
#include "security/CredentialStore.h"
#include "sessions/ManagerInternal.h"
#include "sessions/Portability.h"
#include "sessions/Repositories.h"
#include "sessions/SessionManager.h"
#include "sessions/Validation.h"
#include "ssh/SshConfig.h"

namespace st::sessions {

using st::security::CredentialStatus;
using storage::ErrorKind;
using storage::Statement;
using storage::StorageError;
using storage::Transaction;

namespace {

constexpr const char* kLog = "sessions";
constexpr const char* kSetColumns = "SELECT id, name, username, kind, always_ask, credential_ref, created_at, modified_at FROM credential_sets ";

Error problem(ErrorCode code, std::string message) { return Error{code, std::move(message), {}}; }

std::string trimmedText(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? std::string() : s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

CredentialSet setRow(Statement& s) {
    CredentialSet c;
    c.id = s.columnText(0);
    c.name = s.columnText(1);
    c.username = s.columnText(2);
    const auto kind = credentialKindFromDb(s.columnText(3));
    if (!kind) throw StorageError(ErrorKind::Corrupt, "the database contains an unknown credential kind value");
    c.kind = *kind;
    c.alwaysAsk = s.columnBool(4);
    c.credentialRef = s.columnOptionalText(5);
    c.createdAt = s.columnInt64(6);
    c.modifiedAt = s.columnInt64(7);
    return c;
}

std::optional<Error> check(CredentialSet& set) {
    set.name = trimmedText(set.name);
    set.username = trimmedText(set.username);
    if (set.name.empty() || set.name.size() > 255) return problem(ErrorCode::Validation, "A credential set needs a name of 1 to 255 characters.");
    if (std::any_of(set.name.begin(), set.name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; })) return problem(ErrorCode::Validation, "The name contains control characters.");
    if (!set.username.empty() && !st::ssh::isValidUserName(set.username)) return problem(ErrorCode::Validation, "Invalid user name.");
    return std::nullopt;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- repository

std::vector<CredentialSet> CredentialSetRepository::loadAll() {
    std::vector<CredentialSet> out;
    Statement s = m_db.prepare(std::string(kSetColumns) + "ORDER BY name COLLATE NOCASE");
    while (s.step()) out.push_back(setRow(s));
    return out;
}

std::optional<CredentialSet> CredentialSetRepository::get(const Id& id) {
    Statement s = m_db.prepare(std::string(kSetColumns) + "WHERE id = ?1");
    s.bind(1, id);
    return s.step() ? std::optional(setRow(s)) : std::nullopt;
}

void CredentialSetRepository::insert(const CredentialSet& c) {
    Statement s = m_db.prepare("INSERT INTO credential_sets(id, name, username, kind, always_ask, credential_ref, created_at, modified_at) "
                               "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)");
    s.bind(1, c.id).bind(2, c.name).bind(3, c.username).bind(4, toDb(c.kind)).bind(5, c.alwaysAsk).bind(6, c.credentialRef).bind(7, c.createdAt).bind(8, c.modifiedAt);
    s.run();
}

void CredentialSetRepository::update(const CredentialSet& c) {
    Statement s = m_db.prepare("UPDATE credential_sets SET name = ?2, username = ?3, kind = ?4, always_ask = ?5, credential_ref = ?6, modified_at = ?7 WHERE id = ?1");
    s.bind(1, c.id).bind(2, c.name).bind(3, c.username).bind(4, toDb(c.kind)).bind(5, c.alwaysAsk).bind(6, c.credentialRef).bind(7, c.modifiedAt);
    s.run();
}

bool CredentialSetRepository::remove(const Id& id) {
    Statement s = m_db.prepare("DELETE FROM credential_sets WHERE id = ?1");
    s.bind(1, id);
    s.run();
    return m_db.changes() == 1;
}

std::optional<std::string> CredentialSetRepository::defaultSession() {
    Statement s = m_db.prepare("SELECT json FROM session_defaults WHERE id = 1");
    return s.step() ? std::optional(s.columnText(0)) : std::nullopt;
}

void CredentialSetRepository::setDefaultSession(const std::optional<std::string>& json, Timestamp when) {
    if (!json) {
        m_db.prepare("DELETE FROM session_defaults").run();
        return;
    }
    Statement s = m_db.prepare("INSERT INTO session_defaults(id, json, modified_at) VALUES (1, ?1, ?2) "
                               "ON CONFLICT(id) DO UPDATE SET json = excluded.json, modified_at = excluded.modified_at");
    s.bind(1, *json).bind(2, when);
    s.run();
}

// -------------------------------------------------------------------------------------------- default session

Result<SavedSession> SessionManager::defaultSession() {
    return guarded([&]() -> Result<SavedSession> {
        const auto json = m_sets->defaultSession();
        if (!json) return SavedSession{};
        std::string why;
        auto values = parseSessionTemplate(*json, &why);
        if (!values) {
            ST_WARN(kLog, "the default session cannot be read ({}); built-in values are used", why);
            return SavedSession{};
        }
        // What it refers to may be gone.
        if (values->profileId && !m_profiles->get(*values->profileId)) values->profileId.reset();
        if (values->credentialSetId && !m_sets->get(*values->credentialSetId)) values->credentialSetId.reset();
        return std::move(*values);
    });
}

Status SessionManager::setDefaultSession(const SavedSession& values) {
    // The checks a session goes through, with stand-ins for what only a real session has.
    for (const Protocol p : {Protocol::Ssh, Protocol::Telnet, Protocol::RawTcp, Protocol::Serial, Protocol::LocalShell}) {
        SavedSession s = values;
        s.protocol = p;
        s.name = "default";
        for (std::string* host : {&s.ssh.host, &s.telnet.host, &s.raw.host}) {
            if (host->empty()) *host = "host";
        }
        if (s.ssh.username.empty()) s.ssh.username = "user";
        if (s.ssh.auth == SshAuthMethod::PublicKey && s.ssh.privateKeyPath.empty()) s.ssh.privateKeyPath = "key";
        if (s.raw.port == 0) s.raw.port = 1;
        if (s.serial.port.empty()) s.serial.port = "COM1";
        for (const auto& issue : validate(s, m_validation)) {
            if (issue.severity == Issue::Severity::Error) return Error{ErrorCode::Validation, issue.message, {issue}};
        }
    }
    const std::string json = sessionTemplateJson(values);
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        m_sets->setDefaultSession(json, m_clock());
        tx.commit();
        return Status();
    });
    if (status.ok()) notify(Change::Kind::Settings);
    return status;
}

Status SessionManager::clearDefaultSession() {
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        m_sets->setDefaultSession(std::nullopt, 0);
        tx.commit();
        return Status();
    });
    if (status.ok()) notify(Change::Kind::Settings);
    return status;
}

// -------------------------------------------------------------------------------------------- credential sets

Result<std::vector<CredentialSet>> SessionManager::listCredentialSets() {
    return guarded([&]() -> Result<std::vector<CredentialSet>> { return m_sets->loadAll(); });
}

Result<CredentialSet> SessionManager::getCredentialSet(const Id& id) {
    return guarded([&]() -> Result<CredentialSet> {
        auto set = m_sets->get(id);
        if (!set) return problem(ErrorCode::NotFound, "The credential set no longer exists.");
        return std::move(*set);
    });
}

Result<CredentialSet> SessionManager::createCredentialSet(CredentialSet set) {
    if (auto p = check(set)) return std::move(*p);
    auto result = guarded([&]() -> Result<CredentialSet> {
        Transaction tx(*m_db);
        for (const auto& other : m_sets->loadAll()) {
            if (equalNoCase(other.name, set.name)) return problem(ErrorCode::Duplicate, "A credential set named '" + other.name + "' already exists.");
        }
        set.id = newId();
        set.credentialRef.reset();  // a secret is attached only through setCredentialSetSecret()
        set.createdAt = set.modifiedAt = m_clock();
        m_sets->insert(set);
        tx.commit();
        ST_INFO(kLog, "created credential set {}", set.id);
        return set;
    });
    if (result.ok()) notify(Change::Kind::CredentialSets);
    return result;
}

Result<CredentialSet> SessionManager::updateCredentialSet(CredentialSet set) {
    if (auto p = check(set)) return std::move(*p);
    std::optional<std::string> erase;
    auto result = guarded([&]() -> Result<CredentialSet> {
        Transaction tx(*m_db);
        const auto old = m_sets->get(set.id);
        if (!old) return problem(ErrorCode::NotFound, "The credential set no longer exists.");
        for (const auto& other : m_sets->loadAll()) {
            if (other.id != set.id && equalNoCase(other.name, set.name)) return problem(ErrorCode::Duplicate, "A credential set named '" + other.name + "' already exists.");
        }
        set.createdAt = old->createdAt;
        set.modifiedAt = m_clock();
        set.credentialRef = old->credentialRef;
        if (set.alwaysAsk || set.kind != old->kind) set.credentialRef.reset();  // never keep what must not be stored or has another role
        m_sets->update(set);
        if (old->credentialRef && old->credentialRef != set.credentialRef) erase = releaseCredentialIfUnused(old->credentialRef);
        tx.commit();
        ST_INFO(kLog, "updated credential set {}", set.id);
        return set;
    });
    if (erase) eraseSecret(*erase);
    if (result.ok()) notify(Change::Kind::CredentialSets);
    return result;
}

Status SessionManager::deleteCredentialSet(const Id& id) {
    std::optional<std::string> erase;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        const auto set = m_sets->get(id);
        if (!set) return problem(ErrorCode::NotFound, "The credential set no longer exists.");
        for (auto s : m_sessions->loadAll()) {
            if (s.credentialSetId != std::optional(id)) continue;
            s.credentialSetId.reset();
            s.modifiedAt = m_clock();
            m_sessions->update(s);
        }
        m_sets->remove(id);
        erase = releaseCredentialIfUnused(set->credentialRef);
        tx.commit();
        ST_INFO(kLog, "deleted credential set {}", id);
        return Status();
    });
    if (erase) eraseSecret(*erase);
    if (status.ok()) {
        notify(Change::Kind::CredentialSets);
        notify(Change::Kind::Sessions);
    }
    return status;
}

Result<std::vector<SavedSession>> SessionManager::sessionsUsing(const Id& credentialSetId) {
    return guarded([&]() -> Result<std::vector<SavedSession>> {
        auto all = m_sessions->loadAll();
        std::erase_if(all, [&](const SavedSession& s) { return s.credentialSetId != std::optional(credentialSetId); });
        return all;
    });
}

// The database reference is committed first; when the store then refuses the secret, `compensate` takes it back.
Status SessionManager::storeSecret(const std::string& ref, const st::security::SecureString& secret, const std::function<void()>& compensate) {
    const auto stored = m_credentials->store(keyFor(ref), secret);
    if (stored == CredentialStatus::Ok) return Status();
    ST_ERROR(kLog, "storing a secret (credential {}) failed: {}", ref, st::security::toString(stored));
    if (compensate) compensate();
    return problem(ErrorCode::Credential, std::string("The Windows credential store refused the secret (") + st::security::toString(stored) + ").");
}

Status SessionManager::setCredentialSetSecret(const Id& id, const st::security::SecureString& secret) {
    if (secret.empty()) return problem(ErrorCode::Validation, "The secret is empty.");
    std::string ref;
    bool created = false;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto set = m_sets->get(id);
        if (!set) return problem(ErrorCode::NotFound, "The credential set no longer exists.");
        if (set->alwaysAsk) return problem(ErrorCode::Validation, "This credential set always asks: nothing is stored.");
        if (set->credentialRef && m_credentialRecords->get(*set->credentialRef)) {
            ref = *set->credentialRef;
        } else {
            ref = newId();
            created = true;
            m_credentialRecords->insert({ref, set->kind, m_clock()});
            set->credentialRef = ref;
            set->modifiedAt = m_clock();
            m_sets->update(*set);
        }
        tx.commit();
        return Status();
    });
    if (!status.ok()) return status;
    status = storeSecret(ref, secret, [&] {
        if (!created) return;
        (void)guarded([&]() -> Status {  // do not leave a reference to a secret that was never stored
            Transaction tx(*m_db);
            if (auto set = m_sets->get(id)) {
                set->credentialRef.reset();
                m_sets->update(*set);
            }
            m_credentialRecords->remove(ref);
            tx.commit();
            return Status();
        });
    });
    if (status.ok()) {
        ST_INFO(kLog, "stored the secret of credential set {} (credential {})", id, ref);
        notify(Change::Kind::CredentialSets);
    }
    return status;
}

Status SessionManager::clearCredentialSetSecret(const Id& id) {
    std::optional<std::string> erase;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto set = m_sets->get(id);
        if (!set) return problem(ErrorCode::NotFound, "The credential set no longer exists.");
        if (!set->credentialRef) return Status();
        const auto old = set->credentialRef;
        set->credentialRef.reset();
        set->modifiedAt = m_clock();
        m_sets->update(*set);
        erase = releaseCredentialIfUnused(old);
        tx.commit();
        return Status();
    });
    if (erase) eraseSecret(*erase);
    if (status.ok()) notify(Change::Kind::CredentialSets);
    return status;
}

Result<SecretState> SessionManager::credentialSetSecretState(const Id& id) {
    return guarded([&]() -> Result<SecretState> {
        const auto set = m_sets->get(id);
        if (!set) return problem(ErrorCode::NotFound, "The credential set no longer exists.");
        if (set->alwaysAsk) return SecretState::NotApplicable;
        if (!set->credentialRef) return SecretState::None;
        const auto list = m_credentials->listAccounts(m_service);
        if (list.status != CredentialStatus::Ok) return SecretState::StoreUnavailable;
        return std::find(list.accounts.begin(), list.accounts.end(), *set->credentialRef) != list.accounts.end() ? SecretState::Present : SecretState::Missing;
    });
}

void SessionManager::resolveCredentialSet(SavedSession& session) {
    if (!session.credentialSetId || session.protocol != Protocol::Ssh) return;
    const auto set = getCredentialSet(*session.credentialSetId);
    if (set.ok() && !set.value().username.empty()) session.ssh.username = set.value().username;
}

// ---------------------------------------------------------------------------------------- several sessions at once

void SessionManager::dropUndo() {
    m_undo.clear();
    const std::vector<std::string> refs = std::exchange(m_heldRefs, {});
    for (const auto& ref : refs) {
        std::optional<std::string> erase;
        (void)guarded([&]() -> Status {
            Transaction tx(*m_db);
            erase = releaseCredentialIfUnused(ref);
            tx.commit();
            return Status();
        });
        if (erase) eraseSecret(*erase);
    }
}

Status SessionManager::updateSessions(std::vector<SavedSession> edited) {
    if (edited.empty()) return Status();
    for (auto& s : edited) {
        s.name = trimmedText(s.name);
        for (const auto& issue : validate(s, m_validation)) {
            if (issue.severity == Issue::Severity::Error) return Error{ErrorCode::Validation, "\"" + s.name + "\": " + issue.message, {issue}};
        }
    }
    std::vector<Undo> undo;
    std::vector<std::string> held;
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        const Timestamp now = m_clock();
        for (auto& s : edited) {
            const auto existing = m_sessions->get(s.id);
            if (!existing) return problem(ErrorCode::NotFound, "\"" + s.name + "\" no longer exists.");
            s.createdAt = existing->createdAt;
            s.lastUsedAt = existing->lastUsedAt;
            s.sortOrder = existing->sortOrder;
            s.modifiedAt = std::max(now, existing->modifiedAt + 1);  // undo recognises our own write by this value
            settleCredentials(s, *existing);
            takeUserFromSet(s);
            if (auto p = checkReferences(s, s.id)) {
                p->message = "\"" + s.name + "\": " + p->message;
                return std::move(*p);
            }
            m_sessions->update(s);
            if (existing->credentialRef && existing->credentialRef != s.credentialRef) held.push_back(*existing->credentialRef);
            undo.push_back({*existing, s.modifiedAt});
        }
        tx.commit();
        ST_INFO(kLog, "changed {} sessions in one step", edited.size());
        return Status();
    });
    if (!status.ok()) return status;
    dropUndo();  // only the last step can be undone; secrets that only the one before needed go now
    m_undo = std::move(undo);
    m_heldRefs = std::move(held);
    notify(Change::Kind::Sessions);
    return status;
}

Status SessionManager::undoUpdateSessions() {
    if (m_undo.empty()) return problem(ErrorCode::NotFound, "There is nothing to undo.");
    auto status = guarded([&]() -> Status {
        Transaction tx(*m_db);
        std::string changed;
        for (const auto& u : m_undo) {
            const auto now = m_sessions->get(u.before.id);
            if (now && now->modifiedAt == u.writtenAt) continue;
            changed += (changed.empty() ? "\"" : ", \"") + u.before.name + "\"";
        }
        if (!changed.empty()) return problem(ErrorCode::InUse, "Not undone: " + changed + " changed or deleted since.");
        for (auto& u : m_undo) {
            SavedSession s = u.before;
            const auto now = m_sessions->get(s.id);
            s.lastUsedAt = now->lastUsedAt;
            s.modifiedAt = std::max(m_clock(), now->modifiedAt + 1);
            if (s.folderId && !m_folders->get(*s.folderId)) s.folderId = now->folderId;
            if (s.profileId && !m_profiles->get(*s.profileId)) s.profileId.reset();
            if (s.credentialSetId && !m_sets->get(*s.credentialSetId)) s.credentialSetId.reset();
            if (s.credentialRef && !m_credentialRecords->get(*s.credentialRef)) s.credentialRef.reset();
            m_sessions->update(s);
        }
        tx.commit();
        ST_INFO(kLog, "undid the change of {} sessions", m_undo.size());
        return Status();
    });
    if (!status.ok()) return status;
    dropUndo();  // the secrets are in use again, so nothing is erased
    notify(Change::Kind::Sessions);
    return status;
}

}  // namespace st::sessions

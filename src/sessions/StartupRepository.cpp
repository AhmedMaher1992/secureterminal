// Named snapshots, the auto-start list and recent Quick Connect targets (Phase 15, schema v13).
#include <algorithm>

#include "common/Logger.h"
#include "sessions/ManagerInternal.h"
#include "sessions/Repositories.h"
#include "sessions/SessionManager.h"

namespace st::sessions {

using storage::ErrorKind;
using storage::Statement;
using storage::StorageError;
using storage::Transaction;

namespace {

constexpr const char* kLog = "sessions";
constexpr const char* kSnapshotColumns = "SELECT id, name, json, created_at, modified_at FROM workspace_snapshots ";

StoredSnapshot snapshotRow(Statement& s) {
    return {s.columnText(0), s.columnText(1), s.columnText(2), s.columnInt64(3), s.columnInt64(4)};
}

std::string trimmedName(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

Error problem(ErrorCode code, std::string message) { return Error{code, std::move(message), {}}; }

}  // namespace

// ---------------------------------------------------------------------------------------------- repository

std::vector<StoredSnapshot> StartupRepository::snapshots() {
    std::vector<StoredSnapshot> out;
    Statement s = m_db.prepare(std::string(kSnapshotColumns) + "ORDER BY name COLLATE NOCASE");
    while (s.step()) out.push_back(snapshotRow(s));
    return out;
}

std::optional<StoredSnapshot> StartupRepository::snapshot(const Id& id) {
    Statement s = m_db.prepare(std::string(kSnapshotColumns) + "WHERE id = ?1");
    s.bind(1, id);
    return s.step() ? std::optional(snapshotRow(s)) : std::nullopt;
}

void StartupRepository::insertSnapshot(const StoredSnapshot& x) {
    Statement s = m_db.prepare("INSERT INTO workspace_snapshots(id, name, json, created_at, modified_at) VALUES (?1, ?2, ?3, ?4, ?5)");
    s.bind(1, x.id).bind(2, x.name).bind(3, x.json).bind(4, x.createdAt).bind(5, x.modifiedAt);
    s.run();
}

void StartupRepository::updateSnapshot(const StoredSnapshot& x) {
    Statement s = m_db.prepare("UPDATE workspace_snapshots SET name = ?2, json = ?3, modified_at = ?4 WHERE id = ?1");
    s.bind(1, x.id).bind(2, x.name).bind(3, x.json).bind(4, x.modifiedAt);
    s.run();
}

bool StartupRepository::removeSnapshot(const Id& id) {
    Statement s = m_db.prepare("DELETE FROM workspace_snapshots WHERE id = ?1");
    s.bind(1, id);
    s.run();
    return m_db.changes() == 1;
}

std::vector<AutoStartItem> StartupRepository::autoStart() {
    std::vector<AutoStartItem> out;
    Statement s = m_db.prepare("SELECT session_id, folder_id, snapshot_id FROM auto_start ORDER BY position");
    while (s.step()) {
        if (const auto id = s.columnOptionalText(0)) out.push_back({AutoStartItem::Kind::Session, *id});
        else if (const auto folder = s.columnOptionalText(1)) out.push_back({AutoStartItem::Kind::Folder, *folder});
        else if (const auto snapshot = s.columnOptionalText(2)) out.push_back({AutoStartItem::Kind::Snapshot, *snapshot});
    }
    return out;
}

void StartupRepository::setAutoStart(const std::vector<AutoStartItem>& items) {
    m_db.prepare("DELETE FROM auto_start").run();
    Statement s = m_db.prepare("INSERT INTO auto_start(position, session_id, folder_id, snapshot_id) VALUES (?1, ?2, ?3, ?4)");
    int position = 0;
    for (const auto& item : items) {
        const auto when = [&](AutoStartItem::Kind k) { return item.kind == k ? std::optional<std::string>(item.id) : std::nullopt; };
        s.reset();
        s.bind(1, position++).bind(2, when(AutoStartItem::Kind::Session)).bind(3, when(AutoStartItem::Kind::Folder)).bind(4, when(AutoStartItem::Kind::Snapshot));
        s.run();
    }
}

std::vector<RecentTarget> StartupRepository::recentTargets() {
    std::vector<RecentTarget> out;
    Statement s = m_db.prepare("SELECT protocol, host, port, username, last_used_at FROM recent_targets ORDER BY last_used_at DESC, host, port, username");
    while (s.step()) {
        const auto protocol = protocolFromDb(s.columnText(0));
        if (!protocol) throw StorageError(ErrorKind::Corrupt, "the database contains an unknown protocol value");
        out.push_back({*protocol, s.columnText(1), s.columnInt(2), s.columnText(3), s.columnInt64(4)});
    }
    return out;
}

void StartupRepository::touchRecentTarget(const RecentTarget& t) {
    Statement s = m_db.prepare("INSERT INTO recent_targets(protocol, host, port, username, last_used_at) VALUES (?1, ?2, ?3, ?4, ?5) "
                               "ON CONFLICT(protocol, host, port, username) DO UPDATE SET last_used_at = excluded.last_used_at");
    s.bind(1, toDb(t.protocol)).bind(2, t.host).bind(3, t.port).bind(4, t.username).bind(5, t.lastUsedAt);
    s.run();
    Statement cut = m_db.prepare("DELETE FROM recent_targets WHERE (protocol, host, port, username) NOT IN "
                                 "(SELECT protocol, host, port, username FROM recent_targets ORDER BY last_used_at DESC LIMIT ?1)");
    cut.bind(1, kMaxRecentTargets);
    cut.run();
}

void StartupRepository::clearRecentTargets() { m_db.prepare("DELETE FROM recent_targets").run(); }

// ------------------------------------------------------------------------------------------------- manager

Result<std::vector<StoredSnapshot>> SessionManager::listSnapshots() {
    return guarded([&]() -> Result<std::vector<StoredSnapshot>> { return m_startup->snapshots(); });
}

Result<StoredSnapshot> SessionManager::getSnapshot(const Id& id) {
    return guarded([&]() -> Result<StoredSnapshot> {
        auto s = m_startup->snapshot(id);
        if (!s) return problem(ErrorCode::NotFound, "The snapshot no longer exists.");
        return std::move(*s);
    });
}

Result<StoredSnapshot> SessionManager::saveSnapshot(const std::string& rawName, const std::string& json, bool replace) {
    const std::string name = trimmedName(rawName);
    if (name.empty() || name.size() > 255) return problem(ErrorCode::Validation, "A snapshot needs a name of 1 to 255 characters.");
    if (json.empty() || json.size() > kMaxSnapshotBytes) return problem(ErrorCode::Validation, "The snapshot is empty or too large.");
    auto result = guarded([&]() -> Result<StoredSnapshot> {
        Transaction tx(*m_db);
        StoredSnapshot s;
        s.name = name;
        s.json = json;
        s.modifiedAt = m_clock();
        for (auto& old : m_startup->snapshots()) {
            if (!equalNoCase(old.name, name)) continue;
            if (!replace) return problem(ErrorCode::Duplicate, "A snapshot named '" + old.name + "' already exists.");
            s.id = old.id;
            s.createdAt = old.createdAt;
            m_startup->updateSnapshot(s);
        }
        if (s.id.empty()) {
            s.id = newId();
            s.createdAt = s.modifiedAt;
            m_startup->insertSnapshot(s);
        }
        tx.commit();
        ST_INFO(kLog, "saved snapshot {} ({} bytes)", s.id, s.json.size());
        return s;
    });
    if (result.ok()) notify(Change::Kind::Snapshots);
    return result;
}

Status SessionManager::renameSnapshot(const Id& id, const std::string& rawName) {
    const std::string name = trimmedName(rawName);
    if (name.empty() || name.size() > 255) return problem(ErrorCode::Validation, "A snapshot needs a name of 1 to 255 characters.");
    auto result = guarded([&]() -> Status {
        Transaction tx(*m_db);
        auto s = m_startup->snapshot(id);
        if (!s) return problem(ErrorCode::NotFound, "The snapshot no longer exists.");
        for (const auto& other : m_startup->snapshots()) {
            if (other.id != id && equalNoCase(other.name, name)) return problem(ErrorCode::Duplicate, "A snapshot named '" + other.name + "' already exists.");
        }
        s->name = name;
        s->modifiedAt = m_clock();
        m_startup->updateSnapshot(*s);
        tx.commit();
        return Status();
    });
    if (result.ok()) notify(Change::Kind::Snapshots);
    return result;
}

Status SessionManager::deleteSnapshot(const Id& id) {
    auto result = guarded([&]() -> Status {
        Transaction tx(*m_db);
        if (!m_startup->removeSnapshot(id)) return problem(ErrorCode::NotFound, "The snapshot no longer exists.");
        tx.commit();
        ST_INFO(kLog, "deleted snapshot {}", id);
        return Status();
    });
    if (result.ok()) notify(Change::Kind::Snapshots);
    return result;
}

Result<std::vector<AutoStartItem>> SessionManager::autoStart() {
    return guarded([&]() -> Result<std::vector<AutoStartItem>> { return m_startup->autoStart(); });
}

Status SessionManager::setAutoStart(const std::vector<AutoStartItem>& items) {
    int snapshots = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        snapshots += items[i].kind == AutoStartItem::Kind::Snapshot ? 1 : 0;
        if (std::find(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(i), items[i]) != items.begin() + static_cast<std::ptrdiff_t>(i)) {
            return problem(ErrorCode::Duplicate, "Something is in the list twice.");
        }
    }
    if (snapshots > 1) return problem(ErrorCode::Validation, "Only one snapshot can be opened at start.");
    auto result = guarded([&]() -> Status {
        Transaction tx(*m_db);
        for (const auto& item : items) {
            const bool exists = item.kind == AutoStartItem::Kind::Session  ? m_sessions->get(item.id).has_value()
                                : item.kind == AutoStartItem::Kind::Folder ? m_folders->get(item.id).has_value()
                                                                           : m_startup->snapshot(item.id).has_value();
            if (!exists) return problem(ErrorCode::NotFound, "Something in the list no longer exists.");
        }
        m_startup->setAutoStart(items);
        tx.commit();
        ST_INFO(kLog, "{} item(s) open at start", items.size());
        return Status();
    });
    if (result.ok()) notify(Change::Kind::AutoStart);
    return result;
}

Result<std::vector<RecentTarget>> SessionManager::recentTargets() {
    return guarded([&]() -> Result<std::vector<RecentTarget>> { return m_startup->recentTargets(); });
}

Status SessionManager::recordRecentTarget(RecentTarget target) {
    if (target.protocol != Protocol::Ssh) target.username.clear();
    if ((target.protocol != Protocol::Ssh && target.protocol != Protocol::Telnet && target.protocol != Protocol::RawTcp) || target.host.empty() ||
        target.host.size() > 255 || target.username.size() > 255 || target.port < 1 || target.port > 65535) {
        return problem(ErrorCode::Validation, "Not a network target.");
    }
    target.lastUsedAt = m_clock();
    auto result = guarded([&]() -> Status {
        Transaction tx(*m_db, storage::Durability::Relaxed);  // written while a session connects
        m_startup->touchRecentTarget(target);
        tx.commit();
        return Status();
    });
    if (result.ok()) notify(Change::Kind::Recent);
    return result;
}

Status SessionManager::clearRecentTargets() {
    auto result = guarded([&]() -> Status {
        Transaction tx(*m_db);
        m_startup->clearRecentTargets();
        tx.commit();
        return Status();
    });
    if (result.ok()) notify(Change::Kind::Recent);
    return result;
}

}  // namespace st::sessions

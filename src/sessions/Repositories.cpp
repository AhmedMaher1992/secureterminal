#include "sessions/Repositories.h"

namespace st::sessions {

using storage::ErrorKind;
using storage::Statement;
using storage::StorageError;

namespace {

Folder readFolder(Statement& s) {
    Folder f;
    f.id = s.columnText(0);
    f.name = s.columnText(1);
    f.parentId = s.columnOptionalText(2);
    f.sortOrder = s.columnInt64(3);
    f.createdAt = s.columnInt64(4);
    f.modifiedAt = s.columnInt64(5);
    return f;
}

TerminalProfile readProfile(Statement& s) {
    TerminalProfile p;
    p.id = s.columnText(0);
    p.name = s.columnText(1);
    p.fontFamily = s.columnText(2);
    p.fontPointSize = s.columnDouble(3);
    p.scrollbackLines = s.columnInt64(4);
    p.copyOnSelect = s.columnBool(5);
    const auto scheme = schemeFromDb(s.columnText(6));
    if (!scheme) {
        throw StorageError(ErrorKind::Corrupt, "the database contains an unknown color scheme");
    }
    p.colorScheme = *scheme;
    p.createdAt = s.columnInt64(7);
    p.modifiedAt = s.columnInt64(8);
    p.customPalette = s.columnText(9);
    const auto shape = cursorShapeFromDb(s.columnText(10));
    const auto bell = bellFromDb(s.columnText(12));
    const auto format = logFormatFromDb(s.columnText(15));
    if (!shape || !bell || !format) {
        throw StorageError(ErrorKind::Corrupt, "the database contains an unknown terminal profile setting");
    }
    p.cursorShape = *shape;
    p.cursorBlink = s.columnBool(11);
    p.bell = *bell;
    p.terminalType = s.columnText(13);
    p.logAutoStart = s.columnBool(14);
    p.logFormat = *format;
    p.logTimestamps = s.columnBool(16);
    p.logDirectory = s.columnText(17);
    p.logFileTemplate = s.columnText(18);
    p.linksEnabled = s.columnBool(19);
    return p;
}

constexpr const char* kFolderColumns = "id, name, parent_id, sort_order, created_at, modified_at";
constexpr const char* kProfileColumns =
    "id, name, font_family, font_point_size, scrollback_lines, copy_on_select, color_scheme, created_at, modified_at, "
    "custom_palette, cursor_shape, cursor_blink, bell_mode, terminal_type, log_auto_start, log_format, log_timestamps, "
    "log_directory, log_file_template, links_enabled";

void loadHighlights(storage::Database& db, TerminalProfile& p);
void saveHighlights(storage::Database& db, const TerminalProfile& p);

}  // namespace

// ------------------------------------------------------------------ folders

std::vector<Folder> FolderRepository::loadAll() {
    std::vector<Folder> out;
    Statement s = m_db.prepare(std::string("SELECT ") + kFolderColumns + " FROM folders ORDER BY sort_order, name COLLATE NOCASE, id");
    while (s.step()) {
        out.push_back(readFolder(s));
    }
    return out;
}

std::optional<Folder> FolderRepository::get(const Id& id) {
    Statement s = m_db.prepare(std::string("SELECT ") + kFolderColumns + " FROM folders WHERE id = ?1");
    s.bind(1, id);
    return s.step() ? std::optional<Folder>(readFolder(s)) : std::nullopt;
}

void FolderRepository::insert(const Folder& f) {
    Statement s = m_db.prepare("INSERT INTO folders(id, name, parent_id, sort_order, created_at, modified_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
    s.bind(1, f.id).bind(2, f.name).bind(3, f.parentId).bind(4, f.sortOrder).bind(5, f.createdAt).bind(6, f.modifiedAt);
    s.run();
}

void FolderRepository::update(const Folder& f) {
    Statement s = m_db.prepare("UPDATE folders SET name = ?2, parent_id = ?3, sort_order = ?4, modified_at = ?5 WHERE id = ?1");
    s.bind(1, f.id).bind(2, f.name).bind(3, f.parentId).bind(4, f.sortOrder).bind(5, f.modifiedAt);
    s.run();
    if (m_db.changes() != 1) {
        throw StorageError(ErrorKind::Misuse, "the folder to update does not exist");
    }
}

bool FolderRepository::remove(const Id& id) {
    Statement s = m_db.prepare("DELETE FROM folders WHERE id = ?1");
    s.bind(1, id);
    s.run();
    return m_db.changes() == 1;
}

std::int64_t FolderRepository::nextSortOrder(const std::optional<Id>& parent) {
    Statement s = m_db.prepare("SELECT COALESCE(MAX(sort_order), -1) + 1 FROM folders WHERE COALESCE(parent_id, '') = COALESCE(?1, '')");
    s.bind(1, parent);
    return s.step() ? s.columnInt64(0) : 0;
}

bool FolderRepository::nameExists(const std::optional<Id>& parent, const std::string& name, const std::optional<Id>& excluding) {
    Statement s = m_db.prepare(
        "SELECT 1 FROM folders WHERE COALESCE(parent_id, '') = COALESCE(?1, '') AND name = ?2 COLLATE NOCASE AND id <> COALESCE(?3, '')");
    s.bind(1, parent).bind(2, name).bind(3, excluding);
    return s.step();
}

std::vector<Id> FolderRepository::childIds(const Id& id) {
    std::vector<Id> out;
    Statement s = m_db.prepare("SELECT id FROM folders WHERE parent_id = ?1 ORDER BY sort_order, name COLLATE NOCASE");
    s.bind(1, id);
    while (s.step()) {
        out.push_back(s.columnText(0));
    }
    return out;
}

std::vector<std::pair<Id, int>> FolderRepository::subtreeDeepestFirst(const Id& id) {
    std::vector<std::pair<Id, int>> out;
    Statement s = m_db.prepare(
        "WITH RECURSIVE sub(id, depth) AS (SELECT id, 0 FROM folders WHERE id = ?1 "
        "UNION ALL SELECT f.id, sub.depth + 1 FROM folders f JOIN sub ON f.parent_id = sub.id) "
        "SELECT id, depth FROM sub ORDER BY depth DESC");
    s.bind(1, id);
    while (s.step()) {
        out.emplace_back(s.columnText(0), s.columnInt(1));
    }
    return out;
}

// ----------------------------------------------------------------- profiles

std::vector<TerminalProfile> ProfileRepository::loadAll() {
    std::vector<TerminalProfile> out;
    Statement s = m_db.prepare(std::string("SELECT ") + kProfileColumns + " FROM terminal_profiles ORDER BY name COLLATE NOCASE, id");
    while (s.step()) {
        out.push_back(readProfile(s));
    }
    for (auto& p : out) {
        loadHighlights(m_db, p);
    }
    return out;
}

std::optional<TerminalProfile> ProfileRepository::get(const Id& id) {
    Statement s = m_db.prepare(std::string("SELECT ") + kProfileColumns + " FROM terminal_profiles WHERE id = ?1");
    s.bind(1, id);
    if (!s.step()) {
        return std::nullopt;
    }
    TerminalProfile p = readProfile(s);
    s.reset();
    loadHighlights(m_db, p);
    return p;
}

namespace {
// Binds the Phase 8b profile settings to ?10..?19 (shared by insert and update).
void bindProfileOptions(Statement& s, const TerminalProfile& p) {
    s.bind(10, p.customPalette).bind(11, toDb(p.cursorShape)).bind(12, p.cursorBlink).bind(13, toDb(p.bell)).bind(14, p.terminalType);
    s.bind(15, p.logAutoStart).bind(16, toDb(p.logFormat)).bind(17, p.logTimestamps).bind(18, p.logDirectory).bind(19, p.logFileTemplate);
    s.bind(20, p.linksEnabled);
}

void saveHighlights(storage::Database& db, const TerminalProfile& p) {
    Statement d = db.prepare("DELETE FROM highlight_rules WHERE profile_id = ?1");
    d.bind(1, p.id);
    d.run();
    Statement s = db.prepare("INSERT INTO highlight_rules(profile_id, position, pattern, is_regex, case_sensitive, color, bold, underline, "
                             "enabled) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)");
    int position = 0;
    for (const auto& r : p.highlights) {
        s.reset();
        s.bind(1, p.id).bind(2, position++).bind(3, r.pattern).bind(4, r.regex).bind(5, r.caseSensitive);
        s.bind(6, static_cast<std::int64_t>(r.color & 0xFFFFFF)).bind(7, r.bold).bind(8, r.underline).bind(9, r.enabled);
        s.run();
    }
}

void loadHighlights(storage::Database& db, TerminalProfile& p) {
    Statement s = db.prepare("SELECT pattern, is_regex, case_sensitive, color, bold, underline, enabled FROM highlight_rules "
                             "WHERE profile_id = ?1 ORDER BY position");
    s.bind(1, p.id);
    while (s.step()) {
        HighlightRule r;
        r.pattern = s.columnText(0);
        r.regex = s.columnBool(1);
        r.caseSensitive = s.columnBool(2);
        r.color = static_cast<std::uint32_t>(s.columnInt64(3));
        r.bold = s.columnBool(4);
        r.underline = s.columnBool(5);
        r.enabled = s.columnBool(6);
        p.highlights.push_back(std::move(r));
    }
}
}  // namespace

void ProfileRepository::insert(const TerminalProfile& p) {
    Statement s = m_db.prepare(
        "INSERT INTO terminal_profiles(id, name, font_family, font_point_size, scrollback_lines, copy_on_select, color_scheme, created_at, "
        "modified_at, custom_palette, cursor_shape, cursor_blink, bell_mode, terminal_type, log_auto_start, log_format, log_timestamps, "
        "log_directory, log_file_template, links_enabled) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20)");
    s.bind(1, p.id).bind(2, p.name).bind(3, p.fontFamily).bind(4, p.fontPointSize).bind(5, p.scrollbackLines).bind(6, p.copyOnSelect);
    s.bind(7, toDb(p.colorScheme)).bind(8, p.createdAt).bind(9, p.modifiedAt);
    bindProfileOptions(s, p);
    s.run();
    saveHighlights(m_db, p);
}

void ProfileRepository::update(const TerminalProfile& p) {
    Statement s = m_db.prepare(
        "UPDATE terminal_profiles SET name = ?2, font_family = ?3, font_point_size = ?4, scrollback_lines = ?5, copy_on_select = ?6, "
        "color_scheme = ?7, modified_at = ?9, custom_palette = ?10, cursor_shape = ?11, cursor_blink = ?12, bell_mode = ?13, "
        "terminal_type = ?14, log_auto_start = ?15, log_format = ?16, log_timestamps = ?17, log_directory = ?18, "
        "log_file_template = ?19, links_enabled = ?20 WHERE id = ?1");
    s.bind(1, p.id).bind(2, p.name).bind(3, p.fontFamily).bind(4, p.fontPointSize).bind(5, p.scrollbackLines).bind(6, p.copyOnSelect);
    s.bind(7, toDb(p.colorScheme)).bind(9, p.modifiedAt);
    bindProfileOptions(s, p);
    s.run();
    if (m_db.changes() != 1) {
        throw StorageError(ErrorKind::Misuse, "the profile to update does not exist");
    }
    saveHighlights(m_db, p);
}

bool ProfileRepository::remove(const Id& id) {
    Statement s = m_db.prepare("DELETE FROM terminal_profiles WHERE id = ?1");
    s.bind(1, id);
    s.run();
    return m_db.changes() == 1;
}

bool ProfileRepository::nameExists(const std::string& name, const std::optional<Id>& excluding) {
    Statement s = m_db.prepare("SELECT 1 FROM terminal_profiles WHERE name = ?1 COLLATE NOCASE AND id <> COALESCE(?2, '')");
    s.bind(1, name).bind(2, excluding);
    return s.step();
}

// ----------------------------------------------------------------- settings

std::optional<std::string> SettingsRepository::get(const std::string& key) {
    Statement s = m_db.prepare("SELECT value FROM application_settings WHERE key = ?1");
    s.bind(1, key);
    return s.step() ? std::optional<std::string>(s.columnText(0)) : std::nullopt;
}

void SettingsRepository::set(const std::string& key, const std::string& value, Timestamp when) {
    Statement s = m_db.prepare(
        "INSERT INTO application_settings(key, value, modified_at) VALUES (?1, ?2, ?3) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value, modified_at = excluded.modified_at");
    s.bind(1, key).bind(2, value).bind(3, when);
    s.run();
}

bool SettingsRepository::remove(const std::string& key) {
    Statement s = m_db.prepare("DELETE FROM application_settings WHERE key = ?1");
    s.bind(1, key);
    s.run();
    return m_db.changes() == 1;
}

// ---------------------------------------------------------- workspace state

std::optional<std::string> WorkspaceStateRepository::load() {
    Statement s = m_db.prepare("SELECT json FROM workspace_state WHERE id = 1");
    return s.step() ? std::optional<std::string>(s.columnText(0)) : std::nullopt;
}

void WorkspaceStateRepository::save(const std::string& json, Timestamp when) {
    Statement s = m_db.prepare(
        "INSERT INTO workspace_state(id, json, saved_at) VALUES (1, ?1, ?2) "
        "ON CONFLICT(id) DO UPDATE SET json = excluded.json, saved_at = excluded.saved_at");
    s.bind(1, json).bind(2, when);
    s.run();
}

void WorkspaceStateRepository::clear() {
    Statement s = m_db.prepare("DELETE FROM workspace_state");
    s.run();
}

// -------------------------------------------------------------- credentials

void CredentialRepository::insert(const CredentialRecord& r) {
    Statement s = m_db.prepare("INSERT INTO credentials(ref, kind, created_at) VALUES (?1, ?2, ?3)");
    s.bind(1, r.ref).bind(2, toDb(r.kind)).bind(3, r.createdAt);
    s.run();
}

bool CredentialRepository::remove(const std::string& ref) {
    Statement s = m_db.prepare("DELETE FROM credentials WHERE ref = ?1");
    s.bind(1, ref);
    s.run();
    return m_db.changes() == 1;
}

std::optional<CredentialRecord> CredentialRepository::get(const std::string& ref) {
    Statement s = m_db.prepare("SELECT ref, kind, created_at FROM credentials WHERE ref = ?1");
    s.bind(1, ref);
    if (!s.step()) {
        return std::nullopt;
    }
    const auto kind = credentialKindFromDb(s.columnText(1));
    if (!kind) {
        throw StorageError(ErrorKind::Corrupt, "the database contains an unknown credential kind");
    }
    return CredentialRecord{s.columnText(0), *kind, s.columnInt64(2)};
}

std::vector<CredentialRecord> CredentialRepository::all() {
    std::vector<CredentialRecord> out;
    Statement s = m_db.prepare("SELECT ref, kind, created_at FROM credentials ORDER BY created_at, ref");
    while (s.step()) {
        const auto kind = credentialKindFromDb(s.columnText(1));
        if (!kind) {
            throw StorageError(ErrorKind::Corrupt, "the database contains an unknown credential kind");
        }
        out.push_back({s.columnText(0), *kind, s.columnInt64(2)});
    }
    return out;
}

void CredentialRepository::setKind(const std::string& ref, CredentialKind kind) {
    Statement s = m_db.prepare("UPDATE credentials SET kind = ?2 WHERE ref = ?1");
    s.bind(1, ref).bind(2, toDb(kind));
    s.run();
}

}  // namespace st::sessions

#include "sessions/Schema.h"

#include <chrono>

#include "sessions/Model.h"

namespace st::sessions {

namespace {

// Version 1: the complete initial schema.
//
// Design notes (see docs/storage/schema.md):
//  * Identity is a UUID text key. SQLite row ids are never used as application identity.
//  * Foreign keys are enforced. Deleting a folder that still has contents is RESTRICTed so the application
//    layer must decide explicitly (move or delete contents); deleting a profile or credential reference only
//    detaches sessions (SET NULL); a session owns its protocol rows (CASCADE).
//  * Names are unique per parent, case-insensitively (NOCASE folds ASCII only). The root is NULL, which a plain
//    UNIQUE constraint would treat as distinct, hence the COALESCE() expression indexes.
//  * Each protocol keeps its settings in its own 1:1 table so future features (forwarding rules, jump hosts, SFTP
//    options, reconnect policy) add tables by migration instead of widening a blob.
//  * No secret is stored. `credentials` only records that a secret with this opaque reference exists in the
//    operating system's credential store, and what role it plays.
void applyV1(storage::Database& db) {
    db.exec(R"sql(
CREATE TABLE folders (
    id          TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name        TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    parent_id   TEXT REFERENCES folders(id) ON DELETE RESTRICT,
    sort_order  INTEGER NOT NULL DEFAULT 0,
    created_at  INTEGER NOT NULL,
    modified_at INTEGER NOT NULL,
    CHECK (parent_id IS NULL OR parent_id <> id)
) WITHOUT ROWID;
CREATE INDEX idx_folders_parent ON folders(parent_id);
CREATE UNIQUE INDEX uq_folders_parent_name ON folders(COALESCE(parent_id, ''), name COLLATE NOCASE);

CREATE TRIGGER trg_folders_no_cycle BEFORE UPDATE OF parent_id ON folders
WHEN NEW.parent_id IS NOT NULL
BEGIN
    SELECT RAISE(ABORT, 'folder cycle')
    WHERE EXISTS (
        WITH RECURSIVE ancestors(id) AS (
            SELECT NEW.parent_id
            UNION ALL
            SELECT f.parent_id FROM folders f JOIN ancestors a ON f.id = a.id WHERE f.parent_id IS NOT NULL
        )
        SELECT 1 FROM ancestors WHERE id = NEW.id
    );
END;

CREATE TABLE terminal_profiles (
    id               TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name             TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    font_family      TEXT NOT NULL DEFAULT '',
    font_point_size  REAL NOT NULL DEFAULT 11.0 CHECK (font_point_size BETWEEN 4.0 AND 96.0),
    scrollback_lines INTEGER NOT NULL DEFAULT 100000 CHECK (scrollback_lines BETWEEN 0 AND 10000000),
    copy_on_select   INTEGER NOT NULL DEFAULT 0 CHECK (copy_on_select IN (0, 1)),
    color_scheme     TEXT NOT NULL DEFAULT 'dark' CHECK (color_scheme IN ('dark', 'light')),
    created_at       INTEGER NOT NULL,
    modified_at      INTEGER NOT NULL
) WITHOUT ROWID;
CREATE UNIQUE INDEX uq_profiles_name ON terminal_profiles(name COLLATE NOCASE);

CREATE TABLE credentials (
    ref        TEXT PRIMARY KEY NOT NULL CHECK (length(ref) = 36),
    kind       TEXT NOT NULL CHECK (kind IN ('password', 'passphrase')),
    created_at INTEGER NOT NULL
) WITHOUT ROWID;

CREATE TABLE sessions (
    id             TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name           TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    folder_id      TEXT REFERENCES folders(id) ON DELETE RESTRICT,
    protocol       TEXT NOT NULL CHECK (protocol IN ('local', 'ssh')),
    description    TEXT NOT NULL DEFAULT '',
    profile_id     TEXT REFERENCES terminal_profiles(id) ON DELETE SET NULL,
    enabled        INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),
    sort_order     INTEGER NOT NULL DEFAULT 0,
    credential_ref TEXT REFERENCES credentials(ref) ON DELETE SET NULL,
    created_at     INTEGER NOT NULL,
    modified_at    INTEGER NOT NULL,
    last_used_at   INTEGER
) WITHOUT ROWID;
CREATE INDEX idx_sessions_folder ON sessions(folder_id);
CREATE INDEX idx_sessions_modified ON sessions(modified_at);
CREATE INDEX idx_sessions_last_used ON sessions(last_used_at);
CREATE INDEX idx_sessions_credential ON sessions(credential_ref);
CREATE INDEX idx_sessions_profile ON sessions(profile_id);
CREATE UNIQUE INDEX uq_sessions_folder_name ON sessions(COALESCE(folder_id, ''), name COLLATE NOCASE);

CREATE TABLE ssh_settings (
    session_id           TEXT PRIMARY KEY NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    host                 TEXT NOT NULL CHECK (length(host) BETWEEN 1 AND 253),
    port                 INTEGER NOT NULL CHECK (port BETWEEN 1 AND 65535),
    username             TEXT NOT NULL CHECK (length(username) BETWEEN 1 AND 255),
    auth_method          TEXT NOT NULL CHECK (auth_method IN ('automatic', 'password', 'publickey', 'keyboard-interactive', 'agent')),
    private_key_path     TEXT NOT NULL DEFAULT '',
    host_key_policy      TEXT NOT NULL CHECK (host_key_policy IN ('ask', 'accept-new', 'strict')),
    terminal_type        TEXT NOT NULL CHECK (length(terminal_type) BETWEEN 1 AND 64),
    connect_timeout_s    INTEGER NOT NULL CHECK (connect_timeout_s BETWEEN 1 AND 600),
    keepalive_enabled    INTEGER NOT NULL CHECK (keepalive_enabled IN (0, 1)),
    keepalive_interval_s INTEGER NOT NULL CHECK (keepalive_interval_s BETWEEN 1 AND 86400),
    keepalive_count_max  INTEGER NOT NULL CHECK (keepalive_count_max BETWEEN 1 AND 100)
) WITHOUT ROWID;

CREATE TABLE local_settings (
    session_id        TEXT PRIMARY KEY NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    shell_kind        TEXT NOT NULL CHECK (shell_kind IN ('default', 'cmd', 'powershell', 'pwsh', 'custom')),
    executable        TEXT NOT NULL DEFAULT '',
    working_dir_mode  TEXT NOT NULL CHECK (working_dir_mode IN ('home', 'configured', 'inherit')),
    working_directory TEXT NOT NULL DEFAULT ''
) WITHOUT ROWID;

CREATE TABLE session_environment (
    session_id TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    position   INTEGER NOT NULL,
    name       TEXT NOT NULL CHECK (length(name) > 0),
    value      TEXT,
    PRIMARY KEY (session_id, position)
) WITHOUT ROWID;

CREATE TABLE application_settings (
    key         TEXT PRIMARY KEY NOT NULL,
    value       TEXT NOT NULL,
    modified_at INTEGER NOT NULL
) WITHOUT ROWID;
)sql");

    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    storage::Statement profile = db.prepare(
        "INSERT INTO terminal_profiles(id, name, created_at, modified_at) VALUES (?1, 'Default', ?2, ?2)");
    profile.bind(1, kDefaultProfileId).bind(2, static_cast<std::int64_t>(now));
    profile.run();
    storage::Statement setting = db.prepare("INSERT INTO application_settings(key, value, modified_at) VALUES ('default_profile_id', ?1, ?2)");
    setting.bind(1, kDefaultProfileId).bind(2, static_cast<std::int64_t>(now));
    setting.run();
}

// Version 2: the workspace layout snapshot (Phase 5). One row, opaque versioned JSON owned by the workspace
// layer; it holds saved-session ids and layout only, never secrets, scrollback or live state.
void applyV2(storage::Database& db) {
    db.exec(R"sql(
CREATE TABLE workspace_state (
    id       INTEGER PRIMARY KEY CHECK (id = 1),
    json     TEXT NOT NULL,
    saved_at INTEGER NOT NULL
);
)sql");
}

// Version 3: where the SFTP browser starts for an SSH session (an absolute remote path; empty = the login directory).
void applyV3(storage::Database& db) {
    db.exec("ALTER TABLE ssh_settings ADD COLUMN sftp_start_path TEXT NOT NULL DEFAULT '' CHECK (length(sftp_start_path) <= 4096)");
}

// Version 4: port forwarding rules and jump-host chains (Phase 7). Configuration only: no sockets, channels, runtime state,
// passwords or key material. Credentials stay opaque references into the credential store.
void applyV4(storage::Database& db) {
    db.exec(R"sql(
ALTER TABLE ssh_settings ADD COLUMN forwarding_autostart INTEGER NOT NULL DEFAULT 0 CHECK (forwarding_autostart IN (0, 1));

CREATE TABLE forwarding_rules (
    id                 TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    session_id         TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    name               TEXT NOT NULL DEFAULT '' CHECK (length(name) <= 200),
    kind               TEXT NOT NULL CHECK (kind IN ('local', 'remote', 'dynamic')),
    bind_address       TEXT NOT NULL DEFAULT '127.0.0.1' CHECK (length(bind_address) <= 64),
    bind_port          INTEGER NOT NULL CHECK (bind_port BETWEEN 0 AND 65535),
    dest_host          TEXT NOT NULL DEFAULT '' CHECK (length(dest_host) <= 253),
    dest_port          INTEGER NOT NULL DEFAULT 0 CHECK (dest_port BETWEEN 0 AND 65535),
    enabled            INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),
    allow_external_bind INTEGER NOT NULL DEFAULT 0 CHECK (allow_external_bind IN (0, 1)),
    sort_order         INTEGER NOT NULL DEFAULT 0,
    created_at         INTEGER NOT NULL,
    modified_at        INTEGER NOT NULL
) WITHOUT ROWID;
CREATE INDEX idx_forwarding_session ON forwarding_rules(session_id, sort_order);

CREATE TABLE jump_hops (
    session_id       TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    position         INTEGER NOT NULL CHECK (position BETWEEN 0 AND 7),
    host             TEXT NOT NULL CHECK (length(host) BETWEEN 1 AND 253),
    port             INTEGER NOT NULL CHECK (port BETWEEN 1 AND 65535),
    username         TEXT NOT NULL DEFAULT '' CHECK (length(username) <= 255),
    auth_methods     TEXT NOT NULL DEFAULT '' CHECK (length(auth_methods) <= 4096),
    saved_session_id TEXT REFERENCES sessions(id) ON DELETE SET NULL,
    credential_ref   TEXT REFERENCES credentials(ref) ON DELETE SET NULL,
    PRIMARY KEY (session_id, position)
) WITHOUT ROWID;
CREATE INDEX idx_jump_hops_saved ON jump_hops(saved_session_id);
)sql");
}

// Version 5: persisted favorite flag. Recent sessions continue to derive from last_used_at.
void applyV5(storage::Database& db) {
    db.exec("ALTER TABLE sessions ADD COLUMN favorite INTEGER NOT NULL DEFAULT 0 CHECK (favorite IN (0, 1))");
    db.exec("CREATE INDEX idx_sessions_favorite ON sessions(favorite, last_used_at)");
}

// Version 6: richer terminal profiles (Phase 8b). SQLite cannot widen a CHECK constraint, so the table is rebuilt.
// Inside the migration transaction foreign keys stay enforced, which makes DROP TABLE run an implicit DELETE that
// sets sessions.profile_id to NULL (ON DELETE SET NULL). The assignments are saved first and put back afterwards.
// Phase 9: reconnect policy. Existing sessions keep today's behaviour (off).
void applyV7(storage::Database& db) {
    db.exec(R"sql(
ALTER TABLE ssh_settings ADD COLUMN reconnect_mode TEXT NOT NULL DEFAULT 'off' CHECK (reconnect_mode IN ('off', 'ask', 'automatic'));
ALTER TABLE ssh_settings ADD COLUMN reconnect_max_attempts INTEGER NOT NULL DEFAULT 8 CHECK (reconnect_max_attempts BETWEEN 1 AND 100);
)sql");
}

// Phase 9: agent forwarding is an explicit per-session opt-in; every existing session starts without it.
void applyV8(storage::Database& db) {
    db.exec("ALTER TABLE ssh_settings ADD COLUMN forward_agent INTEGER NOT NULL DEFAULT 0 CHECK (forward_agent IN (0, 1))");
}

// Phase 9 part 4. Logon actions reference the session's saved secret instead of holding one: a 'secret' step has no
// text (CHECK). Highlight rules belong to a profile; links can be switched off per profile.
void applyV9(storage::Database& db) {
    db.exec(R"sql(
ALTER TABLE ssh_settings ADD COLUMN startup_command TEXT NOT NULL DEFAULT '' CHECK (length(startup_command) <= 4096);
CREATE TABLE logon_actions (
    session_id   TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    position     INTEGER NOT NULL CHECK (position BETWEEN 0 AND 31),
    expect       TEXT NOT NULL DEFAULT '' CHECK (length(expect) <= 512),
    is_regex     INTEGER NOT NULL DEFAULT 0 CHECK (is_regex IN (0, 1)),
    timeout_ms   INTEGER NOT NULL DEFAULT 10000 CHECK (timeout_ms BETWEEN 100 AND 600000),
    send_kind    TEXT NOT NULL DEFAULT 'text' CHECK (send_kind IN ('text', 'secret')),
    send_text    TEXT NOT NULL DEFAULT '' CHECK (length(send_text) <= 1024),
    append_enter INTEGER NOT NULL DEFAULT 1 CHECK (append_enter IN (0, 1)),
    CHECK (send_kind = 'text' OR send_text = ''),
    PRIMARY KEY (session_id, position)
) WITHOUT ROWID;
CREATE TABLE highlight_rules (
    profile_id     TEXT NOT NULL REFERENCES terminal_profiles(id) ON DELETE CASCADE,
    position       INTEGER NOT NULL CHECK (position BETWEEN 0 AND 63),
    pattern        TEXT NOT NULL CHECK (length(pattern) BETWEEN 1 AND 512),
    is_regex       INTEGER NOT NULL DEFAULT 0 CHECK (is_regex IN (0, 1)),
    case_sensitive INTEGER NOT NULL DEFAULT 0 CHECK (case_sensitive IN (0, 1)),
    color          INTEGER NOT NULL CHECK (color BETWEEN 0 AND 16777215),
    bold           INTEGER NOT NULL DEFAULT 0 CHECK (bold IN (0, 1)),
    underline      INTEGER NOT NULL DEFAULT 0 CHECK (underline IN (0, 1)),
    enabled        INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),
    PRIMARY KEY (profile_id, position)
) WITHOUT ROWID;
ALTER TABLE terminal_profiles ADD COLUMN links_enabled INTEGER NOT NULL DEFAULT 1 CHECK (links_enabled IN (0, 1));
)sql");
}

// Phase 10: Telnet, serial and raw TCP sessions. The protocol CHECK of `sessions` is widened by rebuilding the table
// (with foreign keys off, see Migration::rebuildsReferencedTable; every child row keeps pointing at the same id), and
// each new protocol gets its own 1:1 settings table. Logon actions already key on the session, so all protocols share
// logon_actions.
void applyV10(storage::Database& db) {
    db.exec(R"sql(
CREATE TABLE sessions_v10 (
    id             TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name           TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    folder_id      TEXT REFERENCES folders(id) ON DELETE RESTRICT,
    protocol       TEXT NOT NULL CHECK (protocol IN ('local', 'ssh', 'telnet', 'serial', 'raw')),
    description    TEXT NOT NULL DEFAULT '',
    profile_id     TEXT REFERENCES terminal_profiles(id) ON DELETE SET NULL,
    enabled        INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),
    sort_order     INTEGER NOT NULL DEFAULT 0,
    credential_ref TEXT REFERENCES credentials(ref) ON DELETE SET NULL,
    created_at     INTEGER NOT NULL,
    modified_at    INTEGER NOT NULL,
    last_used_at   INTEGER,
    favorite       INTEGER NOT NULL DEFAULT 0 CHECK (favorite IN (0, 1))
) WITHOUT ROWID;
INSERT INTO sessions_v10(id, name, folder_id, protocol, description, profile_id, enabled, sort_order, credential_ref,
                         created_at, modified_at, last_used_at, favorite)
    SELECT id, name, folder_id, protocol, description, profile_id, enabled, sort_order, credential_ref,
           created_at, modified_at, last_used_at, favorite FROM sessions;
DROP TABLE sessions;
ALTER TABLE sessions_v10 RENAME TO sessions;
CREATE INDEX idx_sessions_folder ON sessions(folder_id);
CREATE INDEX idx_sessions_modified ON sessions(modified_at);
CREATE INDEX idx_sessions_last_used ON sessions(last_used_at);
CREATE INDEX idx_sessions_credential ON sessions(credential_ref);
CREATE INDEX idx_sessions_profile ON sessions(profile_id);
CREATE INDEX idx_sessions_favorite ON sessions(favorite, last_used_at);
CREATE UNIQUE INDEX uq_sessions_folder_name ON sessions(COALESCE(folder_id, ''), name COLLATE NOCASE);

CREATE TABLE telnet_settings (
    session_id             TEXT PRIMARY KEY NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    host                   TEXT NOT NULL CHECK (length(host) BETWEEN 1 AND 253),
    port                   INTEGER NOT NULL CHECK (port BETWEEN 1 AND 65535),
    terminal_type          TEXT NOT NULL CHECK (length(terminal_type) BETWEEN 1 AND 64),
    connect_timeout_s      INTEGER NOT NULL CHECK (connect_timeout_s BETWEEN 1 AND 600),
    reconnect_mode         TEXT NOT NULL DEFAULT 'off' CHECK (reconnect_mode IN ('off', 'ask', 'automatic')),
    reconnect_max_attempts INTEGER NOT NULL DEFAULT 8 CHECK (reconnect_max_attempts BETWEEN 1 AND 100)
) WITHOUT ROWID;

CREATE TABLE raw_settings (
    session_id             TEXT PRIMARY KEY NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    host                   TEXT NOT NULL CHECK (length(host) BETWEEN 1 AND 253),
    port                   INTEGER NOT NULL CHECK (port BETWEEN 1 AND 65535),
    connect_timeout_s      INTEGER NOT NULL CHECK (connect_timeout_s BETWEEN 1 AND 600),
    local_echo             INTEGER NOT NULL DEFAULT 0 CHECK (local_echo IN (0, 1)),
    send_newline           TEXT NOT NULL DEFAULT 'cr' CHECK (send_newline IN ('cr', 'crlf', 'lf')),
    receive_lf_as_crlf     INTEGER NOT NULL DEFAULT 0 CHECK (receive_lf_as_crlf IN (0, 1)),
    reconnect_mode         TEXT NOT NULL DEFAULT 'off' CHECK (reconnect_mode IN ('off', 'ask', 'automatic')),
    reconnect_max_attempts INTEGER NOT NULL DEFAULT 8 CHECK (reconnect_max_attempts BETWEEN 1 AND 100)
) WITHOUT ROWID;

CREATE TABLE serial_settings (
    session_id             TEXT PRIMARY KEY NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    port_name              TEXT NOT NULL CHECK (length(port_name) BETWEEN 1 AND 64),
    baud_rate              INTEGER NOT NULL CHECK (baud_rate BETWEEN 50 AND 4000000),
    data_bits              INTEGER NOT NULL CHECK (data_bits BETWEEN 5 AND 8),
    parity                 TEXT NOT NULL CHECK (parity IN ('none', 'odd', 'even', 'mark', 'space')),
    stop_bits              TEXT NOT NULL CHECK (stop_bits IN ('1', '1.5', '2')),
    flow_control           TEXT NOT NULL CHECK (flow_control IN ('none', 'rtscts', 'xonxoff')),
    dtr                    INTEGER NOT NULL DEFAULT 1 CHECK (dtr IN (0, 1)),
    rts                    INTEGER NOT NULL DEFAULT 1 CHECK (rts IN (0, 1)),
    local_echo             INTEGER NOT NULL DEFAULT 0 CHECK (local_echo IN (0, 1)),
    send_newline           TEXT NOT NULL DEFAULT 'cr' CHECK (send_newline IN ('cr', 'crlf', 'lf')),
    receive_lf_as_crlf     INTEGER NOT NULL DEFAULT 0 CHECK (receive_lf_as_crlf IN (0, 1)),
    reconnect_mode         TEXT NOT NULL DEFAULT 'off' CHECK (reconnect_mode IN ('off', 'ask', 'automatic')),
    reconnect_max_attempts INTEGER NOT NULL DEFAULT 8 CHECK (reconnect_max_attempts BETWEEN 1 AND 100)
) WITHOUT ROWID;
)sql");
}

void applyV6(storage::Database& db) {
    db.exec(R"sql(
CREATE TEMP TABLE v6_profile_refs AS SELECT id, profile_id FROM sessions WHERE profile_id IS NOT NULL;

CREATE TABLE terminal_profiles_v6 (
    id                TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name              TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    font_family       TEXT NOT NULL DEFAULT '',
    font_point_size   REAL NOT NULL DEFAULT 11.0 CHECK (font_point_size BETWEEN 4.0 AND 96.0),
    scrollback_lines  INTEGER NOT NULL DEFAULT 100000 CHECK (scrollback_lines BETWEEN 0 AND 10000000),
    copy_on_select    INTEGER NOT NULL DEFAULT 0 CHECK (copy_on_select IN (0, 1)),
    color_scheme      TEXT NOT NULL DEFAULT 'dark'
                      CHECK (color_scheme IN ('dark', 'light', 'solarized-dark', 'solarized-light', 'high-contrast', 'custom')),
    custom_palette    TEXT NOT NULL DEFAULT '' CHECK (length(custom_palette) <= 200),
    cursor_shape      TEXT NOT NULL DEFAULT 'block' CHECK (cursor_shape IN ('block', 'underline', 'bar')),
    cursor_blink      INTEGER NOT NULL DEFAULT 1 CHECK (cursor_blink IN (0, 1)),
    bell_mode         TEXT NOT NULL DEFAULT 'visual' CHECK (bell_mode IN ('none', 'visual', 'audible')),
    terminal_type     TEXT NOT NULL DEFAULT 'xterm-256color' CHECK (terminal_type IN ('xterm-256color', 'xterm', 'vt220', 'vt100')),
    log_auto_start    INTEGER NOT NULL DEFAULT 0 CHECK (log_auto_start IN (0, 1)),
    log_format        TEXT NOT NULL DEFAULT 'raw' CHECK (log_format IN ('raw', 'plain')),
    log_timestamps    INTEGER NOT NULL DEFAULT 0 CHECK (log_timestamps IN (0, 1)),
    log_directory     TEXT NOT NULL DEFAULT '' CHECK (length(log_directory) <= 1024),
    log_file_template TEXT NOT NULL DEFAULT '%S_%Y%M%D-%h%m%s.log' CHECK (length(log_file_template) BETWEEN 1 AND 255),
    created_at        INTEGER NOT NULL,
    modified_at       INTEGER NOT NULL
) WITHOUT ROWID;

INSERT INTO terminal_profiles_v6(id, name, font_family, font_point_size, scrollback_lines, copy_on_select, color_scheme,
                                 created_at, modified_at)
    SELECT id, name, font_family, font_point_size, scrollback_lines, copy_on_select, color_scheme, created_at, modified_at
    FROM terminal_profiles;

DROP TABLE terminal_profiles;
ALTER TABLE terminal_profiles_v6 RENAME TO terminal_profiles;
CREATE UNIQUE INDEX uq_profiles_name ON terminal_profiles(name COLLATE NOCASE);

UPDATE sessions SET profile_id = (SELECT r.profile_id FROM v6_profile_refs r WHERE r.id = sessions.id)
    WHERE id IN (SELECT id FROM v6_profile_refs);
DROP TABLE v6_profile_refs;
)sql");
}

// Version 11: macros and the button bar (Phase 10). Configuration only. A macro is an ordered list of steps from a
// fixed vocabulary; a credential step is a reference to the pane's own saved secret and can carry no text (CHECK).
// Buttons are global (no session) or belong to one saved session; deleting the session or the macro deletes the button.
void applyV11(storage::Database& db) {
    db.exec(R"sql(
CREATE TABLE macros (
    id          TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name        TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    description TEXT NOT NULL DEFAULT '' CHECK (length(description) <= 1024),
    created_at  INTEGER NOT NULL,
    modified_at INTEGER NOT NULL
) WITHOUT ROWID;
CREATE UNIQUE INDEX uq_macros_name ON macros(name COLLATE NOCASE);

CREATE TABLE macro_steps (
    macro_id     TEXT NOT NULL REFERENCES macros(id) ON DELETE CASCADE,
    position     INTEGER NOT NULL CHECK (position BETWEEN 0 AND 255),
    kind         TEXT NOT NULL CHECK (kind IN ('text', 'key', 'wait', 'pause', 'credential', 'stop')),
    text         TEXT NOT NULL DEFAULT '' CHECK (length(text) <= 4096),
    is_regex     INTEGER NOT NULL DEFAULT 0 CHECK (is_regex IN (0, 1)),
    timeout_ms   INTEGER NOT NULL DEFAULT 10000 CHECK (timeout_ms BETWEEN 0 AND 600000),
    append_enter INTEGER NOT NULL DEFAULT 0 CHECK (append_enter IN (0, 1)),
    CHECK (kind NOT IN ('credential', 'pause', 'stop') OR text = ''),
    PRIMARY KEY (macro_id, position)
) WITHOUT ROWID;

CREATE TABLE macro_buttons (
    id           TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    label        TEXT NOT NULL CHECK (length(label) BETWEEN 1 AND 64),
    session_id   TEXT REFERENCES sessions(id) ON DELETE CASCADE,
    action       TEXT NOT NULL CHECK (action IN ('macro', 'text')),
    macro_id     TEXT REFERENCES macros(id) ON DELETE CASCADE,
    send_text    TEXT NOT NULL DEFAULT '' CHECK (length(send_text) <= 4096),
    append_enter INTEGER NOT NULL DEFAULT 0 CHECK (append_enter IN (0, 1)),
    sort_order   INTEGER NOT NULL DEFAULT 0,
    created_at   INTEGER NOT NULL,
    modified_at  INTEGER NOT NULL,
    CHECK ((action = 'macro' AND macro_id IS NOT NULL AND send_text = '') OR (action = 'text' AND macro_id IS NULL))
) WITHOUT ROWID;
CREATE INDEX idx_macro_buttons_session ON macro_buttons(session_id);
CREATE INDEX idx_macro_buttons_macro ON macro_buttons(macro_id);
)sql");
}

// Version 12: an optional, named colour for the tabs of a session (Phase 15).
void applyV12(storage::Database& db) {
    db.exec("ALTER TABLE sessions ADD COLUMN tab_color TEXT NOT NULL DEFAULT '' "
            "CHECK (tab_color IN ('', 'red', 'orange', 'yellow', 'green', 'teal', 'blue', 'purple', 'grey'))");
}

// Version 13: named snapshots, what opens at start, recently used Quick Connect targets (Phase 15). Entries of auto_start
// are foreign keys: deleting a session, folder or snapshot removes its entry.
void applyV13(storage::Database& db) {
    db.exec(R"sql(
CREATE TABLE workspace_snapshots (
    id          TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name        TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    json        TEXT NOT NULL CHECK (length(json) BETWEEN 1 AND 1048576),
    created_at  INTEGER NOT NULL,
    modified_at INTEGER NOT NULL
);
CREATE UNIQUE INDEX uq_snapshots_name ON workspace_snapshots(name COLLATE NOCASE);

CREATE TABLE auto_start (
    position    INTEGER PRIMARY KEY CHECK (position >= 0),
    session_id  TEXT UNIQUE REFERENCES sessions(id) ON DELETE CASCADE,
    folder_id   TEXT UNIQUE REFERENCES folders(id) ON DELETE CASCADE,
    snapshot_id TEXT UNIQUE REFERENCES workspace_snapshots(id) ON DELETE CASCADE,
    CHECK ((session_id IS NOT NULL) + (folder_id IS NOT NULL) + (snapshot_id IS NOT NULL) = 1)
);

CREATE TABLE recent_targets (
    protocol     TEXT NOT NULL CHECK (protocol IN ('ssh', 'telnet', 'raw')),
    host         TEXT NOT NULL CHECK (length(host) BETWEEN 1 AND 255),
    port         INTEGER NOT NULL CHECK (port BETWEEN 1 AND 65535),
    username     TEXT NOT NULL DEFAULT '' CHECK (length(username) <= 255),
    last_used_at INTEGER NOT NULL,
    PRIMARY KEY (protocol, host, port, username)
) WITHOUT ROWID;
)sql");
}

// Version 14: credential sets and the default session (Phase 15). A set that always asks can hold no reference to a stored
// secret (CHECK). Deleting a set leaves its sessions without one; they ask for their password again.
void applyV14(storage::Database& db) {
    db.exec(R"sql(
CREATE TABLE credential_sets (
    id             TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name           TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    username       TEXT NOT NULL DEFAULT '' CHECK (length(username) <= 255),
    kind           TEXT NOT NULL CHECK (kind IN ('password', 'passphrase')),
    always_ask     INTEGER NOT NULL DEFAULT 0 CHECK (always_ask IN (0, 1)),
    credential_ref TEXT REFERENCES credentials(ref) ON DELETE SET NULL,
    created_at     INTEGER NOT NULL,
    modified_at    INTEGER NOT NULL,
    CHECK (always_ask = 0 OR credential_ref IS NULL)
) WITHOUT ROWID;
CREATE UNIQUE INDEX uq_credential_sets_name ON credential_sets(name COLLATE NOCASE);

ALTER TABLE sessions ADD COLUMN credential_set_id TEXT REFERENCES credential_sets(id) ON DELETE SET NULL;
CREATE INDEX idx_sessions_credential_set ON sessions(credential_set_id);

CREATE TABLE session_defaults (
    id          INTEGER PRIMARY KEY CHECK (id = 1),
    json        TEXT NOT NULL CHECK (length(json) BETWEEN 2 AND 1048576),
    modified_at INTEGER NOT NULL
);
)sql");
}

// Version 15: an id of this database. The names of its secrets in the credential store contain it, so that two databases of
// one Windows account (an installed and a portable copy) never clean up each other's secrets.
void applyV15(storage::Database& db) {
    db.exec("CREATE TABLE database_identity (id INTEGER PRIMARY KEY CHECK (id = 1), uuid TEXT NOT NULL CHECK (length(uuid) = 36))");
    storage::Statement s = db.prepare("INSERT INTO database_identity(id, uuid) VALUES (1, ?1)");
    s.bind(1, newId());
    s.run();
}

// Version 16: how fast generated input is sent to a session (Phase 16). The defaults change nothing.
void applyV16(storage::Database& db) {
    db.exec(R"sql(
ALTER TABLE sessions ADD COLUMN send_char_delay_ms INTEGER NOT NULL DEFAULT 0 CHECK (send_char_delay_ms BETWEEN 0 AND 1000);
ALTER TABLE sessions ADD COLUMN send_line_delay_ms INTEGER NOT NULL DEFAULT 0 CHECK (send_line_delay_ms BETWEEN 0 AND 60000);
ALTER TABLE sessions ADD COLUMN send_prompt TEXT NOT NULL DEFAULT '' CHECK (length(send_prompt) <= 255);
ALTER TABLE sessions ADD COLUMN send_prompt_regex INTEGER NOT NULL DEFAULT 0 CHECK (send_prompt_regex IN (0, 1));
ALTER TABLE sessions ADD COLUMN send_prompt_timeout_ms INTEGER NOT NULL DEFAULT 10000 CHECK (send_prompt_timeout_ms BETWEEN 100 AND 600000);
)sql");
}

// Version 17: buttons become commands in folders (Phase 16). Every button keeps its id, name, session, text, macro and place;
// all of them go into the folder "Button Bar". The macros are not touched.
void applyV17(storage::Database& db) {
    db.exec(R"sql(
CREATE TABLE command_folders (
    id          TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    name        TEXT NOT NULL CHECK (length(name) BETWEEN 1 AND 255),
    sort_order  INTEGER NOT NULL DEFAULT 0,
    created_at  INTEGER NOT NULL,
    modified_at INTEGER NOT NULL
) WITHOUT ROWID;
CREATE UNIQUE INDEX uq_command_folders_name ON command_folders(name COLLATE NOCASE);
INSERT INTO command_folders(id, name, sort_order, created_at, modified_at)
    VALUES ('00000000-0000-4000-8000-000000000002', 'Button Bar', 0, 0, 0);

CREATE TABLE commands (
    id           TEXT PRIMARY KEY NOT NULL CHECK (length(id) = 36),
    label        TEXT NOT NULL CHECK (length(label) BETWEEN 1 AND 255),
    folder_id    TEXT NOT NULL REFERENCES command_folders(id) ON DELETE CASCADE,
    session_id   TEXT REFERENCES sessions(id) ON DELETE CASCADE,
    action       TEXT NOT NULL CHECK (action IN ('macro', 'text')),
    macro_id     TEXT REFERENCES macros(id) ON DELETE CASCADE,
    send_text    TEXT NOT NULL DEFAULT '' CHECK (length(send_text) <= 4096),
    append_enter INTEGER NOT NULL DEFAULT 0 CHECK (append_enter IN (0, 1)),
    target       TEXT NOT NULL DEFAULT 'active' CHECK (target IN ('active', 'choose', 'window', 'all')),
    sort_order   INTEGER NOT NULL DEFAULT 0,
    created_at   INTEGER NOT NULL,
    modified_at  INTEGER NOT NULL,
    CHECK ((action = 'macro' AND macro_id IS NOT NULL AND send_text = '') OR (action = 'text' AND macro_id IS NULL))
) WITHOUT ROWID;
INSERT INTO commands(id, label, folder_id, session_id, action, macro_id, send_text, append_enter, sort_order, created_at, modified_at)
    SELECT id, label, '00000000-0000-4000-8000-000000000002', session_id, action, macro_id, send_text, append_enter, sort_order, created_at, modified_at
    FROM macro_buttons;
DROP TABLE macro_buttons;
CREATE INDEX idx_commands_folder ON commands(folder_id);
CREATE INDEX idx_commands_session ON commands(session_id);
CREATE INDEX idx_commands_macro ON commands(macro_id);
)sql");
}

}  // namespace

// Version 18: anti-idle (Phase 16). Off for every session there is.
void applyV18(storage::Database& db) {
    db.exec(R"sql(
ALTER TABLE sessions ADD COLUMN anti_idle_enabled INTEGER NOT NULL DEFAULT 0 CHECK (anti_idle_enabled IN (0, 1));
ALTER TABLE sessions ADD COLUMN anti_idle_seconds INTEGER NOT NULL DEFAULT 120 CHECK (anti_idle_seconds BETWEEN 10 AND 86400);
ALTER TABLE sessions ADD COLUMN anti_idle_text TEXT NOT NULL DEFAULT '\x20\b' CHECK (length(anti_idle_text) <= 255);
)sql");
}

const std::vector<storage::Migration>& sessionMigrations() {
    static const std::vector<storage::Migration> migrations = {
        {1, "initial schema: folders, sessions, profiles, credentials, settings", applyV1},
        {2, "workspace layout snapshot", applyV2},
        {3, "SFTP start directory per SSH session", applyV3},
        {4, "port forwarding rules and jump-host chains", applyV4},
        {5, "session favorites", applyV5},
        {6, "terminal profiles: cursor, bell, terminal type, colour schemes, logging defaults", applyV6},
        {7, "automatic reconnect policy per SSH session", applyV7},
        {8, "agent forwarding opt-in per SSH session", applyV8},
        {9, "SSH startup command, logon actions, keyword highlighting and links per profile", applyV9},
        {10, "Telnet, serial and raw TCP sessions", applyV10, true},
        {11, "macros and the button bar", applyV11},
        {12, "tab colour per session", applyV12},
        {13, "named snapshots, auto sessions and recent targets", applyV13},
        {14, "credential sets and the default session", applyV14},
        {15, "an id for this database's secrets", applyV15},
        {16, "how fast generated input is sent, per session", applyV16},
        {17, "commands in folders", applyV17},
        {18, "a text against being logged out, per session", applyV18},
    };
    return migrations;
}

}  // namespace st::sessions

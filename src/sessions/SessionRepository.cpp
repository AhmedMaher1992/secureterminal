#include <map>

#include "sessions/Repositories.h"

namespace st::sessions {

using storage::ErrorKind;
using storage::Statement;
using storage::StorageError;

namespace {

constexpr const char* kSelect =
    "SELECT s.id, s.name, s.folder_id, s.protocol, s.description, s.profile_id, s.enabled, s.sort_order, s.credential_ref, "
    "s.created_at, s.modified_at, s.last_used_at, "
    "h.host, h.port, h.username, h.auth_method, h.private_key_path, h.host_key_policy, h.terminal_type, h.connect_timeout_s, "
    "h.keepalive_enabled, h.keepalive_interval_s, h.keepalive_count_max, "
    "l.shell_kind, l.executable, l.working_dir_mode, l.working_directory, h.sftp_start_path, h.forwarding_autostart, s.favorite, "
    "h.reconnect_mode, h.reconnect_max_attempts, h.forward_agent, h.startup_command, "
    // 34.. Telnet
    "t.host, t.port, t.terminal_type, t.connect_timeout_s, t.reconnect_mode, t.reconnect_max_attempts, "
    // 40.. Raw TCP
    "r.host, r.port, r.connect_timeout_s, r.local_echo, r.send_newline, r.receive_lf_as_crlf, r.reconnect_mode, r.reconnect_max_attempts, "
    // 48.. Serial
    "c.port_name, c.baud_rate, c.data_bits, c.parity, c.stop_bits, c.flow_control, c.dtr, c.rts, c.local_echo, c.send_newline, "
    "c.receive_lf_as_crlf, c.reconnect_mode, c.reconnect_max_attempts, "
    // 61..
    "s.tab_color, s.credential_set_id, "
    // 63..
    "s.send_char_delay_ms, s.send_line_delay_ms, s.send_prompt, s.send_prompt_regex, s.send_prompt_timeout_ms, "
    // 68..
    "s.anti_idle_enabled, s.anti_idle_seconds, s.anti_idle_text "
    "FROM sessions s LEFT JOIN ssh_settings h ON h.session_id = s.id LEFT JOIN local_settings l ON l.session_id = s.id "
    "LEFT JOIN telnet_settings t ON t.session_id = s.id LEFT JOIN raw_settings r ON r.session_id = s.id "
    "LEFT JOIN serial_settings c ON c.session_id = s.id ";

// Auth methods of a jump hop are stored as "password;publickey:<path>;agent;keyboard-interactive".
std::string encodeAuth(const std::vector<st::ssh::AuthMethod>& methods) {
    std::string out;
    for (const auto& m : methods) {
        if (!out.empty()) out += ';';
        out += std::string(st::ssh::toString(m.kind));
        if (m.kind == st::ssh::AuthMethodKind::PublicKey) out += ':' + m.privateKeyPath;
    }
    return out;
}

std::vector<st::ssh::AuthMethod> decodeAuth(const std::string& text) {
    std::vector<st::ssh::AuthMethod> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = text.find(';', start);
        const std::string token = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? text.size() + 1 : end + 1;
        if (token == "password") out.push_back({st::ssh::AuthMethodKind::Password, {}});
        else if (token == "keyboard-interactive") out.push_back({st::ssh::AuthMethodKind::KeyboardInteractive, {}});
        else if (token == "agent") out.push_back({st::ssh::AuthMethodKind::Agent, {}});
        else if (token.rfind("publickey:", 0) == 0) out.push_back({st::ssh::AuthMethodKind::PublicKey, token.substr(10)});
        // anything else is dropped: an unknown token must not turn into a different authentication method
    }
    return out;
}

template <class E>
E required(std::optional<E> value, const char* what) {
    if (!value) {
        throw StorageError(ErrorKind::Corrupt, std::string("the database contains an unknown ") + what + " value");
    }
    return *value;
}

}  // namespace

std::vector<SavedSession> SessionRepository::query(const std::optional<Id>& only) {
    std::vector<SavedSession> out;
    std::map<Id, std::size_t> index;
    {
        Statement s = m_db.prepare(std::string(kSelect) + (only ? "WHERE s.id = ?1 " : "") +
                                   "ORDER BY s.sort_order, s.name COLLATE NOCASE, s.id");
        if (only) {
            s.bind(1, *only);
        }
        while (s.step()) {
            SavedSession x;
            x.id = s.columnText(0);
            x.name = s.columnText(1);
            x.folderId = s.columnOptionalText(2);
            x.protocol = required(protocolFromDb(s.columnText(3)), "protocol");
            x.description = s.columnText(4);
            x.profileId = s.columnOptionalText(5);
            x.enabled = s.columnBool(6);
            x.sortOrder = s.columnInt64(7);
            x.credentialRef = s.columnOptionalText(8);
            x.createdAt = s.columnInt64(9);
            x.modifiedAt = s.columnInt64(10);
            x.lastUsedAt = s.columnOptionalInt64(11);
            x.favorite = s.columnBool(29);
            x.tabColor = required(tabColorFromDb(s.columnText(61)), "tab colour");
            x.credentialSetId = s.columnOptionalText(62);
            x.sendPacing = {s.columnInt(63), s.columnInt(64), s.columnText(65), s.columnBool(66), s.columnInt(67)};
            x.antiIdle = {s.columnBool(68), s.columnInt(69), s.columnText(70)};
            if (x.protocol == Protocol::Ssh) {
                x.ssh.host = s.columnText(12);
                x.ssh.port = s.columnInt(13);
                x.ssh.username = s.columnText(14);
                x.ssh.auth = required(authFromDb(s.columnText(15)), "authentication method");
                x.ssh.privateKeyPath = s.columnText(16);
                x.ssh.hostKeyPolicy = required(policyFromDb(s.columnText(17)), "host key policy");
                x.ssh.terminalType = s.columnText(18);
                x.ssh.connectTimeoutSeconds = s.columnInt(19);
                x.ssh.keepaliveEnabled = s.columnBool(20);
                x.ssh.keepaliveIntervalSeconds = s.columnInt(21);
                x.ssh.keepaliveCountMax = s.columnInt(22);
                x.ssh.sftpStartPath = s.columnText(27);
                x.ssh.forwardingAutostart = s.columnBool(28);
                x.ssh.reconnectMode = required(st::ssh::reconnectModeFromString(s.columnText(30)), "reconnect mode");
                x.ssh.reconnectMaxAttempts = s.columnInt(31);
                x.ssh.forwardAgent = s.columnBool(32);
                x.ssh.startupCommand = s.columnText(33);
            } else if (x.protocol == Protocol::Telnet) {
                x.telnet.host = s.columnText(34);
                x.telnet.port = s.columnInt(35);
                x.telnet.terminalType = s.columnText(36);
                x.telnet.connectTimeoutSeconds = s.columnInt(37);
                x.telnet.reconnectMode = required(st::ssh::reconnectModeFromString(s.columnText(38)), "reconnect mode");
                x.telnet.reconnectMaxAttempts = s.columnInt(39);
            } else if (x.protocol == Protocol::RawTcp) {
                x.raw.host = s.columnText(40);
                x.raw.port = s.columnInt(41);
                x.raw.connectTimeoutSeconds = s.columnInt(42);
                x.raw.localEcho = s.columnBool(43);
                x.raw.sendNewline = required(newlineFromDb(s.columnText(44)), "newline mode");
                x.raw.receiveLfAsCrLf = s.columnBool(45);
                x.raw.reconnectMode = required(st::ssh::reconnectModeFromString(s.columnText(46)), "reconnect mode");
                x.raw.reconnectMaxAttempts = s.columnInt(47);
            } else if (x.protocol == Protocol::Serial) {
                x.serial.port = s.columnText(48);
                x.serial.baudRate = s.columnInt(49);
                x.serial.dataBits = s.columnInt(50);
                x.serial.parity = required(parityFromDb(s.columnText(51)), "parity");
                x.serial.stopBits = required(stopBitsFromDb(s.columnText(52)), "stop bits");
                x.serial.flowControl = required(flowControlFromDb(s.columnText(53)), "flow control");
                x.serial.dtr = s.columnBool(54);
                x.serial.rts = s.columnBool(55);
                x.serial.localEcho = s.columnBool(56);
                x.serial.sendNewline = required(newlineFromDb(s.columnText(57)), "newline mode");
                x.serial.receiveLfAsCrLf = s.columnBool(58);
                x.serial.reconnectMode = required(st::ssh::reconnectModeFromString(s.columnText(59)), "reconnect mode");
                x.serial.reconnectMaxAttempts = s.columnInt(60);
            } else {
                x.local.shell = required(shellKindFromDb(s.columnText(23)), "shell kind");
                x.local.executable = s.columnText(24);
                x.local.workingDirMode = required(workingDirFromDb(s.columnText(25)), "working directory mode");
                x.local.workingDirectory = s.columnText(26);
            }
            index[x.id] = out.size();
            out.push_back(std::move(x));
        }
    }
    {
        Statement e = m_db.prepare(std::string("SELECT session_id, name, value FROM session_environment ") +
                                   (only ? "WHERE session_id = ?1 " : "") + "ORDER BY session_id, position");
        if (only) {
            e.bind(1, *only);
        }
        while (e.step()) {
            const auto it = index.find(e.columnText(0));
            if (it != index.end()) {
                SavedSession& owner = out[it->second];
                if (owner.protocol == Protocol::Ssh) {
                    owner.ssh.environment.emplace_back(e.columnText(1), e.columnOptionalText(2).value_or(std::string()));
                } else if (owner.protocol == Protocol::LocalShell) {
                    owner.local.environment.push_back({e.columnText(1), e.columnOptionalText(2)});
                }
            }
        }
    }
    {
        Statement a = m_db.prepare(std::string("SELECT session_id, expect, is_regex, timeout_ms, send_kind, send_text, append_enter "
                                               "FROM logon_actions ") +
                                   (only ? "WHERE session_id = ?1 " : "") + "ORDER BY session_id, position");
        if (only) {
            a.bind(1, *only);
        }
        while (a.step()) {
            const auto it = index.find(a.columnText(0));
            if (it == index.end()) continue;
            LogonAction action;
            action.expect = a.columnText(1);
            action.regex = a.columnBool(2);
            action.timeoutMs = a.columnInt(3);
            action.sendKind = required(logonSendFromDb(a.columnText(4)), "logon action kind");
            action.sendText = a.columnText(5);
            action.appendEnter = a.columnBool(6);
            if (auto* actions = mutableLogonActionsOf(out[it->second])) actions->push_back(std::move(action));
        }
    }
    loadForwarding(out, index, only);
    return out;
}

std::vector<SavedSession> SessionRepository::loadAll() { return query(std::nullopt); }

std::optional<SavedSession> SessionRepository::get(const Id& id) {
    auto rows = query(id);
    return rows.empty() ? std::nullopt : std::optional<SavedSession>(std::move(rows.front()));
}

void SessionRepository::insert(const SavedSession& s) {
    {
        Statement st = m_db.prepare(
            "INSERT INTO sessions(id, name, folder_id, protocol, description, profile_id, enabled, sort_order, credential_ref, "
            "created_at, modified_at, last_used_at, favorite, tab_color, credential_set_id, send_char_delay_ms, send_line_delay_ms, send_prompt, send_prompt_regex, send_prompt_timeout_ms, "
            "anti_idle_enabled, anti_idle_seconds, anti_idle_text) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23)");
        st.bind(1, s.id).bind(2, s.name).bind(3, s.folderId).bind(4, toDb(s.protocol)).bind(5, s.description).bind(6, s.profileId);
        st.bind(7, s.enabled).bind(8, s.sortOrder).bind(9, s.credentialRef).bind(10, s.createdAt).bind(11, s.modifiedAt).bind(12, s.lastUsedAt).bind(13, s.favorite).bind(14, toDb(s.tabColor)).bind(15, s.credentialSetId);
        const SendPacing& p = s.sendPacing;
        st.bind(16, p.charDelayMs).bind(17, p.lineDelayMs).bind(18, p.prompt).bind(19, p.promptRegex).bind(20, p.promptTimeoutMs);
        st.bind(21, s.antiIdle.enabled).bind(22, s.antiIdle.seconds).bind(23, s.antiIdle.text);
        st.run();
    }
    insertProtocolRows(s);
}

void SessionRepository::update(const SavedSession& s) {
    {
        Statement st = m_db.prepare(
            "UPDATE sessions SET name = ?2, folder_id = ?3, protocol = ?4, description = ?5, profile_id = ?6, enabled = ?7, "
            "sort_order = ?8, credential_ref = ?9, modified_at = ?10, last_used_at = ?11, favorite = ?12, tab_color = ?13, credential_set_id = ?14, "
            "send_char_delay_ms = ?15, send_line_delay_ms = ?16, send_prompt = ?17, send_prompt_regex = ?18, send_prompt_timeout_ms = ?19, "
            "anti_idle_enabled = ?20, anti_idle_seconds = ?21, anti_idle_text = ?22 WHERE id = ?1");
        st.bind(1, s.id).bind(2, s.name).bind(3, s.folderId).bind(4, toDb(s.protocol)).bind(5, s.description).bind(6, s.profileId);
        st.bind(7, s.enabled).bind(8, s.sortOrder).bind(9, s.credentialRef).bind(10, s.modifiedAt).bind(11, s.lastUsedAt).bind(12, s.favorite).bind(13, toDb(s.tabColor)).bind(14, s.credentialSetId);
        const SendPacing& p = s.sendPacing;
        st.bind(15, p.charDelayMs).bind(16, p.lineDelayMs).bind(17, p.prompt).bind(18, p.promptRegex).bind(19, p.promptTimeoutMs);
        st.bind(20, s.antiIdle.enabled).bind(21, s.antiIdle.seconds).bind(22, s.antiIdle.text);
        st.run();
        if (m_db.changes() != 1) {
            throw StorageError(ErrorKind::Misuse, "the session to update does not exist");
        }
    }
    // The protocol rows are replaced wholesale (small, and it handles a protocol change).
    for (const char* sql : {"DELETE FROM ssh_settings WHERE session_id = ?1", "DELETE FROM local_settings WHERE session_id = ?1",
                            "DELETE FROM telnet_settings WHERE session_id = ?1", "DELETE FROM raw_settings WHERE session_id = ?1",
                            "DELETE FROM serial_settings WHERE session_id = ?1",
                            "DELETE FROM session_environment WHERE session_id = ?1", "DELETE FROM logon_actions WHERE session_id = ?1",
                            "DELETE FROM forwarding_rules WHERE session_id = ?1", "DELETE FROM jump_hops WHERE session_id = ?1"}) {
        Statement d = m_db.prepare(sql);
        d.bind(1, s.id);
        d.run();
    }
    insertProtocolRows(s);
}

void SessionRepository::insertProtocolRows(const SavedSession& s) {
    if (s.protocol == Protocol::Ssh) {
        Statement st = m_db.prepare(
            "INSERT INTO ssh_settings(session_id, host, port, username, auth_method, private_key_path, host_key_policy, terminal_type, "
            "connect_timeout_s, keepalive_enabled, keepalive_interval_s, keepalive_count_max, sftp_start_path, forwarding_autostart, "
            "reconnect_mode, reconnect_max_attempts, forward_agent, startup_command) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18)");
        const SshSettings& c = s.ssh;
        st.bind(1, s.id).bind(2, c.host).bind(3, c.port).bind(4, c.username).bind(5, toDb(c.auth)).bind(6, c.privateKeyPath);
        st.bind(7, toDb(c.hostKeyPolicy)).bind(8, c.terminalType).bind(9, c.connectTimeoutSeconds).bind(10, c.keepaliveEnabled);
        st.bind(11, c.keepaliveIntervalSeconds).bind(12, c.keepaliveCountMax).bind(13, c.sftpStartPath).bind(14, c.forwardingAutostart);
        st.bind(15, std::string(st::ssh::toString(c.reconnectMode))).bind(16, c.reconnectMaxAttempts).bind(17, c.forwardAgent);
        st.bind(18, c.startupCommand);
        st.run();
        {
            Statement env = m_db.prepare("INSERT INTO session_environment(session_id, position, name, value) VALUES (?1, ?2, ?3, ?4)");
            int position = 0;
            for (const auto& [name, value] : c.environment) {
                env.reset();
                env.bind(1, s.id).bind(2, position++).bind(3, name).bind(4, value);
                env.run();
            }
        }
        insertLogonActions(s);
        insertForwarding(s);
    } else if (s.protocol == Protocol::Telnet) {
        Statement st = m_db.prepare(
            "INSERT INTO telnet_settings(session_id, host, port, terminal_type, connect_timeout_s, reconnect_mode, reconnect_max_attempts) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)");
        const TelnetSettings& c = s.telnet;
        st.bind(1, s.id).bind(2, c.host).bind(3, c.port).bind(4, c.terminalType).bind(5, c.connectTimeoutSeconds);
        st.bind(6, std::string(st::ssh::toString(c.reconnectMode))).bind(7, c.reconnectMaxAttempts);
        st.run();
        insertLogonActions(s);
    } else if (s.protocol == Protocol::RawTcp) {
        Statement st = m_db.prepare(
            "INSERT INTO raw_settings(session_id, host, port, connect_timeout_s, local_echo, send_newline, receive_lf_as_crlf, "
            "reconnect_mode, reconnect_max_attempts) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)");
        const RawTcpSettings& c = s.raw;
        st.bind(1, s.id).bind(2, c.host).bind(3, c.port).bind(4, c.connectTimeoutSeconds).bind(5, c.localEcho);
        st.bind(6, toDb(c.sendNewline)).bind(7, c.receiveLfAsCrLf).bind(8, std::string(st::ssh::toString(c.reconnectMode)));
        st.bind(9, c.reconnectMaxAttempts);
        st.run();
        insertLogonActions(s);
    } else if (s.protocol == Protocol::Serial) {
        Statement st = m_db.prepare(
            "INSERT INTO serial_settings(session_id, port_name, baud_rate, data_bits, parity, stop_bits, flow_control, dtr, rts, "
            "local_echo, send_newline, receive_lf_as_crlf, reconnect_mode, reconnect_max_attempts) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14)");
        const SerialSettings& c = s.serial;
        st.bind(1, s.id).bind(2, c.port).bind(3, c.baudRate).bind(4, c.dataBits).bind(5, toDb(c.parity)).bind(6, toDb(c.stopBits));
        st.bind(7, toDb(c.flowControl)).bind(8, c.dtr).bind(9, c.rts).bind(10, c.localEcho).bind(11, toDb(c.sendNewline));
        st.bind(12, c.receiveLfAsCrLf).bind(13, std::string(st::ssh::toString(c.reconnectMode))).bind(14, c.reconnectMaxAttempts);
        st.run();
        insertLogonActions(s);
    } else {
        {
            Statement st = m_db.prepare(
                "INSERT INTO local_settings(session_id, shell_kind, executable, working_dir_mode, working_directory) VALUES (?1, ?2, ?3, ?4, ?5)");
            st.bind(1, s.id).bind(2, toDb(s.local.shell)).bind(3, s.local.executable).bind(4, toDb(s.local.workingDirMode)).bind(5, s.local.workingDirectory);
            st.run();
        }
        Statement env = m_db.prepare("INSERT INTO session_environment(session_id, position, name, value) VALUES (?1, ?2, ?3, ?4)");
        int position = 0;
        for (const auto& e : s.local.environment) {
            env.reset();
            env.bind(1, s.id).bind(2, position++).bind(3, e.name).bind(4, e.value);
            env.run();
        }
    }
}

void SessionRepository::insertLogonActions(const SavedSession& s) {
    Statement a = m_db.prepare(
        "INSERT INTO logon_actions(session_id, position, expect, is_regex, timeout_ms, send_kind, send_text, append_enter) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)");
    int position = 0;
    for (const auto& action : logonActionsOf(s)) {
        a.reset();
        a.bind(1, s.id).bind(2, position++).bind(3, action.expect).bind(4, action.regex).bind(5, action.timeoutMs);
        a.bind(6, toDb(action.sendKind)).bind(7, action.sendKind == LogonSendKind::Text ? action.sendText : std::string());
        a.bind(8, action.appendEnter);
        a.run();
    }
}

void SessionRepository::loadForwarding(std::vector<SavedSession>& sessions, const std::map<Id, std::size_t>& index, const std::optional<Id>& only) {
    {
        Statement f = m_db.prepare(std::string("SELECT id, session_id, name, kind, bind_address, bind_port, dest_host, dest_port, enabled, "
                                               "allow_external_bind, sort_order FROM forwarding_rules ") +
                                   (only ? "WHERE session_id = ?1 " : "") + "ORDER BY session_id, sort_order, name COLLATE NOCASE, id");
        if (only) f.bind(1, *only);
        while (f.step()) {
            const auto it = index.find(f.columnText(1));
            if (it == index.end()) continue;
            st::forwarding::ForwardRule r;
            r.id = f.columnText(0);
            r.sessionId = f.columnText(1);
            r.name = f.columnText(2);
            const auto kind = st::forwarding::forwardKindFromString(f.columnText(3));
            r.bindAddress = f.columnText(4);
            r.bindPort = static_cast<std::uint16_t>(f.columnInt(5));
            r.destHost = f.columnText(6);
            r.destPort = static_cast<std::uint16_t>(f.columnInt(7));
            r.enabled = f.columnBool(8);
            r.allowExternalBind = f.columnBool(9);
            r.sortOrder = f.columnInt(10);
            // A malformed stored rule (unknown kind, invalid address, exposed bind without opt-in) is skipped, never started.
            if (!kind) continue;
            r.kind = *kind;
            if (st::forwarding::validate(r)) continue;
            sessions[it->second].ssh.forwards.push_back(std::move(r));
        }
    }
    {
        Statement h = m_db.prepare(std::string("SELECT session_id, host, port, username, auth_methods, saved_session_id, credential_ref FROM jump_hops ") +
                                   (only ? "WHERE session_id = ?1 " : "") + "ORDER BY session_id, position");
        if (only) h.bind(1, *only);
        while (h.step()) {
            const auto it = index.find(h.columnText(0));
            if (it == index.end()) continue;
            // Hops are never skipped: dropping one would silently turn a proxied connection into a direct one.
            // An invalid hop makes the session fail validation when launched instead.
            st::ssh::JumpHop hop;
            hop.host = h.columnText(1);
            hop.port = static_cast<std::uint16_t>(h.columnInt(2));
            hop.username = h.columnText(3);
            hop.authMethods = decodeAuth(h.columnText(4));
            hop.savedSessionId = h.columnOptionalText(5).value_or(std::string());
            hop.credentialRef = h.columnOptionalText(6).value_or(std::string());
            sessions[it->second].ssh.jumpChain.push_back(std::move(hop));
        }
    }
}

void SessionRepository::insertForwarding(const SavedSession& s) {
    Statement r = m_db.prepare(
        "INSERT INTO forwarding_rules(id, session_id, name, kind, bind_address, bind_port, dest_host, dest_port, enabled, "
        "allow_external_bind, sort_order, created_at, modified_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?12)");
    int order = 0;
    for (const auto& rule : s.ssh.forwards) {
        r.reset();
        const std::string id = rule.id.size() == 36 ? rule.id : newId();
        r.bind(1, id).bind(2, s.id).bind(3, rule.name).bind(4, std::string(st::forwarding::toString(rule.kind))).bind(5, rule.bindAddress);
        r.bind(6, static_cast<int>(rule.bindPort)).bind(7, rule.destHost).bind(8, static_cast<int>(rule.destPort)).bind(9, rule.enabled);
        r.bind(10, rule.allowExternalBind).bind(11, order++).bind(12, s.modifiedAt);
        r.run();
    }
    Statement h = m_db.prepare(
        "INSERT INTO jump_hops(session_id, position, host, port, username, auth_methods, saved_session_id, credential_ref) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)");
    int position = 0;
    for (const auto& hop : s.ssh.jumpChain) {
        h.reset();
        std::optional<std::string> saved = hop.savedSessionId.empty() ? std::nullopt : std::optional<std::string>(hop.savedSessionId);
        std::optional<std::string> cred = hop.credentialRef.empty() ? std::nullopt : std::optional<std::string>(hop.credentialRef);
        h.bind(1, s.id).bind(2, position++).bind(3, hop.host).bind(4, static_cast<int>(hop.port)).bind(5, hop.username);
        h.bind(6, encodeAuth(hop.authMethods)).bind(7, saved).bind(8, cred);
        h.run();
    }
}
bool SessionRepository::remove(const Id& id) {
    Statement st = m_db.prepare("DELETE FROM sessions WHERE id = ?1");
    st.bind(1, id);
    st.run();
    return m_db.changes() == 1;
}

void SessionRepository::touchLastUsed(const Id& id, Timestamp when) {
    Statement st = m_db.prepare("UPDATE sessions SET last_used_at = ?2 WHERE id = ?1");
    st.bind(1, id).bind(2, when);
    st.run();
}

void SessionRepository::setCredentialRef(const Id& id, const std::optional<std::string>& ref) {
    Statement st = m_db.prepare("UPDATE sessions SET credential_ref = ?2 WHERE id = ?1");
    st.bind(1, id).bind(2, ref);
    st.run();
}

std::int64_t SessionRepository::nextSortOrder(const std::optional<Id>& folder) {
    Statement st = m_db.prepare("SELECT COALESCE(MAX(sort_order), -1) + 1 FROM sessions WHERE COALESCE(folder_id, '') = COALESCE(?1, '')");
    st.bind(1, folder);
    return st.step() ? st.columnInt64(0) : 0;
}

bool SessionRepository::nameExists(const std::optional<Id>& folder, const std::string& name, const std::optional<Id>& excluding) {
    Statement st = m_db.prepare(
        "SELECT 1 FROM sessions WHERE COALESCE(folder_id, '') = COALESCE(?1, '') AND name = ?2 COLLATE NOCASE AND id <> COALESCE(?3, '')");
    st.bind(1, folder).bind(2, name).bind(3, excluding);
    return st.step();
}

std::vector<Id> SessionRepository::idsInFolder(const Id& folder) {
    std::vector<Id> out;
    Statement st = m_db.prepare("SELECT id FROM sessions WHERE folder_id = ?1 ORDER BY sort_order, name COLLATE NOCASE");
    st.bind(1, folder);
    while (st.step()) {
        out.push_back(st.columnText(0));
    }
    return out;
}

std::int64_t SessionRepository::countReferencing(const std::string& credentialRef) {
    Statement st = m_db.prepare("SELECT (SELECT count(*) FROM sessions WHERE credential_ref = ?1) + (SELECT count(*) FROM credential_sets WHERE credential_ref = ?1)");
    st.bind(1, credentialRef);
    return st.step() ? st.columnInt64(0) : 0;
}

std::int64_t SessionRepository::count() { return m_db.queryInt("SELECT count(*) FROM sessions").value_or(0); }

}  // namespace st::sessions

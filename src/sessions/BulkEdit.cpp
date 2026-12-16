#include "sessions/BulkEdit.h"

#include <algorithm>

namespace st::sessions {

const std::vector<BulkField>& bulkFields() {
    static const std::vector<BulkField> all = {BulkField::Profile,       BulkField::TabColor,       BulkField::Enabled,         BulkField::Favorite,     BulkField::Port,
                                               BulkField::Username,      BulkField::CredentialSet,  BulkField::AuthMethod,      BulkField::HostKeyPolicy, BulkField::TerminalType,
                                               BulkField::ConnectTimeout, BulkField::Keepalive,     BulkField::Reconnect,       BulkField::AgentForwarding, BulkField::StartupCommand,
                                               BulkField::SftpStartPath, BulkField::BaudRate,       BulkField::Sending,
                                               BulkField::AntiIdle};
    return all;
}

const char* bulkFieldName(BulkField field) noexcept {
    switch (field) {
        case BulkField::Profile: return "Terminal profile";
        case BulkField::TabColor: return "Tab colour";
        case BulkField::Enabled: return "Enabled";
        case BulkField::Favorite: return "Favourite";
        case BulkField::Port: return "Port";
        case BulkField::Username: return "User name";
        case BulkField::CredentialSet: return "Credential set";
        case BulkField::AuthMethod: return "Authentication";
        case BulkField::HostKeyPolicy: return "Host key checking";
        case BulkField::TerminalType: return "Terminal type";
        case BulkField::ConnectTimeout: return "Connection timeout";
        case BulkField::Keepalive: return "Keepalive";
        case BulkField::Reconnect: return "Reconnect";
        case BulkField::AgentForwarding: return "Agent forwarding";
        case BulkField::StartupCommand: return "Startup command";
        case BulkField::SftpStartPath: return "SFTP start directory";
        case BulkField::BaudRate: return "Baud rate";
        case BulkField::Sending: return "Send delays";
        case BulkField::AntiIdle: return "Anti-idle";
    }
    return "";
}

bool bulkFieldApplies(BulkField field, Protocol p) noexcept {
    const bool ssh = p == Protocol::Ssh;
    const bool network = ssh || p == Protocol::Telnet || p == Protocol::RawTcp;
    switch (field) {
        case BulkField::Profile:
        case BulkField::TabColor:
        case BulkField::Enabled:
        case BulkField::Sending:
        case BulkField::AntiIdle:
        case BulkField::Favorite: return true;
        case BulkField::Port:
        case BulkField::ConnectTimeout: return network;
        case BulkField::TerminalType: return ssh || p == Protocol::Telnet;
        case BulkField::CredentialSet:
        case BulkField::Reconnect: return p != Protocol::LocalShell;
        case BulkField::Username:
        case BulkField::AuthMethod:
        case BulkField::HostKeyPolicy:
        case BulkField::Keepalive:
        case BulkField::AgentForwarding:
        case BulkField::StartupCommand:
        case BulkField::SftpStartPath: return ssh;
        case BulkField::BaudRate: return p == Protocol::Serial;
    }
    return false;
}

SavedSession applyBulk(SavedSession s, const BulkChange& change) {
    const SavedSession& v = change.values;
    for (const BulkField field : change.fields) {
        if (!bulkFieldApplies(field, s.protocol)) continue;
        switch (field) {
            case BulkField::Profile: s.profileId = v.profileId; break;
            case BulkField::TabColor: s.tabColor = v.tabColor; break;
            case BulkField::Enabled: s.enabled = v.enabled; break;
            case BulkField::Favorite: s.favorite = v.favorite; break;
            case BulkField::Port:
                (s.protocol == Protocol::Ssh ? s.ssh.port : s.protocol == Protocol::Telnet ? s.telnet.port : s.raw.port) = v.ssh.port;
                break;
            case BulkField::Username: s.ssh.username = v.ssh.username; break;
            case BulkField::CredentialSet: s.credentialSetId = v.credentialSetId; break;
            case BulkField::AuthMethod:
                s.ssh.auth = v.ssh.auth;
                s.ssh.privateKeyPath = v.ssh.auth == SshAuthMethod::PublicKey ? v.ssh.privateKeyPath : std::string();
                break;
            case BulkField::HostKeyPolicy: s.ssh.hostKeyPolicy = v.ssh.hostKeyPolicy; break;
            case BulkField::TerminalType: (s.protocol == Protocol::Ssh ? s.ssh.terminalType : s.telnet.terminalType) = v.ssh.terminalType; break;
            case BulkField::ConnectTimeout:
                (s.protocol == Protocol::Ssh ? s.ssh.connectTimeoutSeconds : s.protocol == Protocol::Telnet ? s.telnet.connectTimeoutSeconds : s.raw.connectTimeoutSeconds) =
                    v.ssh.connectTimeoutSeconds;
                break;
            case BulkField::Keepalive:
                s.ssh.keepaliveEnabled = v.ssh.keepaliveEnabled;
                s.ssh.keepaliveIntervalSeconds = v.ssh.keepaliveIntervalSeconds;
                s.ssh.keepaliveCountMax = v.ssh.keepaliveCountMax;
                break;
            case BulkField::Reconnect: {
                const auto set = [&v](auto& part) {
                    part.reconnectMode = v.ssh.reconnectMode;
                    part.reconnectMaxAttempts = v.ssh.reconnectMaxAttempts;
                };
                if (s.protocol == Protocol::Ssh) set(s.ssh);
                else if (s.protocol == Protocol::Telnet) set(s.telnet);
                else if (s.protocol == Protocol::RawTcp) set(s.raw);
                else set(s.serial);
                break;
            }
            case BulkField::AgentForwarding: s.ssh.forwardAgent = v.ssh.forwardAgent; break;
            case BulkField::StartupCommand: s.ssh.startupCommand = v.ssh.startupCommand; break;
            case BulkField::SftpStartPath: s.ssh.sftpStartPath = v.ssh.sftpStartPath; break;
            case BulkField::BaudRate: s.serial.baudRate = v.serial.baudRate; break;
            case BulkField::Sending: s.sendPacing = v.sendPacing; break;
            case BulkField::AntiIdle: s.antiIdle = v.antiIdle; break;
        }
    }
    return s;
}

std::string bulkValueText(const SavedSession& s, BulkField field, const BulkNames& names) {
    const auto onOff = [](bool b) { return std::string(b ? "on" : "off"); };
    const auto orNone = [](const std::string& t) { return t.empty() ? std::string("(none)") : t; };
    switch (field) {
        case BulkField::Profile: {
            if (!s.profileId) return "(default profile)";
            const auto it = std::find_if(names.profiles.begin(), names.profiles.end(), [&](const auto& p) { return p.id == *s.profileId; });
            return it != names.profiles.end() ? it->name : "(unknown profile)";
        }
        case BulkField::TabColor: return orNone(toDb(s.tabColor));
        case BulkField::Enabled: return s.enabled ? "yes" : "no";
        case BulkField::Favorite: return s.favorite ? "yes" : "no";
        case BulkField::Port: return std::to_string(s.protocol == Protocol::Telnet ? s.telnet.port : s.protocol == Protocol::RawTcp ? s.raw.port : s.ssh.port);
        case BulkField::Username: return orNone(s.ssh.username);
        case BulkField::CredentialSet: {
            if (!s.credentialSetId) return "(none)";
            const auto it = std::find_if(names.credentialSets.begin(), names.credentialSets.end(), [&](const auto& c) { return c.id == *s.credentialSetId; });
            return it != names.credentialSets.end() ? it->name : "(unknown set)";
        }
        case BulkField::AuthMethod: {
            std::string text = toDb(s.ssh.auth);
            if (s.ssh.auth == SshAuthMethod::PublicKey) text += " (" + s.ssh.privateKeyPath + ")";
            return text;
        }
        case BulkField::HostKeyPolicy: return toDb(s.ssh.hostKeyPolicy);
        case BulkField::TerminalType: return s.protocol == Protocol::Telnet ? s.telnet.terminalType : s.ssh.terminalType;
        case BulkField::ConnectTimeout:
            return std::to_string(s.protocol == Protocol::Telnet   ? s.telnet.connectTimeoutSeconds
                                  : s.protocol == Protocol::RawTcp ? s.raw.connectTimeoutSeconds
                                                                   : s.ssh.connectTimeoutSeconds) + " s";
        case BulkField::Keepalive:
            return s.ssh.keepaliveEnabled ? "every " + std::to_string(s.ssh.keepaliveIntervalSeconds) + " s, " + std::to_string(s.ssh.keepaliveCountMax) + " unanswered" : "off";
        case BulkField::Reconnect: {
            const auto policy = reconnectPolicyOf(s);
            if (!policy || policy->mode == st::ssh::ReconnectMode::Off) return "off";
            return std::string(st::ssh::toString(policy->mode)) + ", " + std::to_string(policy->maxAttempts) + " attempts";
        }
        case BulkField::AgentForwarding: return onOff(s.ssh.forwardAgent);
        case BulkField::StartupCommand: return orNone(s.ssh.startupCommand);
        case BulkField::SftpStartPath: return s.ssh.sftpStartPath.empty() ? "(login directory)" : s.ssh.sftpStartPath;
        case BulkField::BaudRate: return std::to_string(s.serial.baudRate);
        case BulkField::AntiIdle: return s.antiIdle.enabled ? "\"" + s.antiIdle.text + "\" after " + std::to_string(s.antiIdle.seconds) + " s" : "off";
        case BulkField::Sending: {
            const SendPacing& p = s.sendPacing;
            if (p.immediate()) return "no delay";
            std::string text;
            const auto add = [&text](const std::string& part) { text += (text.empty() ? "" : ", ") + part; };
            if (p.charDelayMs > 0) add(std::to_string(p.charDelayMs) + " ms per character");
            if (p.lineDelayMs > 0) add(std::to_string(p.lineDelayMs) + " ms per line");
            if (!p.prompt.empty()) add("waits for \"" + p.prompt + "\"");
            return text;
        }
    }
    return {};
}

std::vector<BulkPreviewRow> previewBulk(const std::vector<SavedSession>& sessions, const BulkChange& change, const BulkNames& names) {
    std::vector<BulkPreviewRow> out;
    for (const auto& s : sessions) {
        const SavedSession after = applyBulk(s, change);
        for (const BulkField field : bulkFields()) {
            if (change.fields.count(field) == 0) continue;
            BulkPreviewRow row;
            row.session = s.id;
            row.sessionName = s.name;
            row.field = field;
            row.applies = bulkFieldApplies(field, s.protocol);
            if (row.applies) {
                row.before = bulkValueText(s, field, names);
                row.after = bulkValueText(after, field, names);
            }
            row.changes = row.applies && row.before != row.after;
            out.push_back(std::move(row));
        }
    }
    return out;
}

}  // namespace st::sessions

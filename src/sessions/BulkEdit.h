#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "sessions/Model.h"

namespace st::sessions {

/// Settings that can be applied to several sessions at once (docs/sessions/session-manager.md). Names, folders, hosts and
/// secrets are not among them: they belong to one session.
enum class BulkField {
    Profile,
    TabColor,
    Enabled,
    Favorite,
    Port,
    Username,
    CredentialSet,
    AuthMethod,        // with the key file
    HostKeyPolicy,
    TerminalType,
    ConnectTimeout,
    Keepalive,         // switch, interval and count
    Reconnect,         // mode and attempts
    AgentForwarding,
    StartupCommand,
    SftpStartPath,
    BaudRate,
    Sending,           // delays and the prompt to wait for
    AntiIdle           // what is sent when nothing was sent for a while
};
[[nodiscard]] const std::vector<BulkField>& bulkFields();
[[nodiscard]] const char* bulkFieldName(BulkField field) noexcept;
/// A session of this protocol has the setting.
[[nodiscard]] bool bulkFieldApplies(BulkField field, Protocol protocol) noexcept;

/// The checked settings and, in `values`, what they become. The values for a protocol are in that protocol's part, so a
/// terminal type goes to SSH and Telnet sessions alike (values.ssh holds the shared ones).
struct BulkChange {
    std::set<BulkField> fields;
    SavedSession values;
};

/// `session` with the checked settings that apply to it.
[[nodiscard]] SavedSession applyBulk(SavedSession session, const BulkChange& change);

struct BulkNames {  // for texts: what an id stands for
    std::vector<TerminalProfile> profiles;
    std::vector<CredentialSet> credentialSets;
};
struct BulkPreviewRow {
    Id session;
    std::string sessionName;
    BulkField field = BulkField::Profile;
    std::string before;
    std::string after;
    bool applies = true;   // false: this session has no such setting; nothing is written
    bool changes = true;   // false: it has this value already
};
/// One row per session and checked setting, in the order of the sessions.
[[nodiscard]] std::vector<BulkPreviewRow> previewBulk(const std::vector<SavedSession>& sessions, const BulkChange& change, const BulkNames& names);
/// A setting's value as text ("(default profile)", "on, every 30 s, 3 times").
[[nodiscard]] std::string bulkValueText(const SavedSession& session, BulkField field, const BulkNames& names);

}  // namespace st::sessions

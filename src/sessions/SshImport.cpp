#include "sessions/SshImport.h"

#include <algorithm>
#include <cctype>
#include <map>

#include "common/Logger.h"
#include "sessions/SessionManager.h"

namespace st::sessions {

namespace {
constexpr const char* kLog = "sessions.import";

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
}  // namespace

int ImportSummary::count(ImportOutcome::Result r) const {
    return static_cast<int>(std::count_if(outcomes.begin(), outcomes.end(), [r](const auto& o) { return o.result == r; }));
}

SavedSession toSavedSession(const st::sshimport::ImportCandidate& c, const std::string& defaultUser) {
    SavedSession s;
    s.name = c.alias;
    s.protocol = Protocol::Ssh;
    s.description = "Imported from OpenSSH configuration (" + c.sourceFile + ":" + std::to_string(c.sourceLine) + ")";
    SshSettings& ssh = s.ssh;
    ssh.host = c.hostName;
    ssh.port = c.port;
    ssh.username = c.user.empty() ? defaultUser : c.user;
    const bool pubkey = c.pubkeyAuthentication.value_or(true);
    const bool password = c.passwordAuthentication.value_or(true);
    const bool kbd = c.keyboardInteractiveAuthentication.value_or(true);
    if (pubkey && !c.identityFiles.empty()) {
        ssh.auth = SshAuthMethod::PublicKey;  // the first IdentityFile; the key path is stored, never the key
        ssh.privateKeyPath = c.identityFiles.front();
    } else if (!password && !kbd) {
        ssh.auth = SshAuthMethod::Agent;
    } else if (!pubkey && !kbd) {
        ssh.auth = SshAuthMethod::Password;
    } else {
        ssh.auth = SshAuthMethod::Automatic;
    }
    if (c.serverAliveIntervalSeconds > 0) {
        ssh.keepaliveEnabled = true;
        ssh.keepaliveIntervalSeconds = c.serverAliveIntervalSeconds;
    }
    if (c.serverAliveCountMax > 0) {
        ssh.keepaliveCountMax = std::min(c.serverAliveCountMax, 100);
    }
    ssh.hostKeyPolicy = KnownHostPolicy::Ask;  // never weaker than the default, whatever StrictHostKeyChecking said
    for (const auto& f : c.forwards) {
        st::forwarding::ForwardRule r = f.rule;
        r.id = newId();
        r.enabled = false;
        ssh.forwards.push_back(std::move(r));
    }
    for (const auto& j : c.jumpChain) {
        st::ssh::JumpHop hop = j.hop;
        if (hop.username.empty()) hop.username = defaultUser;
        ssh.jumpChain.push_back(std::move(hop));
    }
    return s;
}

ImportSummary importCandidates(SessionManager& manager, const std::vector<st::sshimport::ImportCandidate>& selected,
                               const ImportOptions& options) {
    ImportSummary summary;
    // name -> existing/imported session, used both for conflicts and for resolving jump hosts
    std::map<std::string, SavedSession> byName;
    if (auto all = manager.listSessions(); all.ok()) {
        for (auto& s : all.value()) {
            if (s.folderId == options.folder) byName[lower(s.name)] = s;
        }
    }
    const auto linkHops = [&](SavedSession& s) {
        for (auto& hop : s.ssh.jumpChain) {
            for (const auto& [name, other] : byName) {
                if (other.protocol == Protocol::Ssh && other.id != s.id && other.ssh.host == hop.host && other.ssh.port == hop.port &&
                    (name == lower(hop.host) || other.ssh.username == hop.username)) {
                    hop.savedSessionId = other.id;  // reuse that session's authentication and stored credential
                    break;
                }
            }
        }
    };
    // Import in two passes so that jump hosts imported in the same run can be referenced by sessions that use them.
    std::vector<std::size_t> pending;
    for (std::size_t i = 0; i < selected.size(); ++i) pending.push_back(i);
    std::vector<ImportOutcome> outcomes(selected.size());
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t i : pending) {
            const auto& c = selected[i];
            ImportOutcome& out = outcomes[i];
            if (pass == 0 && !c.jumpChain.empty()) continue;  // sessions with jump hosts go last
            if (pass == 1 && c.jumpChain.empty()) continue;
            out.alias = c.alias;
            if (!c.importable) {
                out.result = ImportOutcome::Result::Failed;
                out.message = "The host definition is not valid and was not imported";
                continue;
            }
            SavedSession draft = toSavedSession(c, options.defaultUser);
            draft.folderId = options.folder;
            linkHops(draft);
            const auto existing = byName.find(lower(draft.name));
            if (existing != byName.end()) {
                if (options.conflict == ImportConflict::Skip) {
                    out.result = ImportOutcome::Result::SkippedExisting;
                    out.sessionId = existing->second.id;
                    out.message = "A session with this name already exists";
                    continue;
                }
                if (options.conflict == ImportConflict::CreateCopy) {
                    for (int n = 2;; ++n) {
                        const std::string candidate = draft.name + " (" + std::to_string(n) + ")";
                        if (byName.count(lower(candidate)) == 0) {
                            draft.name = candidate;
                            break;
                        }
                    }
                } else {
                    SavedSession replaced = existing->second;
                    replaced.description = draft.description;
                    replaced.ssh = draft.ssh;  // the credential reference lives on the session and is kept as is
                    auto updated = manager.updateSession(std::move(replaced));
                    if (!updated.ok()) {
                        out.result = ImportOutcome::Result::Failed;
                        out.message = updated.error().message;
                        continue;
                    }
                    out.result = ImportOutcome::Result::Replaced;
                    out.sessionId = updated.value().id;
                    byName[lower(updated.value().name)] = updated.value();
                    continue;
                }
                auto created = manager.createSession(std::move(draft));
                if (!created.ok()) {
                    out.result = ImportOutcome::Result::Failed;
                    out.message = created.error().message;
                    continue;
                }
                out.result = ImportOutcome::Result::CreatedCopy;
                out.sessionId = created.value().id;
                out.message = "Imported as '" + created.value().name + "'";
                byName[lower(created.value().name)] = created.value();
                continue;
            }
            auto created = manager.createSession(std::move(draft));
            if (!created.ok()) {
                out.result = ImportOutcome::Result::Failed;
                out.message = created.error().message;
                ST_INFO(kLog, "import of '{}' failed: {}", c.alias, created.error().message);
                continue;
            }
            out.result = ImportOutcome::Result::Created;
            out.sessionId = created.value().id;
            byName[lower(created.value().name)] = created.value();
        }
    }
    summary.outcomes = std::move(outcomes);
    return summary;
}

}  // namespace st::sessions

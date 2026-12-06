#pragma once

#include <optional>
#include <string>
#include <vector>

#include "sessions/Model.h"
#include "sshimport/OpenSshConfig.h"

namespace st::sessions {

class SessionManager;

/// What to do when a session with the imported name already exists (compared case-insensitively, same folder).
enum class ImportConflict {
    Skip,        // leave the existing session untouched
    CreateCopy,  // import under a unique name ("name (2)")
    Replace      // overwrite the existing session's configuration; its id and stored credential stay
};

struct ImportOptions {
    ImportConflict conflict = ImportConflict::Skip;
    std::optional<Id> folder;       // target folder (nullopt = root)
    std::string defaultUser;        // used when the configuration has no User
};

struct ImportOutcome {
    enum class Result { Created, CreatedCopy, Replaced, SkippedExisting, Failed };
    std::string alias;
    Result result = Result::Failed;
    Id sessionId;
    std::string message;  // validation error, or what happened
};

struct ImportSummary {
    std::vector<ImportOutcome> outcomes;
    [[nodiscard]] int count(ImportOutcome::Result r) const;
};

/// OpenSSH candidate -> saved session (pure). Never carries or invents a secret; imported forwarding rules are
/// disabled and the session's "start forwarding on connect" stays off.
[[nodiscard]] SavedSession toSavedSession(const st::sshimport::ImportCandidate& candidate, const std::string& defaultUser);

/// Imports the selected candidates. Jump hosts that match an existing or just-imported session (same name, host and
/// port) refer to it, so its stored credential is reused instead of duplicating sessions; other hops stay explicit.
/// Existing sessions are only ever touched under ImportConflict::Replace, and never their stored credentials.
[[nodiscard]] ImportSummary importCandidates(SessionManager& manager, const std::vector<st::sshimport::ImportCandidate>& selected,
                                             const ImportOptions& options);

}  // namespace st::sessions

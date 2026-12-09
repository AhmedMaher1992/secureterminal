#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "sessions/Model.h"
#include "sessions/Result.h"

namespace st::sessions {

/// Optional probes of the machine. Existence checks produce warnings (a key on a removable drive or a
/// directory that does not exist yet must not make a session unsaveable); structure is always an error.
struct ValidationContext {
    std::function<bool(const std::string& utf8Path)> fileExists;
    std::function<bool(const std::string& utf8Path)> directoryExists;
};

[[nodiscard]] std::vector<Issue> validate(const SavedSession& session, const ValidationContext& context = {});
[[nodiscard]] std::vector<Issue> validate(const TerminalProfile& profile);
[[nodiscard]] std::vector<Issue> validateFolderName(const std::string& name);
/// Macros (Phase 10): name, 1..256 steps, every step from the vocabulary with its limits; wait patterns are compiled and
/// timed like highlight patterns. Buttons: label, and exactly one of macro or text.
[[nodiscard]] std::vector<Issue> validate(const Macro& macro);
[[nodiscard]] std::vector<Issue> validate(const MacroButton& button);
[[nodiscard]] std::vector<Issue> validateSessionName(const std::string& name);

[[nodiscard]] bool hasErrors(const std::vector<Issue>& issues) noexcept;
[[nodiscard]] std::string summarize(const std::vector<Issue>& issues);  // one line per issue

/// True when making `newParent` the parent of `folder` would put `folder` inside its own subtree.
/// Pure: works on a snapshot of the folder list, so the same rule serves the UI, imports and tests.
[[nodiscard]] bool wouldCreateCycle(const std::vector<Folder>& folders, const Id& folder, const std::optional<Id>& newParent);

/// Name without leading/trailing whitespace; used before validation and storage.
/// "COM1".."COM256" (case-insensitive). Nothing else can be opened as a serial port.
[[nodiscard]] bool isValidSerialPortName(const std::string& name);
[[nodiscard]] std::string trimmed(const std::string& text);

}  // namespace st::sessions

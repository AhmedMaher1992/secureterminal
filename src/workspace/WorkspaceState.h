#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "workspace/WorkspaceModel.h"

namespace st::workspace {

/// Versioned JSON for a WorkspaceSnapshot. Contains saved-session ids, local-shell specs, titles, orientations and
/// ratios; by construction nothing else (no secrets, no scrollback, no connection state).
[[nodiscard]] std::string toJson(const WorkspaceSnapshot& snapshot);
[[nodiscard]] std::string toJson(const TabSnapshot& snapshot);

/// Parses untrusted text: malformed, oversized, too deep or structurally invalid input yields nullopt and a reason.
[[nodiscard]] std::optional<WorkspaceSnapshot> workspaceFromJson(std::string_view text, std::string* error = nullptr);
[[nodiscard]] std::optional<TabSnapshot> tabFromJson(std::string_view text, std::string* error = nullptr);

constexpr std::size_t kMaxWorkspaceJsonBytes = 1 << 20;
constexpr int kMaxRestoredTabs = 256;

}  // namespace st::workspace

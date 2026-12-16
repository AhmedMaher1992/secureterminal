#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// The logical structure of the application's terminals: windows with tabs, each tab with a binary split tree whose leaves
// are panes.
// This is the source of truth; Qt widgets only render it. No Qt, no I/O and no transports here, so it is trivially
// testable. Ids are runtime-only, monotonically increasing and never reused, so a stale id can never alias a new object.
namespace st::workspace {

using WindowId = std::uint64_t;
using TabId = std::uint64_t;
using PaneId = std::uint64_t;
using SplitId = std::uint64_t;
constexpr std::uint64_t kNoId = 0;

/// Horizontal: the divider is horizontal and the new pane is placed BELOW the old one.
/// Vertical: the divider is vertical and the new pane is placed to the RIGHT.
enum class SplitDirection { Horizontal, Vertical };

/// Connection state of a pane, derived from the transport's own state machine (never inferred from widgets).
enum class PaneStatus {
    Idle,                 // created, nothing started
    Queued,               // waiting for a free connection slot
    Connecting,
    Authenticating,
    HostKeyVerification,
    Connected,            // transport up, shell not yet running
    Running,
    Disconnecting,
    Disconnected,         // ended (clean or not); the pane stays so it can be reconnected or closed
    Failed
};
[[nodiscard]] const char* toString(PaneStatus status) noexcept;
/// Occupies a connection slot while true.
[[nodiscard]] bool isConnecting(PaneStatus status) noexcept;
/// The terminal is expected to consume keyboard input.
[[nodiscard]] bool isLive(PaneStatus status) noexcept;

enum class PaneKind {
    Unsaved,     // Quick Connect, loopback demo, anything not reproducible from stored data
    Saved,       // launched from a saved session (savedSessionId)
    LocalShell,   // a local shell by spec ("" = the configured default); contains no secrets
    Scratchpad   // a text editor; localSpec is the path of its file (empty: never saved)
};

struct Pane {
    PaneId id = kNoId;
    TabId tab = kNoId;
    PaneKind kind = PaneKind::Unsaved;
    std::string savedSessionId;  // Saved
    std::string localSpec;       // LocalShell
    std::string title;
    PaneStatus status = PaneStatus::Idle;
};

struct LayoutNode {
    SplitId id = kNoId;            // splits only
    PaneId pane = kNoId;           // leaves only (non-zero)
    SplitDirection direction = SplitDirection::Vertical;
    double ratio = 0.5;            // share of `first`, in (0,1); the only size information in the model
    std::unique_ptr<LayoutNode> first;
    std::unique_ptr<LayoutNode> second;
    [[nodiscard]] bool isLeaf() const noexcept { return pane != kNoId; }
};

struct Tab {
    TabId id = kNoId;
    WindowId window = kNoId;
    std::optional<std::string> customTitle;  // runtime rename; never written back to the saved session
    PaneId activePane = kNoId;
    std::uint64_t order = 0;                 // creation order
    std::unique_ptr<LayoutNode> root;
};

/// A main window: an ordered set of tabs (Tab::window), one of them in front.
struct Window {
    WindowId id = kNoId;
    TabId activeTab = kNoId;  // one of its own tabs; kNoId exactly when it has none
};

// ---- snapshots (persistence, closed-tab history). Plain values; contain no secrets and no runtime ids.
struct PaneSnapshot {
    PaneKind kind = PaneKind::LocalShell;
    std::string savedSessionId;
    std::string localSpec;
    std::string title;
};
struct NodeSnapshot {
    bool leaf = true;
    PaneSnapshot pane;
    SplitDirection direction = SplitDirection::Vertical;
    double ratio = 0.5;
    std::unique_ptr<NodeSnapshot> first;
    std::unique_ptr<NodeSnapshot> second;
};
struct TabSnapshot {
    std::optional<std::string> customTitle;
    int activeLeaf = 0;  // index in left-to-right, top-to-bottom order
    std::unique_ptr<NodeSnapshot> root;
};
struct WindowSnapshot {
    int activeTab = 0;
    std::vector<TabSnapshot> tabs;
    std::string geometry;      // opaque to the model: the window system's position data (base64); may be empty
    bool alwaysOnTop = false;
    std::optional<std::vector<std::string>> buttonBars;  // ids of the command folders shown as bars; nullopt: not chosen

    WindowSnapshot() = default;
    // Move-only, like the tab trees in it, and says so (std::vector would claim to be copyable).
    WindowSnapshot(WindowSnapshot&&) noexcept = default;
    WindowSnapshot& operator=(WindowSnapshot&&) noexcept = default;
};
struct WorkspaceSnapshot {
    int version = 2;           // 1 (until 1.0): one window, its tabs at the top level
    int activeWindow = 0;
    std::vector<WindowSnapshot> windows;
    [[nodiscard]] int tabCount() const noexcept {
        std::size_t n = 0;
        for (const auto& w : windows) n += w.tabs.size();
        return static_cast<int>(n);
    }
};

constexpr double kMinRatio = 0.05;
constexpr double kMaxRatio = 0.95;
constexpr int kMaxSnapshotDepth = 32;
constexpr int kMaxPanesPerTab = 64;
constexpr int kMaxWindows = 32;

class Workspace {
public:
    struct Created {
        TabId tab = kNoId;
        PaneId pane = kNoId;
    };
    struct CloseResult {
        TabId tab = kNoId;
        bool tabClosed = false;
        PaneId newActive = kNoId;  // the pane that took focus in the tab (kNoId when the tab closed)
    };
    struct Imported {
        TabId tab = kNoId;
        std::vector<PaneId> panes;  // in layout order
    };

    Workspace();

    // --- windows. There is always at least one; the active one is the window the user worked in last.
    /// nullopt when there are kMaxWindows already.
    std::optional<WindowId> addWindow();
    /// Removes an empty window. False when it still has tabs, or is the only one.
    bool removeWindow(WindowId id);
    bool setActiveWindow(WindowId id);

    // --- tabs. `index` counts inside the tab's window.
    Created createTab(Pane seed, std::optional<std::size_t> index = std::nullopt, WindowId window = kNoId);
    /// Removes the tab; returns the ids of the panes that no longer exist (the caller destroys their terminals).
    std::vector<PaneId> closeTab(TabId id);
    bool moveTab(TabId id, std::size_t newIndex);
    /// The tab keeps its id, panes and layout; it becomes the active tab of `target`, which becomes the active window.
    bool moveTabToWindow(TabId id, WindowId target, std::optional<std::size_t> index = std::nullopt);
    /// Also makes its window the active one.
    bool setActiveTab(TabId id);
    bool renameTab(TabId id, std::optional<std::string> title);

    // --- panes
    /// Splits `target`: the old pane keeps its place and the new pane (from `seed`) becomes the active pane.
    std::optional<PaneId> splitPane(PaneId target, SplitDirection direction, Pane seed);
    /// Removes the pane. The sibling subtree takes the parent's place; closing the only pane closes the tab.
    std::optional<CloseResult> closePane(PaneId id);
    bool focusPane(PaneId id);  // also activates its tab and window
    struct PaneMove {
        TabId from = kNoId;       // the tab the pane left
        bool fromClosed = false;  // it was that tab's only pane, so the tab is gone
        TabId to = kNoId;
        bool created = false;     // `to` is a new tab
    };
    /// Takes the pane (same id) out of its tab into a new tab of `window`. nullopt when it is its tab's only pane and
    /// the tab is in `window` already, or an id is unknown.
    std::optional<PaneMove> movePaneToNewTab(PaneId id, WindowId window, std::optional<std::size_t> index = std::nullopt);
    /// Puts the pane next to `target`, in whichever tab that is: below or right of it, or (`before`) above or left.
    std::optional<PaneMove> movePaneNextTo(PaneId id, PaneId target, SplitDirection direction, bool before = false);
    std::optional<PaneId> focusNext(TabId tab, bool forward);
    bool setSplitRatio(TabId tab, SplitId split, double ratio);

    // --- queries
    /// Every tab of every window (grouped by window, in window order, each group in tab order).
    [[nodiscard]] const std::vector<std::unique_ptr<Tab>>& tabs() const noexcept { return m_tabs; }
    [[nodiscard]] const std::vector<Window>& windows() const noexcept { return m_windows; }
    [[nodiscard]] const Window* window(WindowId id) const;
    [[nodiscard]] std::vector<TabId> windowTabs(WindowId id) const;
    [[nodiscard]] WindowId windowOfPane(PaneId id) const;
    [[nodiscard]] WindowId activeWindowId() const noexcept { return m_activeWindow; }
    [[nodiscard]] const Tab* tab(TabId id) const;
    [[nodiscard]] const Pane* pane(PaneId id) const;
    [[nodiscard]] Pane* pane(PaneId id);
    /// Position inside its own window.
    [[nodiscard]] std::optional<std::size_t> tabIndex(TabId id) const;
    /// The active tab and pane of a window (no argument: of the active window).
    [[nodiscard]] TabId activeTabId(WindowId window = kNoId) const;
    [[nodiscard]] PaneId activePane(WindowId window = kNoId) const;
    [[nodiscard]] std::vector<PaneId> paneOrder(TabId tab) const;
    [[nodiscard]] std::size_t paneCount() const noexcept { return m_panes.size(); }
    [[nodiscard]] std::string displayTitle(TabId tab) const;
    /// Status shown for the tab: its active pane's.
    [[nodiscard]] PaneStatus tabStatus(TabId tab) const;

    // --- persistence helpers
    /// persistableOnly drops Unsaved panes (collapsing their splits); nullopt when nothing remains.
    [[nodiscard]] std::optional<TabSnapshot> snapshotTab(TabId id, bool persistableOnly) const;
    [[nodiscard]] WorkspaceSnapshot snapshot(bool persistableOnly) const;
    /// Creates the tab and its panes (status Idle). nullopt when the snapshot is structurally invalid.
    std::optional<Imported> importTab(const TabSnapshot& snapshot, std::optional<std::size_t> index = std::nullopt,
                                      WindowId window = kNoId);

    /// Checks every structural invariant; nullopt when the workspace is valid, else a description.
    [[nodiscard]] std::optional<std::string> validate() const;

private:
    Tab* mutableTab(TabId id);
    Window* mutableWindow(WindowId id);
    /// Inserts at `index` of its window and makes it active there (and the window active).
    void insertTab(std::unique_ptr<Tab> tab, std::optional<std::size_t> index);
    /// Takes the tab out of the list; its window's next tab becomes active (the one that slides into its place).
    std::unique_ptr<Tab> takeTab(TabId id);
    [[nodiscard]] std::size_t flatIndex(WindowId window, std::size_t index) const;
    /// Removes the pane's leaf (its tab, when it is the only one); the pane's record stays in m_panes.
    std::optional<PaneMove> detachPane(PaneId id);
    PaneId newPaneId() noexcept { return ++m_nextPane; }
    Pane& addPane(Pane seed, TabId tab);

    std::vector<std::unique_ptr<Tab>> m_tabs;
    std::unordered_map<PaneId, Pane> m_panes;
    std::vector<Window> m_windows;
    WindowId m_activeWindow = kNoId;
    std::uint64_t m_nextWindow = 0;
    std::uint64_t m_nextTab = 0;
    std::uint64_t m_nextPane = 0;
    std::uint64_t m_nextSplit = 0;
    std::uint64_t m_nextOrder = 0;
};

}  // namespace st::workspace

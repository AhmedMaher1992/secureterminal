#include "workspace/WorkspaceModel.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_set>
#include <utility>

namespace st::workspace {

const char* toString(PaneStatus status) noexcept {
    switch (status) {
        case PaneStatus::Idle: return "Idle";
        case PaneStatus::Queued: return "Waiting to connect";
        case PaneStatus::Connecting: return "Connecting";
        case PaneStatus::Authenticating: return "Authenticating";
        case PaneStatus::HostKeyVerification: return "Verifying host key";
        case PaneStatus::Connected: return "Connected";
        case PaneStatus::Running: return "Running";
        case PaneStatus::Disconnecting: return "Disconnecting";
        case PaneStatus::Disconnected: return "Disconnected";
        case PaneStatus::Failed: return "Failed";
    }
    return "?";
}

bool isConnecting(PaneStatus s) noexcept {
    return s == PaneStatus::Connecting || s == PaneStatus::Authenticating || s == PaneStatus::HostKeyVerification;
}

bool isLive(PaneStatus s) noexcept {
    return isConnecting(s) || s == PaneStatus::Connected || s == PaneStatus::Running || s == PaneStatus::Idle;
}

namespace {

using Node = LayoutNode;
using Slot = std::unique_ptr<Node>;

Slot makeLeaf(PaneId pane) {
    auto n = std::make_unique<Node>();
    n->pane = pane;
    return n;
}

void collectLeaves(const Node* n, std::vector<PaneId>& out) {
    if (n == nullptr) {
        return;
    }
    if (n->isLeaf()) {
        out.push_back(n->pane);
        return;
    }
    collectLeaves(n->first.get(), out);
    collectLeaves(n->second.get(), out);
}

PaneId firstLeaf(const Node* n) {
    while (n != nullptr && !n->isLeaf()) {
        n = n->first.get();
    }
    return n != nullptr ? n->pane : kNoId;
}

bool splitLeaf(Slot& slot, PaneId target, SplitDirection direction, PaneId added, SplitId splitId, bool before = false) {
    if (slot->isLeaf()) {
        if (slot->pane != target) {
            return false;
        }
        auto split = std::make_unique<Node>();
        split->id = splitId;
        split->direction = direction;
        split->first = std::move(slot);
        split->second = makeLeaf(added);
        if (before) std::swap(split->first, split->second);
        slot = std::move(split);
        return true;
    }
    return splitLeaf(slot->first, target, direction, added, splitId, before) ||
           splitLeaf(slot->second, target, direction, added, splitId, before);
}

// Removes the leaf; the sibling subtree takes the parent's place. `sibling` receives that subtree's first leaf.
bool removeLeaf(Slot& slot, PaneId pane, PaneId& sibling) {
    if (slot->isLeaf()) {
        return false;
    }
    for (Slot* child : {&slot->first, &slot->second}) {
        if ((*child)->isLeaf() && (*child)->pane == pane) {
            Slot keep = std::move(child == &slot->first ? slot->second : slot->first);
            sibling = firstLeaf(keep.get());
            slot = std::move(keep);
            return true;
        }
    }
    return removeLeaf(slot->first, pane, sibling) || removeLeaf(slot->second, pane, sibling);
}

Node* findSplit(Node* n, SplitId id) {
    if (n == nullptr || n->isLeaf()) {
        return nullptr;
    }
    if (n->id == id) {
        return n;
    }
    if (Node* f = findSplit(n->first.get(), id)) {
        return f;
    }
    return findSplit(n->second.get(), id);
}

double clampRatio(double r) noexcept {
    if (!std::isfinite(r)) {
        return 0.5;
    }
    return std::clamp(r, kMinRatio, kMaxRatio);
}

}  // namespace

// --------------------------------------------------------------- windows

Workspace::Workspace() { m_activeWindow = *addWindow(); }

std::optional<WindowId> Workspace::addWindow() {
    if (m_windows.size() >= static_cast<std::size_t>(kMaxWindows)) {
        return std::nullopt;
    }
    m_windows.push_back({++m_nextWindow, kNoId});
    return m_nextWindow;
}

bool Workspace::removeWindow(WindowId id) {
    const Window* w = window(id);
    if (w == nullptr || w->activeTab != kNoId || m_windows.size() < 2) {
        return false;
    }
    std::erase_if(m_windows, [id](const Window& x) { return x.id == id; });
    if (m_activeWindow == id) {
        m_activeWindow = m_windows.back().id;
    }
    return true;
}

bool Workspace::setActiveWindow(WindowId id) {
    if (window(id) == nullptr) {
        return false;
    }
    m_activeWindow = id;
    return true;
}

const Window* Workspace::window(WindowId id) const {
    for (const Window& w : m_windows) {
        if (w.id == id) {
            return &w;
        }
    }
    return nullptr;
}

Window* Workspace::mutableWindow(WindowId id) { return const_cast<Window*>(std::as_const(*this).window(id)); }

std::vector<TabId> Workspace::windowTabs(WindowId id) const {
    std::vector<TabId> out;
    for (const auto& t : m_tabs) {
        if (t->window == id) {
            out.push_back(t->id);
        }
    }
    return out;
}

WindowId Workspace::windowOfPane(PaneId id) const {
    const Pane* p = pane(id);
    const Tab* t = p != nullptr ? tab(p->tab) : nullptr;
    return t != nullptr ? t->window : kNoId;
}

// Where the window's `index`-th tab is, or would be inserted, in the flat list (tabs are grouped in window order).
std::size_t Workspace::flatIndex(WindowId window, std::size_t index) const {
    std::size_t at = 0;
    for (const Window& w : m_windows) {
        const std::size_t count = windowTabs(w.id).size();
        if (w.id == window) {
            return at + std::min(index, count);
        }
        at += count;
    }
    return at;
}

void Workspace::insertTab(std::unique_ptr<Tab> tab, std::optional<std::size_t> index) {
    const std::size_t at = flatIndex(tab->window, index.value_or(m_tabs.size()));
    Window* w = mutableWindow(tab->window);
    w->activeTab = tab->id;
    m_activeWindow = w->id;
    m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(at), std::move(tab));
}

std::unique_ptr<Tab> Workspace::takeTab(TabId id) {
    const std::size_t idx = *tabIndex(id);
    const WindowId windowId = tab(id)->window;
    const std::size_t flat = flatIndex(windowId, idx);
    auto taken = std::move(m_tabs[flat]);
    m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(flat));
    Window* w = mutableWindow(windowId);
    if (w->activeTab == id) {
        // Deterministic: the tab that slides into the closed tab's place, else the last one.
        const auto rest = windowTabs(windowId);
        w->activeTab = rest.empty() ? kNoId : rest[std::min(idx, rest.size() - 1)];
    }
    return taken;
}

// ------------------------------------------------------------------ tabs

Pane& Workspace::addPane(Pane seed, TabId tab) {
    seed.id = newPaneId();
    seed.tab = tab;
    return m_panes.emplace(seed.id, std::move(seed)).first->second;
}

Workspace::Created Workspace::createTab(Pane seed, std::optional<std::size_t> index, WindowId window) {
    auto tab = std::make_unique<Tab>();
    tab->window = this->window(window) != nullptr ? window : m_activeWindow;
    tab->id = ++m_nextTab;
    tab->order = ++m_nextOrder;
    Pane& pane = addPane(std::move(seed), tab->id);
    tab->activePane = pane.id;
    tab->root = makeLeaf(pane.id);
    const Created created{tab->id, pane.id};
    insertTab(std::move(tab), index);
    return created;
}

std::vector<PaneId> Workspace::closeTab(TabId id) {
    if (tab(id) == nullptr) {
        return {};
    }
    std::vector<PaneId> removed = paneOrder(id);
    for (PaneId p : removed) {
        m_panes.erase(p);
    }
    takeTab(id);
    return removed;
}

bool Workspace::moveTab(TabId id, std::size_t newIndex) {
    const auto idx = tabIndex(id);
    if (!idx) {
        return false;
    }
    const WindowId windowId = tab(id)->window;
    newIndex = std::min(newIndex, windowTabs(windowId).size() - 1);
    if (newIndex == *idx) {
        return true;
    }
    const std::size_t from = flatIndex(windowId, *idx);
    auto moving = std::move(m_tabs[from]);
    m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(from));
    // The window's group is one shorter now; its start has not moved.
    const std::size_t to = from - *idx + newIndex;
    m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(to), std::move(moving));
    return true;
}

bool Workspace::moveTabToWindow(TabId id, WindowId target, std::optional<std::size_t> index) {
    const Tab* t = tab(id);
    if (t == nullptr || window(target) == nullptr || t->window == target) {
        return false;
    }
    auto moving = takeTab(id);
    moving->window = target;
    insertTab(std::move(moving), index);
    return true;
}

bool Workspace::setActiveTab(TabId id) {
    const Tab* t = tab(id);
    if (t == nullptr) {
        return false;
    }
    mutableWindow(t->window)->activeTab = id;
    m_activeWindow = t->window;
    return true;
}

bool Workspace::renameTab(TabId id, std::optional<std::string> title) {
    Tab* t = mutableTab(id);
    if (t == nullptr) {
        return false;
    }
    if (title && title->empty()) {
        title.reset();
    }
    t->customTitle = std::move(title);
    return true;
}

// ----------------------------------------------------------------- panes

std::optional<PaneId> Workspace::splitPane(PaneId target, SplitDirection direction, Pane seed) {
    const Pane* existing = pane(target);
    if (existing == nullptr) {
        return std::nullopt;
    }
    Tab* t = mutableTab(existing->tab);
    if (t == nullptr || static_cast<int>(paneOrder(t->id).size()) >= kMaxPanesPerTab) {
        return std::nullopt;
    }
    const TabId tabId = t->id;
    const PaneId added = newPaneId();
    if (!splitLeaf(t->root, target, direction, added, ++m_nextSplit)) {
        return std::nullopt;
    }
    seed.id = added;
    seed.tab = tabId;
    m_panes.emplace(added, std::move(seed));
    t->activePane = added;
    return added;
}

std::optional<Workspace::CloseResult> Workspace::closePane(PaneId id) {
    const Pane* p = pane(id);
    if (p == nullptr) {
        return std::nullopt;
    }
    Tab* t = mutableTab(p->tab);
    if (t == nullptr) {
        return std::nullopt;
    }
    CloseResult result;
    result.tab = t->id;
    if (t->root->isLeaf()) {
        closeTab(t->id);
        result.tabClosed = true;
        return result;
    }
    PaneId sibling = kNoId;
    if (!removeLeaf(t->root, id, sibling)) {
        return std::nullopt;
    }
    m_panes.erase(id);
    if (t->activePane == id) {
        t->activePane = sibling;
    }
    result.newActive = t->activePane;
    return result;
}

bool Workspace::focusPane(PaneId id) {
    const Pane* p = pane(id);
    Tab* t = p != nullptr ? mutableTab(p->tab) : nullptr;
    if (t == nullptr) {
        return false;
    }
    t->activePane = id;
    return setActiveTab(t->id);
}

std::optional<Workspace::PaneMove> Workspace::detachPane(PaneId id) {
    const Pane* p = pane(id);
    Tab* t = p != nullptr ? mutableTab(p->tab) : nullptr;
    if (t == nullptr) {
        return std::nullopt;
    }
    PaneMove move;
    move.from = t->id;
    if (t->root->isLeaf()) {
        move.fromClosed = true;
        takeTab(t->id);
        return move;
    }
    PaneId sibling = kNoId;
    if (!removeLeaf(t->root, id, sibling)) {
        return std::nullopt;
    }
    if (t->activePane == id) {
        t->activePane = sibling;
    }
    return move;
}

std::optional<Workspace::PaneMove> Workspace::movePaneToNewTab(PaneId id, WindowId windowId, std::optional<std::size_t> index) {
    const Pane* p = pane(id);
    if (p == nullptr || window(windowId) == nullptr) {
        return std::nullopt;
    }
    if (const Tab* t = tab(p->tab); t->root->isLeaf() && t->window == windowId) {
        return std::nullopt;  // it has a tab of its own there already
    }
    auto move = detachPane(id);
    if (!move) {
        return std::nullopt;
    }
    auto added = std::make_unique<Tab>();
    added->id = ++m_nextTab;
    added->order = ++m_nextOrder;
    added->window = windowId;
    added->activePane = id;
    added->root = makeLeaf(id);
    move->to = added->id;
    move->created = true;
    pane(id)->tab = added->id;
    insertTab(std::move(added), index);
    return move;
}

std::optional<Workspace::PaneMove> Workspace::movePaneNextTo(PaneId id, PaneId target, SplitDirection direction, bool before) {
    const Pane* p = pane(id);
    const Pane* other = pane(target);
    if (p == nullptr || other == nullptr || id == target) {
        return std::nullopt;
    }
    const TabId to = other->tab;
    if (p->tab != to && static_cast<int>(paneOrder(to).size()) >= kMaxPanesPerTab) {
        return std::nullopt;
    }
    auto move = detachPane(id);
    if (!move) {
        return std::nullopt;
    }
    Tab* t = mutableTab(to);
    (void)splitLeaf(t->root, target, direction, id, ++m_nextSplit, before);  // `target` is a leaf of this tab
    pane(id)->tab = to;
    move->to = to;
    (void)focusPane(id);
    return move;
}

std::optional<PaneId> Workspace::focusNext(TabId tabId, bool forward) {
    Tab* t = mutableTab(tabId);
    if (t == nullptr) {
        return std::nullopt;
    }
    const auto order = paneOrder(tabId);
    const auto it = std::find(order.begin(), order.end(), t->activePane);
    if (it == order.end() || order.empty()) {
        return std::nullopt;
    }
    const std::size_t i = static_cast<std::size_t>(it - order.begin());
    const std::size_t n = order.size();
    t->activePane = order[forward ? (i + 1) % n : (i + n - 1) % n];
    return t->activePane;
}

bool Workspace::setSplitRatio(TabId tabId, SplitId split, double ratio) {
    Tab* t = mutableTab(tabId);
    Node* n = t != nullptr ? findSplit(t->root.get(), split) : nullptr;
    if (n == nullptr || !std::isfinite(ratio)) {
        return false;
    }
    n->ratio = clampRatio(ratio);
    return true;
}

// --------------------------------------------------------------- queries

Tab* Workspace::mutableTab(TabId id) {
    for (auto& t : m_tabs) {
        if (t->id == id) {
            return t.get();
        }
    }
    return nullptr;
}

const Tab* Workspace::tab(TabId id) const {
    for (const auto& t : m_tabs) {
        if (t->id == id) {
            return t.get();
        }
    }
    return nullptr;
}

const Pane* Workspace::pane(PaneId id) const {
    const auto it = m_panes.find(id);
    return it != m_panes.end() ? &it->second : nullptr;
}

Pane* Workspace::pane(PaneId id) {
    const auto it = m_panes.find(id);
    return it != m_panes.end() ? &it->second : nullptr;
}

std::optional<std::size_t> Workspace::tabIndex(TabId id) const {
    const Tab* t = tab(id);
    if (t == nullptr) {
        return std::nullopt;
    }
    const auto order = windowTabs(t->window);
    return static_cast<std::size_t>(std::find(order.begin(), order.end(), id) - order.begin());
}

TabId Workspace::activeTabId(WindowId windowId) const {
    const Window* w = window(windowId != kNoId ? windowId : m_activeWindow);
    return w != nullptr ? w->activeTab : kNoId;
}

PaneId Workspace::activePane(WindowId windowId) const {
    const Tab* t = tab(activeTabId(windowId));
    return t != nullptr ? t->activePane : kNoId;
}

std::vector<PaneId> Workspace::paneOrder(TabId id) const {
    std::vector<PaneId> out;
    if (const Tab* t = tab(id)) {
        collectLeaves(t->root.get(), out);
    }
    return out;
}

std::string Workspace::displayTitle(TabId id) const {
    const Tab* t = tab(id);
    if (t == nullptr) {
        return {};
    }
    if (t->customTitle) {
        return *t->customTitle;
    }
    const Pane* p = pane(t->activePane);
    return p != nullptr && !p->title.empty() ? p->title : std::string("Terminal");
}

PaneStatus Workspace::tabStatus(TabId id) const {
    const Tab* t = tab(id);
    const Pane* p = t != nullptr ? pane(t->activePane) : nullptr;
    return p != nullptr ? p->status : PaneStatus::Idle;
}

// ------------------------------------------------------------- snapshots

namespace {

std::unique_ptr<NodeSnapshot> snapNode(const Node& n, const std::function<const Pane*(PaneId)>& lookup, bool persistableOnly,
                                       std::vector<PaneId>& leaves) {
    if (n.isLeaf()) {
        const Pane* p = lookup(n.pane);
        // A scratchpad is kept as the path of its file; one that was never saved has nothing to keep.
        const bool lost = p != nullptr && (p->kind == PaneKind::Unsaved || (p->kind == PaneKind::Scratchpad && p->localSpec.empty()));
        if (p == nullptr || (persistableOnly && lost)) {
            return nullptr;
        }
        auto s = std::make_unique<NodeSnapshot>();
        s->pane = {p->kind, p->savedSessionId, p->localSpec, p->title};
        leaves.push_back(n.pane);
        return s;
    }
    auto a = snapNode(*n.first, lookup, persistableOnly, leaves);
    auto b = snapNode(*n.second, lookup, persistableOnly, leaves);
    if (a && b) {
        auto s = std::make_unique<NodeSnapshot>();
        s->leaf = false;
        s->direction = n.direction;
        s->ratio = n.ratio;
        s->first = std::move(a);
        s->second = std::move(b);
        return s;
    }
    return a ? std::move(a) : std::move(b);  // one side dropped: the survivor takes the split's place
}

}  // namespace

std::optional<TabSnapshot> Workspace::snapshotTab(TabId id, bool persistableOnly) const {
    const Tab* t = tab(id);
    if (t == nullptr) {
        return std::nullopt;
    }
    std::vector<PaneId> leaves;
    auto root = snapNode(*t->root, [this](PaneId p) { return pane(p); }, persistableOnly, leaves);
    if (!root) {
        return std::nullopt;
    }
    TabSnapshot out;
    out.customTitle = t->customTitle;
    out.root = std::move(root);
    const auto it = std::find(leaves.begin(), leaves.end(), t->activePane);
    out.activeLeaf = it != leaves.end() ? static_cast<int>(it - leaves.begin()) : 0;
    return out;
}

WorkspaceSnapshot Workspace::snapshot(bool persistableOnly) const {
    WorkspaceSnapshot out;
    for (const Window& w : m_windows) {
        WindowSnapshot ws;
        for (TabId id : windowTabs(w.id)) {
            if (auto s = snapshotTab(id, persistableOnly)) {
                if (id == w.activeTab) {
                    ws.activeTab = static_cast<int>(ws.tabs.size());
                }
                ws.tabs.push_back(std::move(*s));
            }
        }
        if (w.id == m_activeWindow) {
            out.activeWindow = static_cast<int>(out.windows.size());
        }
        out.windows.push_back(std::move(ws));  // also an empty one: the caller knows windows by position here
    }
    return out;
}

std::optional<Workspace::Imported> Workspace::importTab(const TabSnapshot& snap, std::optional<std::size_t> index, WindowId window) {
    if (!snap.root) {
        return std::nullopt;
    }
    // Validate first so a malformed snapshot changes nothing.
    int leafCount = 0;
    const std::function<bool(const NodeSnapshot&, int)> check = [&](const NodeSnapshot& n, int depth) {
        if (depth > kMaxSnapshotDepth) {
            return false;
        }
        if (n.leaf) {
            ++leafCount;
            return n.pane.kind != PaneKind::Saved || !n.pane.savedSessionId.empty();
        }
        return n.first && n.second && check(*n.first, depth + 1) && check(*n.second, depth + 1);
    };
    if (!check(*snap.root, 0) || leafCount > kMaxPanesPerTab) {
        return std::nullopt;
    }

    auto tab = std::make_unique<Tab>();
    tab->window = this->window(window) != nullptr ? window : m_activeWindow;
    tab->id = ++m_nextTab;
    tab->order = ++m_nextOrder;
    tab->customTitle = snap.customTitle;
    Imported result;
    result.tab = tab->id;
    const std::function<Slot(const NodeSnapshot&)> build = [&](const NodeSnapshot& n) -> Slot {
        if (n.leaf) {
            Pane seed;
            seed.kind = n.pane.kind;
            seed.savedSessionId = n.pane.savedSessionId;
            seed.localSpec = n.pane.localSpec;
            seed.title = n.pane.title;
            const Pane& p = addPane(std::move(seed), result.tab);
            result.panes.push_back(p.id);
            return makeLeaf(p.id);
        }
        auto split = std::make_unique<Node>();
        split->id = ++m_nextSplit;
        split->direction = n.direction;
        split->ratio = clampRatio(n.ratio);
        split->first = build(*n.first);
        split->second = build(*n.second);
        return split;
    };
    tab->root = build(*snap.root);
    const int active = std::clamp(snap.activeLeaf, 0, static_cast<int>(result.panes.size()) - 1);
    tab->activePane = result.panes[static_cast<std::size_t>(active)];
    insertTab(std::move(tab), index);
    return result;
}

// ------------------------------------------------------------ validation

std::optional<std::string> Workspace::validate() const {
    std::unordered_set<TabId> tabIds;
    std::unordered_set<PaneId> seen;
    std::unordered_set<SplitId> splitIds;
    std::optional<std::string> problem;
    const auto fail = [&](std::string m) {
        if (!problem) {
            problem = std::move(m);
        }
    };
    for (const auto& t : m_tabs) {
        if (!tabIds.insert(t->id).second) {
            fail("duplicate tab id");
        }
        if (!t->root) {
            fail("tab without a layout");
            continue;
        }
        std::vector<PaneId> leaves;
        const std::function<void(const Node&)> walk = [&](const Node& n) {
            if (n.isLeaf()) {
                if (n.first || n.second) {
                    fail("leaf with children");
                }
                const Pane* p = pane(n.pane);
                if (p == nullptr) {
                    fail("leaf references a missing pane");
                } else if (p->tab != t->id) {
                    fail("pane belongs to another tab");
                }
                if (!seen.insert(n.pane).second) {
                    fail("pane appears twice");
                }
                leaves.push_back(n.pane);
                return;
            }
            if (!n.first || !n.second) {
                fail("split without two children");
                return;
            }
            if (n.id == kNoId || !splitIds.insert(n.id).second) {
                fail("split id missing or duplicated");
            }
            if (!(n.ratio >= kMinRatio && n.ratio <= kMaxRatio)) {
                fail("split ratio out of range");
            }
            walk(*n.first);
            walk(*n.second);
        };
        walk(*t->root);
        if (std::find(leaves.begin(), leaves.end(), t->activePane) == leaves.end()) {
            fail("active pane is not in its tab");
        }
    }
    if (seen.size() != m_panes.size()) {
        fail("pane table and layouts disagree");
    }
    if (m_windows.empty() || window(m_activeWindow) == nullptr) {
        fail("active window is invalid");
    }
    std::unordered_set<WindowId> windowIds;
    std::vector<TabId> grouped;
    for (const Window& w : m_windows) {
        if (w.id == kNoId || !windowIds.insert(w.id).second) {
            fail("window id missing or duplicated");
        }
        const auto own = windowTabs(w.id);
        grouped.insert(grouped.end(), own.begin(), own.end());
        if (own.empty() ? w.activeTab != kNoId : std::find(own.begin(), own.end(), w.activeTab) == own.end()) {
            fail("active tab is invalid");
        }
    }
    if (grouped.size() != m_tabs.size()) {
        fail("a tab belongs to no window");
    } else if (!std::equal(grouped.begin(), grouped.end(), m_tabs.begin(), [](TabId id, const auto& t) { return t->id == id; })) {
        fail("tabs are not grouped by window");
    }
    return problem;
}

}  // namespace st::workspace

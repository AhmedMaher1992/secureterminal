#include "workspace/WorkspaceModel.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_set>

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

bool splitLeaf(Slot& slot, PaneId target, SplitDirection direction, PaneId added, SplitId splitId) {
    if (slot->isLeaf()) {
        if (slot->pane != target) {
            return false;
        }
        auto split = std::make_unique<Node>();
        split->id = splitId;
        split->direction = direction;
        split->first = std::move(slot);
        split->second = makeLeaf(added);
        slot = std::move(split);
        return true;
    }
    return splitLeaf(slot->first, target, direction, added, splitId) || splitLeaf(slot->second, target, direction, added, splitId);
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

// ------------------------------------------------------------------ tabs

Pane& Workspace::addPane(Pane seed, TabId tab) {
    seed.id = newPaneId();
    seed.tab = tab;
    return m_panes.emplace(seed.id, std::move(seed)).first->second;
}

Workspace::Created Workspace::createTab(Pane seed, std::optional<std::size_t> index) {
    auto tab = std::make_unique<Tab>();
    tab->id = ++m_nextTab;
    tab->order = ++m_nextOrder;
    Pane& pane = addPane(std::move(seed), tab->id);
    tab->activePane = pane.id;
    tab->root = makeLeaf(pane.id);
    const Created created{tab->id, pane.id};
    const std::size_t at = std::min(index.value_or(m_tabs.size()), m_tabs.size());
    m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(at), std::move(tab));
    m_activeTab = created.tab;
    return created;
}

std::vector<PaneId> Workspace::closeTab(TabId id) {
    const auto idx = tabIndex(id);
    if (!idx) {
        return {};
    }
    std::vector<PaneId> removed = paneOrder(id);
    for (PaneId p : removed) {
        m_panes.erase(p);
    }
    m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(*idx));
    if (m_activeTab == id) {
        // Deterministic: the tab that slides into the closed tab's place, else the last one.
        m_activeTab = m_tabs.empty() ? kNoId : m_tabs[std::min(*idx, m_tabs.size() - 1)]->id;
    }
    return removed;
}

bool Workspace::moveTab(TabId id, std::size_t newIndex) {
    const auto idx = tabIndex(id);
    if (!idx || m_tabs.empty()) {
        return false;
    }
    newIndex = std::min(newIndex, m_tabs.size() - 1);
    if (newIndex == *idx) {
        return true;
    }
    auto moving = std::move(m_tabs[*idx]);
    m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(*idx));
    m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(newIndex), std::move(moving));
    return true;
}

bool Workspace::setActiveTab(TabId id) {
    if (tab(id) == nullptr) {
        return false;
    }
    m_activeTab = id;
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
    m_activeTab = t->id;
    return true;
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
    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i]->id == id) {
            return i;
        }
    }
    return std::nullopt;
}

PaneId Workspace::activePane() const {
    const Tab* t = tab(m_activeTab);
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
        if (p == nullptr || (persistableOnly && p->kind == PaneKind::Unsaved)) {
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
    int activeIndex = 0;
    for (const auto& t : m_tabs) {
        if (auto s = snapshotTab(t->id, persistableOnly)) {
            if (t->id == m_activeTab) {
                activeIndex = static_cast<int>(out.tabs.size());
            }
            out.tabs.push_back(std::move(*s));
        }
    }
    out.activeTab = activeIndex;
    return out;
}

std::optional<Workspace::Imported> Workspace::importTab(const TabSnapshot& snap, std::optional<std::size_t> index) {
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
    const std::size_t at = std::min(index.value_or(m_tabs.size()), m_tabs.size());
    m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(at), std::move(tab));
    m_activeTab = result.tab;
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
    if (m_tabs.empty() ? m_activeTab != kNoId : tab(m_activeTab) == nullptr) {
        fail("active tab is invalid");
    }
    return problem;
}

}  // namespace st::workspace

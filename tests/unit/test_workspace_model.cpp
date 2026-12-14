// Pure tests of the workspace model (no Qt widgets): tabs, split trees, focus, snapshots and JSON.
#include <QtTest>
#include <random>
#include <set>

#include "workspace/WorkspaceModel.h"
#include "workspace/WorkspaceState.h"

using namespace st::workspace;

namespace {

Pane local(const char* title = "shell") {
    Pane p;
    p.kind = PaneKind::LocalShell;
    p.title = title;
    return p;
}
Pane saved(const char* id, const char* title = "srv") {
    Pane p;
    p.kind = PaneKind::Saved;
    p.savedSessionId = id;
    p.title = title;
    return p;
}
Pane unsaved(const char* title = "qc") {
    Pane p;
    p.title = title;
    return p;
}

}  // namespace

class WorkspaceModelTest : public QObject {
    Q_OBJECT
private slots:
    void emptyWorkspaceIsValid() {
        Workspace w;
        QVERIFY(!w.validate());
        QCOMPARE(w.activeTabId(), kNoId);
        QCOMPARE(w.activePane(), kNoId);
        QVERIFY(!w.closePane(42));
        QVERIFY(w.closeTab(42).empty());
    }

    void createAndCloseTabs() {
        Workspace w;
        const auto a = w.createTab(local("A"));
        const auto b = w.createTab(local("B"));
        const auto c = w.createTab(local("C"));
        QCOMPARE(w.tabs().size(), size_t(3));
        QCOMPARE(w.activeTabId(), c.tab);
        QVERIFY(!w.validate());
        QVERIFY(w.setActiveTab(b.tab));
        // closing the active middle tab activates the one that slides into its place
        const auto removed = w.closeTab(b.tab);
        QCOMPARE(removed.size(), size_t(1));
        QCOMPARE(w.activeTabId(), c.tab);
        QVERIFY(w.pane(b.pane) == nullptr);
        // closing the last (active) tab activates the new last one
        w.closeTab(c.tab);
        QCOMPARE(w.activeTabId(), a.tab);
        w.closeTab(a.tab);
        QCOMPARE(w.activeTabId(), kNoId);
        QCOMPARE(w.paneCount(), size_t(0));
        QVERIFY(!w.validate());
    }

    void idsAreNeverReused() {
        Workspace w;
        const auto a = w.createTab(local());
        w.closeTab(a.tab);
        const auto b = w.createTab(local());
        QVERIFY(b.tab != a.tab);
        QVERIFY(b.pane != a.pane);
        QVERIFY(w.pane(a.pane) == nullptr);
    }

    void reorderTabs() {
        Workspace w;
        const auto a = w.createTab(local("A"));
        const auto b = w.createTab(local("B"));
        const auto c = w.createTab(local("C"));
        QVERIFY(w.moveTab(a.tab, 2));
        QCOMPARE(w.tabs()[0]->id, b.tab);
        QCOMPARE(w.tabs()[2]->id, a.tab);
        QVERIFY(w.moveTab(c.tab, 0));
        QCOMPARE(w.tabs()[0]->id, c.tab);
        QVERIFY(w.moveTab(c.tab, 99));  // clamped
        QCOMPARE(w.tabs()[2]->id, c.tab);
        QVERIFY(!w.moveTab(12345, 0));
        QVERIFY(!w.validate());
        // creation order is independent of position
        QVERIFY(w.tab(a.tab)->order < w.tab(c.tab)->order);
    }

    void splitHorizontalAndVertical() {
        Workspace w;
        const auto t = w.createTab(local("A"));
        const auto below = w.splitPane(t.pane, SplitDirection::Horizontal, local("B"));
        QVERIFY(below);
        QCOMPARE(w.activePane(), *below);
        const Tab* tab = w.tab(t.tab);
        QVERIFY(!tab->root->isLeaf());
        QCOMPARE(tab->root->direction, SplitDirection::Horizontal);
        QCOMPARE(tab->root->first->pane, t.pane);
        QCOMPARE(tab->root->second->pane, *below);
        QCOMPARE(tab->root->ratio, 0.5);
        QVERIFY(!w.validate());
    }

    void nestedSplitsRepresentTheExampleLayout() {
        // A over (B | C)
        Workspace w;
        const auto t = w.createTab(local("A"));
        const auto b = *w.splitPane(t.pane, SplitDirection::Horizontal, local("B"));
        const auto c = *w.splitPane(b, SplitDirection::Vertical, local("C"));
        const Tab* tab = w.tab(t.tab);
        QCOMPARE(tab->root->direction, SplitDirection::Horizontal);
        QVERIFY(tab->root->first->isLeaf());
        QCOMPARE(tab->root->second->direction, SplitDirection::Vertical);
        QCOMPARE(tab->root->second->first->pane, b);
        QCOMPARE(tab->root->second->second->pane, c);
        const std::vector<PaneId> expected{t.pane, b, c};
        QCOMPARE(w.paneOrder(t.tab), expected);
        QVERIFY(!w.validate());
    }

    void deepNestingWorks() {
        Workspace w;
        const auto t = w.createTab(local());
        PaneId p = t.pane;
        for (int i = 0; i < 20; ++i) {
            p = *w.splitPane(p, i % 2 ? SplitDirection::Horizontal : SplitDirection::Vertical, local());
        }
        QCOMPARE(w.paneOrder(t.tab).size(), size_t(21));
        QVERIFY(!w.validate());
    }

    void paneLimitIsEnforced() {
        Workspace w;
        const auto t = w.createTab(local());
        PaneId p = t.pane;
        for (int i = 1; i < kMaxPanesPerTab; ++i) {
            auto n = w.splitPane(p, SplitDirection::Vertical, local());
            QVERIFY(n);
            p = *n;
        }
        QVERIFY(!w.splitPane(p, SplitDirection::Vertical, local()));
        QVERIFY(!w.validate());
    }

    void closingAPaneCollapsesTheSplit() {
        Workspace w;
        const auto t = w.createTab(local("A"));
        const auto b = *w.splitPane(t.pane, SplitDirection::Horizontal, local("B"));
        const auto c = *w.splitPane(b, SplitDirection::Vertical, local("C"));
        // close B (inner split collapses to C)
        auto r = w.closePane(b);
        QVERIFY(r && !r->tabClosed);
        QVERIFY(w.pane(b) == nullptr);
        const Tab* tab = w.tab(t.tab);
        QCOMPARE(tab->root->direction, SplitDirection::Horizontal);
        QCOMPARE(tab->root->second->pane, c);
        QVERIFY(!w.validate());
        // close A: the root becomes the single leaf C
        r = w.closePane(t.pane);
        QVERIFY(r && !r->tabClosed);
        QVERIFY(w.tab(t.tab)->root->isLeaf());
        QCOMPARE(w.tab(t.tab)->activePane, c);
        // closing the only pane closes the tab
        r = w.closePane(c);
        QVERIFY(r && r->tabClosed);
        QCOMPARE(w.tabs().size(), size_t(0));
        QVERIFY(!w.validate());
    }

    void closingTheActivePaneChoosesADeterministicReplacement() {
        Workspace w;
        const auto t = w.createTab(local("A"));
        const auto b = *w.splitPane(t.pane, SplitDirection::Vertical, local("B"));
        QCOMPARE(w.activePane(), b);
        const auto r = w.closePane(b);
        QCOMPARE(r->newActive, t.pane);
        QCOMPARE(w.activePane(), t.pane);
        // closing a non-active pane keeps the active one
        const auto c = *w.splitPane(t.pane, SplitDirection::Vertical, local("C"));
        QVERIFY(w.focusPane(t.pane));
        const auto r2 = w.closePane(c);
        QCOMPARE(r2->newActive, t.pane);
    }

    void focusNextAndPreviousWrap() {
        Workspace w;
        const auto t = w.createTab(local("A"));
        const auto b = *w.splitPane(t.pane, SplitDirection::Vertical, local("B"));
        const auto c = *w.splitPane(b, SplitDirection::Horizontal, local("C"));
        QVERIFY(w.focusPane(t.pane));
        QCOMPARE(*w.focusNext(t.tab, true), b);
        QCOMPARE(*w.focusNext(t.tab, true), c);
        QCOMPARE(*w.focusNext(t.tab, true), t.pane);
        QCOMPARE(*w.focusNext(t.tab, false), c);
        QVERIFY(!w.focusNext(999, true));
    }

    void focusPaneActivatesItsTab() {
        Workspace w;
        const auto a = w.createTab(local("A"));
        const auto b = w.createTab(local("B"));
        QCOMPARE(w.activeTabId(), b.tab);
        QVERIFY(w.focusPane(a.pane));
        QCOMPARE(w.activeTabId(), a.tab);
        QVERIFY(!w.focusPane(777));
    }

    void splitRatiosAreClampedAndValidated() {
        Workspace w;
        const auto t = w.createTab(local());
        QVERIFY(w.splitPane(t.pane, SplitDirection::Vertical, local()));
        const SplitId s = w.tab(t.tab)->root->id;
        QVERIFY(w.setSplitRatio(t.tab, s, 0.3));
        QCOMPARE(w.tab(t.tab)->root->ratio, 0.3);
        QVERIFY(w.setSplitRatio(t.tab, s, 0.0));
        QCOMPARE(w.tab(t.tab)->root->ratio, kMinRatio);
        QVERIFY(w.setSplitRatio(t.tab, s, 5.0));
        QCOMPARE(w.tab(t.tab)->root->ratio, kMaxRatio);
        QVERIFY(!w.setSplitRatio(t.tab, s, std::nan("")));
        QVERIFY(!w.setSplitRatio(t.tab, 99999, 0.5));
        QVERIFY(!w.validate());
    }

    void closingTabRemovesAllItsPanes() {
        Workspace w;
        const auto t = w.createTab(local());
        const auto b = *w.splitPane(t.pane, SplitDirection::Vertical, local());
        const auto other = w.createTab(local());
        const auto removed = w.closeTab(t.tab);
        QCOMPARE(removed.size(), size_t(2));
        QVERIFY(w.pane(t.pane) == nullptr && w.pane(b) == nullptr);
        QCOMPARE(w.paneCount(), size_t(1));
        QVERIFY(w.pane(other.pane) != nullptr);
        QVERIFY(!w.validate());
    }

    void renameIsRuntimeOnly() {
        Workspace w;
        const auto t = w.createTab(saved("id-1", "Production"));
        QCOMPARE(QString::fromStdString(w.displayTitle(t.tab)), QStringLiteral("Production"));
        QVERIFY(w.renameTab(t.tab, "Scratch"));
        QCOMPARE(QString::fromStdString(w.displayTitle(t.tab)), QStringLiteral("Scratch"));
        QCOMPARE(QString::fromStdString(w.pane(t.pane)->title), QStringLiteral("Production"));
        QVERIFY(w.renameTab(t.tab, std::string()));  // empty clears the override
        QCOMPARE(QString::fromStdString(w.displayTitle(t.tab)), QStringLiteral("Production"));
    }

    void sameSavedSessionTwiceGivesIndependentPanes() {
        Workspace w;
        const auto a = w.createTab(saved("same"));
        const auto b = w.createTab(saved("same"));
        QVERIFY(a.pane != b.pane);
        QVERIFY(a.tab != b.tab);
        w.closeTab(a.tab);
        QVERIFY(w.pane(b.pane) != nullptr);
        QVERIFY(!w.validate());
    }

    void statusHelpers() {
        QVERIFY(isConnecting(PaneStatus::Authenticating));
        QVERIFY(!isConnecting(PaneStatus::Running));
        QVERIFY(isLive(PaneStatus::Running));
        QVERIFY(!isLive(PaneStatus::Disconnected));
        QVERIFY(!isLive(PaneStatus::Failed));
        QCOMPARE(QString::fromLatin1(toString(PaneStatus::HostKeyVerification)), QStringLiteral("Verifying host key"));
    }

    // ---------------------------------------------------------------- snapshots

    void snapshotDropsUnsavedPanesAndCollapsesSplits() {
        Workspace w;
        const auto t = w.createTab(saved("s1"));
        const auto q = *w.splitPane(t.pane, SplitDirection::Vertical, unsaved());
        const auto l = *w.splitPane(q, SplitDirection::Horizontal, local("pwsh"));
        Q_UNUSED(l);
        const auto snap = w.snapshotTab(t.tab, true);
        QVERIFY(snap && snap->root);
        QVERIFY(!snap->root->leaf);  // saved | local remain
        QVERIFY(snap->root->first->leaf && snap->root->second->leaf);
        QCOMPARE(snap->root->first->pane.savedSessionId, std::string("s1"));
        QCOMPARE(snap->root->second->pane.localSpec, std::string());
        const auto full = w.snapshotTab(t.tab, false);
        QVERIFY(!full->root->second->leaf);  // nothing dropped
    }

    void snapshotOfOnlyUnsavedIsEmpty() {
        Workspace w;
        const auto t = w.createTab(unsaved());
        QVERIFY(!w.snapshotTab(t.tab, true));
        QCOMPARE(w.snapshot(true).tabCount(), 0);
    }

    void jsonRoundTripKeepsLayoutOrderAndActiveState() {
        Workspace w;
        const auto t1 = w.createTab(saved("s1", "One"));
        const auto b = *w.splitPane(t1.pane, SplitDirection::Horizontal, saved("s2", "Two"));
        const auto c = *w.splitPane(b, SplitDirection::Vertical, local("pwsh"));
        QVERIFY(w.setSplitRatio(t1.tab, w.tab(t1.tab)->root->id, 0.3));
        QVERIFY(w.renameTab(t1.tab, "Custom"));
        QVERIFY(w.focusPane(b));
        const auto t2 = w.createTab(local("cmd"));
        Q_UNUSED(c);
        Q_UNUSED(t2);
        QVERIFY(w.setActiveTab(t1.tab));

        const std::string json = toJson(w.snapshot(true));
        std::string error;
        const auto parsed = workspaceFromJson(json, &error);
        QVERIFY2(parsed, error.c_str());
        QCOMPARE(parsed->windows.size(), size_t(1));
        QCOMPARE(parsed->tabCount(), 2);
        QCOMPARE(parsed->windows[0].activeTab, 0);

        Workspace r;
        for (const auto& t : parsed->windows[0].tabs) {
            QVERIFY(r.importTab(t));
        }
        QVERIFY(!r.validate());
        const Tab* rt = r.tabs()[0].get();
        QCOMPARE(QString::fromStdString(r.displayTitle(rt->id)), QStringLiteral("Custom"));
        QCOMPARE(rt->root->ratio, 0.3);
        QCOMPARE(rt->root->direction, SplitDirection::Horizontal);
        QCOMPARE(rt->root->second->direction, SplitDirection::Vertical);
        const auto order = r.paneOrder(rt->id);
        QCOMPARE(order.size(), size_t(3));
        QCOMPARE(r.pane(order[0])->savedSessionId, std::string("s1"));
        QCOMPARE(r.pane(order[1])->savedSessionId, std::string("s2"));
        QCOMPARE(r.pane(order[2])->kind, PaneKind::LocalShell);
        QCOMPARE(rt->activePane, order[1]);  // the focused pane survives
    }

    void jsonContainsNoRuntimeOrSecretFields() {
        Workspace w;
        const auto t = w.createTab(saved("uuid-1", "Prod"));
        w.pane(t.pane)->status = PaneStatus::Running;
        const std::string json = toJson(w.snapshot(true));
        for (const char* forbidden : {"password", "passphrase", "secret", "Running", "status", "scrollback"}) {
            QVERIFY2(json.find(forbidden) == std::string::npos, forbidden);
        }
    }

    void malformedWorkspaceIsRejectedNotCrashed() {
        std::string error;
        for (const char* bad : {"", "not json", "[]", "{}", "{\"version\":3,\"tabs\":[]}", "{\"version\":2,\"tabs\":[]}", "{\"version\":1}",
                                "{\"version\":2,\"windows\":[3]}", "{\"version\":2,\"windows\":[{}]}",
                                "{\"version\":2,\"windows\":[{\"tabs\":[{\"layout\":{\"type\":\"warp\"}}]}]}",
                                "{\"version\":1,\"tabs\":[1]}",
                                "{\"version\":1,\"tabs\":[{\"layout\":{\"type\":\"saved\"}}]}",
                                "{\"version\":1,\"tabs\":[{\"layout\":{\"type\":\"split\",\"direction\":\"sideways\"}}]}",
                                "{\"version\":1,\"tabs\":[{\"layout\":{\"type\":\"split\",\"direction\":\"vertical\"}}]}",
                                "{\"version\":1,\"tabs\":[{\"layout\":{\"type\":\"warp\"}}]}"}) {
            QVERIFY2(!workspaceFromJson(bad, &error), bad);
            QVERIFY(!error.empty());
        }
    }

    void tooDeepAndTooLargeInputIsRejected() {
        std::string deep = "{\"type\":\"local\",\"shell\":\"\"}";
        for (int i = 0; i < 60; ++i) {
            deep = "{\"type\":\"split\",\"direction\":\"vertical\",\"ratio\":0.5,\"first\":" + deep + ",\"second\":{\"type\":\"local\"}}";
        }
        const std::string json = "{\"version\":1,\"tabs\":[{\"layout\":" + deep + "}]}";
        std::string error;
        QVERIFY(!workspaceFromJson(json, &error));
        QVERIFY(!workspaceFromJson(std::string(kMaxWorkspaceJsonBytes + 1, ' '), &error));
    }

    void emptyWorkspaceRoundTrips() {
        const auto parsed = workspaceFromJson(toJson(Workspace().snapshot(true)));
        QVERIFY(parsed);
        QCOMPARE(parsed->tabCount(), 0);
    }

    void outOfRangeRatioIsClampedOnLoad() {
        const char* json = "{\"version\":1,\"tabs\":[{\"layout\":{\"type\":\"split\",\"direction\":\"vertical\",\"ratio\":7,"
                           "\"first\":{\"type\":\"local\"},\"second\":{\"type\":\"local\"}}}]}";
        const auto parsed = workspaceFromJson(json);
        QVERIFY(parsed);
        Workspace w;
        const auto imported = w.importTab(parsed->windows[0].tabs[0]);
        QVERIFY(imported);
        QCOMPARE(w.tab(imported->tab)->root->ratio, kMaxRatio);
        QVERIFY(!w.validate());
    }

    void importOfInvalidSnapshotChangesNothing() {
        Workspace w;
        TabSnapshot bad;
        QVERIFY(!w.importTab(bad));
        TabSnapshot half;
        half.root = std::make_unique<NodeSnapshot>();
        half.root->leaf = false;  // no children
        QVERIFY(!w.importTab(half));
        QCOMPARE(w.tabs().size(), size_t(0));
        QCOMPARE(w.paneCount(), size_t(0));
    }

    // ------------------------------------------------------- several windows (Phase 15)

    void windowsHaveTheirOwnTabsAndActiveTab() {
        Workspace w;
        const WindowId first = w.activeWindowId();
        const auto a = w.createTab(local("A"));
        const auto b = w.createTab(local("B"));
        const WindowId second = *w.addWindow();
        QCOMPARE(w.activeWindowId(), first);  // adding a window does not switch to it
        QVERIFY(!w.validate());
        const auto c = w.createTab(local("C"), std::nullopt, second);
        QCOMPARE(w.activeWindowId(), second);
        QCOMPARE(w.tab(c.tab)->window, second);
        QCOMPARE(w.windowTabs(first), (std::vector<TabId>{a.tab, b.tab}));
        QCOMPARE(w.windowTabs(second), (std::vector<TabId>{c.tab}));
        QCOMPARE(w.activeTabId(first), b.tab);
        QCOMPARE(w.activeTabId(), c.tab);
        QCOMPARE(w.activePane(first), b.pane);
        QCOMPARE(*w.tabIndex(c.tab), size_t(0));  // counted inside its own window
        // Closing the last tab of a window keeps the window, empty.
        QVERIFY(!w.closeTab(c.tab).empty());
        QCOMPARE(w.activeTabId(second), kNoId);
        QVERIFY(!w.validate());
        QVERIFY(!w.removeWindow(first));  // it has tabs
        QVERIFY(w.removeWindow(second));
        QCOMPARE(w.activeWindowId(), first);
        w.closeTab(a.tab);
        w.closeTab(b.tab);
        QVERIFY(!w.removeWindow(first));  // there is always one
        QVERIFY(!w.validate());
    }

    void movingATabKeepsItsPanesAndLayout() {
        Workspace w;
        const WindowId first = w.activeWindowId();
        const auto a = w.createTab(local("A"));
        const auto b = w.createTab(local("B"));
        const PaneId b2 = *w.splitPane(b.pane, SplitDirection::Vertical, saved("s1", "two"));
        QVERIFY(w.renameTab(b.tab, "mine"));
        const WindowId second = *w.addWindow();
        const auto c = w.createTab(local("C"), std::nullopt, second);
        QVERIFY(w.moveTabToWindow(b.tab, second, 0));
        QVERIFY(!w.validate());
        QCOMPARE(w.windowTabs(second), (std::vector<TabId>{b.tab, c.tab}));
        QCOMPARE(w.paneOrder(b.tab), (std::vector<PaneId>{b.pane, b2}));
        QCOMPARE(QString::fromStdString(w.displayTitle(b.tab)), QStringLiteral("mine"));
        QCOMPARE(w.windowOfPane(b2), second);
        QCOMPARE(w.activeTabId(second), b.tab);
        QCOMPARE(w.activeTabId(first), a.tab);  // the neighbour took over where it left
        QCOMPARE(w.activeWindowId(), second);
        QVERIFY(!w.moveTabToWindow(b.tab, second));  // it is there already
        QVERIFY(!w.moveTabToWindow(b.tab, 99));
        QVERIFY(!w.moveTabToWindow(99, first));
    }

    void movingPanesBetweenTabsAndWindows() {
        Workspace w;
        const auto a = w.createTab(local("A"));
        const PaneId a2 = *w.splitPane(a.pane, SplitDirection::Vertical, local("A2"));
        const WindowId first = w.activeWindowId();
        const WindowId second = *w.addWindow();
        // Out of a split into a tab of its own in another window: the sibling takes the split's place.
        const auto m = w.movePaneToNewTab(a2, second);
        QVERIFY(m && !m->fromClosed && m->created);
        QCOMPARE(m->from, a.tab);
        QCOMPARE(w.paneOrder(a.tab), (std::vector<PaneId>{a.pane}));
        QCOMPARE(w.paneOrder(m->to), (std::vector<PaneId>{a2}));
        QCOMPARE(w.windowOfPane(a2), second);
        QVERIFY(!w.validate());
        QVERIFY(!w.movePaneToNewTab(a2, second));  // it already has a tab of its own there
        // Back next to the other pane, above it: its tab closes.
        const auto back = w.movePaneNextTo(a2, a.pane, SplitDirection::Horizontal, true);
        QVERIFY(back && back->fromClosed && !back->created);
        QCOMPARE(w.paneOrder(a.tab), (std::vector<PaneId>{a2, a.pane}));
        QCOMPARE(w.tab(a.tab)->root->direction, SplitDirection::Horizontal);
        QCOMPARE(w.activePane(first), a2);
        QCOMPARE(w.activeTabId(second), kNoId);
        QVERIFY(!w.validate());
        // Inside one tab: the pane changes sides.
        QVERIFY(w.movePaneNextTo(a2, a.pane, SplitDirection::Vertical, false));
        QCOMPARE(w.paneOrder(a.tab), (std::vector<PaneId>{a.pane, a2}));
        QVERIFY(!w.movePaneNextTo(a2, a2, SplitDirection::Vertical));
        QVERIFY(!w.movePaneNextTo(a2, 99, SplitDirection::Vertical));
        QVERIFY(!w.validate());
    }

    void aFullTabTakesNoFurtherPane() {
        Workspace w;
        const auto full = w.createTab(local());
        PaneId last = full.pane;
        for (int i = 1; i < kMaxPanesPerTab; ++i) last = *w.splitPane(last, SplitDirection::Vertical, local());
        const auto other = w.createTab(local());
        QVERIFY(!w.movePaneNextTo(other.pane, full.pane, SplitDirection::Vertical));
        QCOMPARE(w.tabs().size(), size_t(2));  // and nothing was lost
        QVERIFY(!w.validate());
        // Moving inside the full tab is fine: the number of panes stays.
        QVERIFY(w.movePaneNextTo(last, full.pane, SplitDirection::Horizontal));
        QVERIFY(!w.validate());
    }

    void randomOperationsKeepEveryInvariant() {
        std::mt19937 rng(20261214);
        const auto pick = [&rng](std::size_t n) { return static_cast<std::size_t>(rng() % n); };
        for (int round = 0; round < 40; ++round) {
            Workspace w;
            std::set<PaneId> alive;
            for (int step = 0; step < 250; ++step) {
                std::vector<PaneId> panes(alive.begin(), alive.end());
                const PaneId pane = panes.empty() ? kNoId : panes[pick(panes.size())];
                const PaneId other = panes.empty() ? kNoId : panes[pick(panes.size())];
                const WindowId window = w.windows()[pick(w.windows().size())].id;
                const auto dir = pick(2) == 0 ? SplitDirection::Horizontal : SplitDirection::Vertical;
                switch (pick(10)) {
                    case 0:
                    case 1: alive.insert(w.createTab(local(), pick(4), window).pane); break;
                    case 2:
                    case 3:
                        if (const auto p = w.splitPane(pane, dir, saved("x"))) alive.insert(*p);
                        break;
                    case 4: (void)w.movePaneToNewTab(pane, window, pick(4)); break;
                    case 5: (void)w.movePaneNextTo(pane, other, dir, pick(2) == 0); break;
                    case 6:
                        if (pane != kNoId) (void)w.moveTabToWindow(w.pane(pane)->tab, window, pick(4));
                        break;
                    case 7: (void)w.addWindow(); break;
                    case 8: (void)w.removeWindow(window); break;
                    case 9:
                        if (pick(2) == 0 && pane != kNoId) {
                            for (PaneId gone : w.closeTab(w.pane(pane)->tab)) alive.erase(gone);
                        } else if (w.closePane(pane)) {
                            alive.erase(pane);
                        }
                        break;
                }
                const auto problem = w.validate();
                QVERIFY2(!problem, problem ? problem->c_str() : "");
                // No operation but closing loses a pane, and ids stay what they were.
                QCOMPARE(w.paneCount(), alive.size());
                for (PaneId id : alive) QVERIFY(w.pane(id) != nullptr);
            }
            const auto snap = w.snapshot(false);
            QCOMPARE(snap.windows.size(), w.windows().size());
        }
    }

    void windowsRoundTripAndVersion1IsOneWindow() {
        Workspace w;
        (void)w.createTab(saved("s1", "One"));
        const WindowId second = *w.addWindow();
        (void)w.createTab(saved("s2", "Two"), std::nullopt, second);
        (void)w.createTab(local("cmd"), std::nullopt, second);
        auto snap = w.snapshot(true);
        QCOMPARE(snap.windows.size(), size_t(2));
        snap.windows[1].geometry = "AdnQywADAAA=";
        snap.windows[1].alwaysOnTop = true;
        std::string error;
        const auto back = workspaceFromJson(toJson(snap), &error);
        QVERIFY2(back, error.c_str());
        QCOMPARE(back->windows.size(), size_t(2));
        QCOMPARE(back->activeWindow, 1);
        QCOMPARE(back->windows[0].tabs.size(), size_t(1));
        QCOMPARE(back->windows[1].tabs.size(), size_t(2));
        QCOMPARE(back->windows[1].activeTab, 1);
        QCOMPARE(back->windows[1].geometry, std::string("AdnQywADAAA="));
        QVERIFY(back->windows[1].alwaysOnTop && !back->windows[0].alwaysOnTop);
        // What 1.0 stored.
        const auto old = workspaceFromJson(
            R"({"version":1,"activeTab":1,"tabs":[{"activeLeaf":0,"layout":{"type":"local","shell":"cmd","title":"a"}},{"activeLeaf":0,"layout":{"type":"saved","session":"s9","title":"b"}}]})",
            &error);
        QVERIFY2(old, error.c_str());
        QCOMPARE(old->windows.size(), size_t(1));
        QCOMPARE(old->windows[0].activeTab, 1);
        QCOMPARE(old->tabCount(), 2);
        // Positions are opaque data of limited size; a huge one is dropped, not kept.
        snap.windows[0].geometry.assign(kMaxGeometryChars + 1, 'A');
        const auto capped = workspaceFromJson(toJson(snap), &error);
        QVERIFY(capped && capped->windows[0].geometry.empty());
    }

    void singleTabSnapshotRoundTripsForReopen() {
        Workspace w;
        const auto t = w.createTab(saved("s9", "Nine"));
        QVERIFY(w.splitPane(t.pane, SplitDirection::Vertical, local("sh")));
        const auto snap = w.snapshotTab(t.tab, true);
        const auto back = tabFromJson(toJson(*snap));
        QVERIFY(back);
        Workspace r;
        const auto imported = r.importTab(*back);
        QVERIFY(imported);
        QCOMPARE(imported->panes.size(), size_t(2));
    }
};

QTEST_APPLESS_MAIN(WorkspaceModelTest)
#include "test_workspace_model.moc"

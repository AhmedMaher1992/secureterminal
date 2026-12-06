// Pure tests of the workspace model (no Qt widgets): tabs, split trees, focus, snapshots and JSON.
#include <QtTest>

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
        QCOMPARE(w.snapshot(true).tabs.size(), size_t(0));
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
        QCOMPARE(parsed->tabs.size(), size_t(2));
        QCOMPARE(parsed->activeTab, 0);

        Workspace r;
        for (const auto& t : parsed->tabs) {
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
        for (const char* bad : {"", "not json", "[]", "{}", "{\"version\":2,\"tabs\":[]}", "{\"version\":1}",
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
        QCOMPARE(parsed->tabs.size(), size_t(0));
    }

    void outOfRangeRatioIsClampedOnLoad() {
        const char* json = "{\"version\":1,\"tabs\":[{\"layout\":{\"type\":\"split\",\"direction\":\"vertical\",\"ratio\":7,"
                           "\"first\":{\"type\":\"local\"},\"second\":{\"type\":\"local\"}}}]}";
        const auto parsed = workspaceFromJson(json);
        QVERIFY(parsed);
        Workspace w;
        const auto imported = w.importTab(parsed->tabs[0]);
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

#include "workspace/WorkspaceState.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <memory>

namespace st::workspace {

namespace {

QJsonObject nodeToJson(const NodeSnapshot& n) {
    QJsonObject o;
    if (n.leaf) {
        switch (n.pane.kind) {
            case PaneKind::Saved:
                o["type"] = "saved";
                o["session"] = QString::fromStdString(n.pane.savedSessionId);
                break;
            case PaneKind::LocalShell:
                o["type"] = "local";
                o["shell"] = QString::fromStdString(n.pane.localSpec);
                break;
            case PaneKind::Unsaved:
                o["type"] = "unsaved";
                break;
        }
        o["title"] = QString::fromStdString(n.pane.title);
        return o;
    }
    o["type"] = "split";
    o["direction"] = n.direction == SplitDirection::Horizontal ? "horizontal" : "vertical";
    o["ratio"] = n.ratio;
    o["first"] = nodeToJson(*n.first);
    o["second"] = nodeToJson(*n.second);
    return o;
}

QJsonObject tabToJson(const TabSnapshot& t) {
    QJsonObject o;
    if (t.customTitle) {
        o["title"] = QString::fromStdString(*t.customTitle);
    }
    o["activeLeaf"] = t.activeLeaf;
    o["layout"] = nodeToJson(*t.root);
    return o;
}

struct Parser {
    std::string error;
    int leaves = 0;

    bool fail(const char* m) {
        if (error.empty()) {
            error = m;
        }
        return false;
    }

    std::unique_ptr<NodeSnapshot> node(const QJsonValue& v, int depth) {
        if (depth > kMaxSnapshotDepth) {
            fail("layout nesting is too deep");
            return nullptr;
        }
        if (!v.isObject()) {
            fail("layout node is not an object");
            return nullptr;
        }
        const QJsonObject o = v.toObject();
        const QString type = o.value("type").toString();
        auto n = std::make_unique<NodeSnapshot>();
        if (type == "split") {
            n->leaf = false;
            const QString dir = o.value("direction").toString();
            if (dir != "horizontal" && dir != "vertical") {
                fail("unknown split direction");
                return nullptr;
            }
            n->direction = dir == "horizontal" ? SplitDirection::Horizontal : SplitDirection::Vertical;
            const double r = o.value("ratio").toDouble(0.5);
            n->ratio = std::isfinite(r) ? std::clamp(r, kMinRatio, kMaxRatio) : 0.5;
            n->first = node(o.value("first"), depth + 1);
            n->second = n->first ? node(o.value("second"), depth + 1) : nullptr;
            return n->first && n->second ? std::move(n) : nullptr;
        }
        if (++leaves > kMaxPanesPerTab) {
            fail("too many panes in a tab");
            return nullptr;
        }
        n->pane.title = o.value("title").toString().left(256).toStdString();
        if (type == "saved") {
            n->pane.kind = PaneKind::Saved;
            n->pane.savedSessionId = o.value("session").toString().left(64).toStdString();
            if (n->pane.savedSessionId.empty()) {
                fail("saved pane without a session id");
                return nullptr;
            }
        } else if (type == "local") {
            n->pane.kind = PaneKind::LocalShell;
            n->pane.localSpec = o.value("shell").toString().left(1024).toStdString();
        } else {
            fail("unknown pane type");
            return nullptr;
        }
        return n;
    }

    std::optional<TabSnapshot> tab(const QJsonValue& v) {
        if (!v.isObject()) {
            fail("tab is not an object");
            return std::nullopt;
        }
        const QJsonObject o = v.toObject();
        leaves = 0;
        TabSnapshot t;
        if (o.contains("title")) {
            t.customTitle = o.value("title").toString().left(256).toStdString();
        }
        t.activeLeaf = o.value("activeLeaf").toInt(0);
        t.root = node(o.value("layout"), 0);
        if (!t.root) {
            fail("tab has no valid layout");
            return std::nullopt;
        }
        return t;
    }
};

std::optional<QJsonDocument> parseDoc(std::string_view text, std::string* error) {
    if (text.size() > kMaxWorkspaceJsonBytes) {
        if (error) *error = "workspace data is too large";
        return std::nullopt;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(text.data(), static_cast<qsizetype>(text.size())), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = "workspace data is not valid JSON";
        return std::nullopt;
    }
    return doc;
}

}  // namespace

std::string toJson(const TabSnapshot& snapshot) {
    return QJsonDocument(tabToJson(snapshot)).toJson(QJsonDocument::Compact).toStdString();
}

std::string toJson(const WorkspaceSnapshot& snapshot) {
    QJsonObject o;
    o["version"] = snapshot.version;
    o["activeTab"] = snapshot.activeTab;
    QJsonArray tabs;
    for (const auto& t : snapshot.tabs) {
        tabs.append(tabToJson(t));
    }
    o["tabs"] = tabs;
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

std::optional<TabSnapshot> tabFromJson(std::string_view text, std::string* error) {
    const auto doc = parseDoc(text, error);
    if (!doc) {
        return std::nullopt;
    }
    Parser p;
    auto t = p.tab(doc->object());
    if (!t && error) {
        *error = p.error;
    }
    return t;
}

std::optional<WorkspaceSnapshot> workspaceFromJson(std::string_view text, std::string* error) {
    const auto doc = parseDoc(text, error);
    if (!doc) {
        return std::nullopt;
    }
    const QJsonObject o = doc->object();
    if (o.value("version").toInt(0) != 1) {
        if (error) *error = "unsupported workspace version";
        return std::nullopt;
    }
    const QJsonValue tabs = o.value("tabs");
    if (!tabs.isArray() || tabs.toArray().size() > kMaxRestoredTabs) {
        if (error) *error = "workspace has no valid tab list";
        return std::nullopt;
    }
    WorkspaceSnapshot out;
    for (const QJsonValue& v : tabs.toArray()) {
        Parser p;
        auto t = p.tab(v);
        if (!t) {
            if (error) *error = p.error;
            return std::nullopt;
        }
        out.tabs.push_back(std::move(*t));
    }
    out.activeTab = std::clamp(o.value("activeTab").toInt(0), 0, std::max(0, static_cast<int>(out.tabs.size()) - 1));
    return out;
}

}  // namespace st::workspace

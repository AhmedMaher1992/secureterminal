#pragma once

#include <QPoint>
#include <QString>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class QDrag;
class QMimeData;
class QWidget;

namespace st::ui {

class WorkspaceController;

/// Dragging tabs and panes between tab bars, panes and windows of this process (docs/workspace/windows.md). The drag
/// carries the process id and one runtime id, nothing else: no other program can use it, and one from another
/// SecureTerminal process is refused.
struct DragItem {
    enum class Kind { Tab, Pane };
    Kind kind = Kind::Tab;
    std::uint64_t id = 0;
};

class WorkspaceDrag {
public:
    [[nodiscard]] static std::unique_ptr<QMimeData> mimeFor(const DragItem& item);
    /// nullopt: something else, damaged data, or another process.
    [[nodiscard]] static std::optional<DragItem> itemOf(const QMimeData* mime);

    /// Runs the drag (a nested event loop). What the drop target asked for with onDrop() is carried out afterwards, from
    /// the event loop: a move can destroy the widget the drag started in. Dropped outside every window of the
    /// application, the tab or pane gets a window of its own there.
    static void run(QWidget* source, WorkspaceController& controller, const DragItem& item, const QString& title);
    /// Called by a drop target while it handles the drop.
    static void onDrop(std::function<void()> action);

    struct Outcome {
        bool cancelled = false;  // Esc, or the button was never released
        QPoint position;         // where the button was released (global)
    };
    /// Tests: replaces QDrag::exec().
    static void setExecutor(std::function<Outcome(QDrag&)> executor);
};

}  // namespace st::ui

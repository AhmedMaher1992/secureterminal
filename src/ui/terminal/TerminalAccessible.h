#pragma once

#include <QAccessibleWidget>

namespace st::ui {

class TerminalView;

/// Phase 13 (part 3.1): what assistive technology sees of a terminal. Without it a TerminalView was a nameless pane
/// whose text existed only as pixels (UI Automation found no Text pattern anywhere). This exposes the rows on screen,
/// top to bottom (scrolled-back history when the view is scrolled), through QAccessibleTextInterface, which Qt maps to
/// the UI Automation Text pattern; the cursor position is the terminal's cursor when it is on screen. Read-only:
/// selection through the accessibility API is not offered (the terminal's own selection is unchanged).
class TerminalAccessible : public QAccessibleWidget, public QAccessibleTextInterface {
public:
    explicit TerminalAccessible(TerminalView* view);

    /// Registers the factory with QAccessible (once per process).
    static void install();

    void* interface_cast(QAccessible::InterfaceType type) override;
    [[nodiscard]] QString text(QAccessible::Text t) const override;
    [[nodiscard]] QAccessible::State state() const override;

    // QAccessibleTextInterface
    void selection(int selectionIndex, int* startOffset, int* endOffset) const override;
    [[nodiscard]] int selectionCount() const override { return 0; }
    void addSelection(int, int) override {}
    void removeSelection(int) override {}
    void setSelection(int, int, int) override {}
    [[nodiscard]] int cursorPosition() const override;
    void setCursorPosition(int) override {}
    [[nodiscard]] QString text(int startOffset, int endOffset) const override;
    [[nodiscard]] int characterCount() const override;
    [[nodiscard]] QRect characterRect(int offset) const override;
    [[nodiscard]] int offsetAtPoint(const QPoint& point) const override;
    void scrollToSubstring(int, int) override {}
    [[nodiscard]] QString attributes(int offset, int* startOffset, int* endOffset) const override;

private:
    [[nodiscard]] TerminalView* view() const;
};

}  // namespace st::ui

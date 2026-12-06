#pragma once

#include <QDialog>

#include "ui/ShortcutRegistry.h"

class QKeySequenceEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace st::ui {

/// Edits a copy of the application's ShortcutMap. Every change goes through ShortcutMap::setKeys, so reserved terminal
/// keys, text-producing keys and conflicts are refused with an explanation and never reach the result.
class ShortcutEditorDialog : public QDialog {
    Q_OBJECT
public:
    explicit ShortcutEditorDialog(const ShortcutMap& current, QWidget* parent = nullptr);

    [[nodiscard]] const ShortcutMap& result() const noexcept { return m_map; }

    /// Selects the row of `id` (also used by tests).
    void selectAction(ActionId id);
    /// Binds `key` as the only key of the selected action. Returns false and shows the reason when refused.
    bool assignToSelected(const QKeySequence& key);
    void clearSelected();
    void resetSelected();
    void resetAll();

    [[nodiscard]] QString problemText() const;
    [[nodiscard]] QTreeWidget* table() const noexcept { return m_table; }
    [[nodiscard]] QKeySequenceEdit* keyEdit() const noexcept { return m_keyEdit; }
    [[nodiscard]] QLineEdit* filterEdit() const noexcept { return m_filter; }

private:
    void populate();
    void refreshRow(QTreeWidgetItem* item);
    void applyFilter();
    void onSelectionChanged();
    [[nodiscard]] std::optional<ActionId> selected() const;
    void showProblem(const QString& text);

    ShortcutMap m_map;
    QLineEdit* m_filter = nullptr;
    QTreeWidget* m_table = nullptr;
    QKeySequenceEdit* m_keyEdit = nullptr;
    QLabel* m_problem = nullptr;
    QPushButton* m_clear = nullptr;
    QPushButton* m_reset = nullptr;
};

}  // namespace st::ui

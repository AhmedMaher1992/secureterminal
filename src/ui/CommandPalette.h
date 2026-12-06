#pragma once

#include <QDialog>
#include <QList>
#include <QPointer>

class QAction;
class QLineEdit;
class QListWidget;

namespace st::ui {

/// Ctrl+Shift+P: a filterable list of the application's currently enabled actions. It only triggers existing QActions;
/// it never runs shell commands or sends text to a terminal.
class CommandPalette : public QDialog {
    Q_OBJECT
public:
    /// Lists the actions that are enabled now (disabled ones are left out), sorted by their text.
    explicit CommandPalette(const QList<QAction*>& actions, QWidget* parent = nullptr);

    void setQuery(const QString& text);
    /// Texts of the rows the current query shows, in display order (shortcut suffixes removed).
    [[nodiscard]] QStringList visibleCommands() const;
    [[nodiscard]] QString currentCommand() const;
    /// Closes the palette and triggers the current row's action if it is still enabled. False when nothing was triggered.
    bool invokeCurrent();

    [[nodiscard]] QLineEdit* queryEdit() const noexcept { return m_query; }
    [[nodiscard]] QListWidget* list() const noexcept { return m_list; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void filter();

    QLineEdit* m_query = nullptr;
    QListWidget* m_list = nullptr;
    QList<QPointer<QAction>> m_actions;  // index = the row's Qt::UserRole
};

}  // namespace st::ui

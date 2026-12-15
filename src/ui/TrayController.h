#pragma once

#include <QObject>
#include <QPointer>
#include <memory>
#include <optional>

class QMenu;
class QSystemTrayIcon;

namespace st::ui {

class MainWindow;
class WindowManager;

/// The icon in the notification area (docs/workspace/startup.md). Exists only while one of the two options is on and
/// Windows has a notification area; otherwise no window is ever hidden. Its menu: open windows, saved sessions by
/// folder, snapshots, New Window, Exit.
class TrayController final : public QObject {
    Q_OBJECT
public:
    explicit TrayController(WindowManager& app);
    ~TrayController() override;

    void configure(bool minimizeToTray, bool closeToTray);
    [[nodiscard]] bool active() const noexcept { return m_icon != nullptr; }
    [[nodiscard]] bool takesMinimized() const noexcept { return active() && m_minimize; }
    [[nodiscard]] bool takesClosed() const noexcept { return active() && m_close; }
    /// Hides the window; its connections go on. The first time in a run a message says where it went.
    void hideWindow(MainWindow& window);
    void showWindow(MainWindow& window);
    void showAll();
    /// Rebuilt each time it opens.
    [[nodiscard]] QMenu* menu() const noexcept { return m_menu.get(); }
    void fillMenu();

    /// Tests: whether there is a notification area (nullopt: ask Windows).
    static void setAvailableForTesting(std::optional<bool> available);

private:
    WindowManager& m_app;
    bool m_minimize = false;
    bool m_close = false;
    bool m_explained = false;
    std::unique_ptr<QMenu> m_menu;
    std::unique_ptr<QSystemTrayIcon> m_icon;
};

}  // namespace st::ui

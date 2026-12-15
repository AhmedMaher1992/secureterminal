#include "ui/TrayController.h"

#include <QApplication>
#include <QMenu>
#include <QStyle>
#include <QSystemTrayIcon>
#include <functional>

#include "common/Logger.h"
#include "sessions/SessionManager.h"
#include "ui/MainWindow.h"
#include "ui/WindowManager.h"

namespace st::ui {

namespace {
std::optional<bool>& testAvailability() {
    static std::optional<bool> value;
    return value;
}
QString text(const std::string& s) { return QString::fromStdString(s).replace(QLatin1Char('&'), QStringLiteral("&&")); }
}  // namespace

void TrayController::setAvailableForTesting(std::optional<bool> available) { testAvailability() = available; }

TrayController::TrayController(WindowManager& app) : m_app(app) {}

TrayController::~TrayController() = default;

void TrayController::configure(bool minimizeToTray, bool closeToTray) {
    m_minimize = minimizeToTray;
    m_close = closeToTray;
    const bool wanted = (m_minimize || m_close) && testAvailability().value_or(QSystemTrayIcon::isSystemTrayAvailable());
    if (wanted == active()) return;
    if (!wanted) {
        if (!m_app.quitting()) showAll();  // a hidden window must not stay hidden without the icon
        m_icon.reset();
        m_menu.reset();
        QApplication::setQuitOnLastWindowClosed(true);
        return;
    }
    m_menu = std::make_unique<QMenu>();
    connect(m_menu.get(), &QMenu::aboutToShow, this, &TrayController::fillMenu);
    m_icon = std::make_unique<QSystemTrayIcon>(QApplication::windowIcon().isNull() ? QApplication::style()->standardIcon(QStyle::SP_ComputerIcon)
                                                                                    : QApplication::windowIcon());
    m_icon->setToolTip(QStringLiteral("SecureTerminal"));
    m_icon->setContextMenu(m_menu.get());
    connect(m_icon.get(), &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) showAll();
    });
    m_icon->show();
    fillMenu();
    // Hiding the last window is not the end any more; WindowManager::quit() ends the application itself.
    QApplication::setQuitOnLastWindowClosed(false);
    ST_INFO("ui", "notification area icon on (minimise {}, close {})", m_minimize, m_close);
}

void TrayController::hideWindow(MainWindow& window) {
    if (!active()) return;
    window.hide();
    if (m_explained) return;
    m_explained = true;
    m_icon->showMessage(QStringLiteral("SecureTerminal"), tr("SecureTerminal is still running here. Connections go on. Exit is in the menu of this icon."),
                        QSystemTrayIcon::Information, 8000);
}

void TrayController::showWindow(MainWindow& window) {
    window.setWindowState(window.windowState() & ~Qt::WindowMinimized);
    window.show();
    window.raise();
    window.activateWindow();
}

void TrayController::showAll() {
    MainWindow* front = m_app.activeWindow();
    for (MainWindow* w : m_app.windows()) {
        if (w != front && (!w->isVisible() || w->isMinimized())) showWindow(*w);
    }
    if (front != nullptr) showWindow(*front);
}

void TrayController::fillMenu() {
    if (!m_menu) return;
    m_menu->clear();
    const auto submenus = m_menu->findChildren<QMenu*>(QString(), Qt::FindDirectChildrenOnly);
    qDeleteAll(submenus);
    for (MainWindow* w : m_app.windows()) {
        auto* a = m_menu->addAction(w->windowTitle().replace(QLatin1Char('&'), QStringLiteral("&&")));
        connect(a, &QAction::triggered, this, [this, w = QPointer<MainWindow>(w)] {
            if (w) showWindow(*w);
        });
    }
    m_menu->addSeparator();
    auto* manager = m_app.sessionManager();
    auto* sessions = m_menu->addMenu(tr("&Sessions"));
    auto* snapshots = m_menu->addMenu(tr("S&napshots"));
    if (manager != nullptr) {
        const auto folders = manager->listFolders();
        const auto all = manager->listSessions();
        if (folders.ok() && all.ok()) {
            const std::function<void(QMenu*, const std::optional<std::string>&, int)> fill = [&](QMenu* menu, const std::optional<std::string>& id, int depth) {
                for (const auto& f : folders.value()) {
                    if (f.parentId != id || depth > 16) continue;
                    QMenu* sub = menu->addMenu(text(f.name));
                    fill(sub, f.id, depth + 1);
                    if (sub->isEmpty()) sub->setEnabled(false);
                }
                for (const auto& s : all.value()) {
                    if (s.folderId != id || !s.enabled) continue;
                    connect(menu->addAction(text(s.name)), &QAction::triggered, this, [this, sessionId = QString::fromStdString(s.id)] {
                        if (MainWindow* w = m_app.activeWindow()) {
                            showWindow(*w);
                            w->openSavedSession(sessionId);
                        }
                    });
                }
            };
            fill(sessions, std::nullopt, 0);
        }
        if (const auto stored = manager->listSnapshots(); stored.ok()) {
            for (const auto& s : stored.value()) {
                connect(snapshots->addAction(text(s.name)), &QAction::triggered, this, [this, id = QString::fromStdString(s.id)] {
                    if (MainWindow* w = m_app.activeWindow()) {
                        showWindow(*w);
                        w->openSnapshot(id);
                    }
                });
            }
        }
    }
    sessions->setEnabled(!sessions->isEmpty());
    snapshots->setEnabled(!snapshots->isEmpty());
    m_menu->addSeparator();
    connect(m_menu->addAction(tr("New &Window")), &QAction::triggered, this, [this] {
        showAll();
        m_app.newWindow();
    });
    m_menu->addSeparator();
    connect(m_menu->addAction(tr("E&xit")), &QAction::triggered, this, [this] { m_app.quit(); });
}

}  // namespace st::ui

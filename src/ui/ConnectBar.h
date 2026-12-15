#pragma once

#include <QToolBar>
#include <functional>

class QCompleter;
class QLineEdit;
class QStandardItemModel;
class QModelIndex;

namespace st::sessions {
class SessionManager;
}
namespace st::ssh {
struct SshUri;
}

namespace st::ui {

/// One field to connect from (docs/workspace/startup.md): completes over saved sessions and recently used hosts, and takes
/// a session name, a host, user@host:port or an ssh:// address. Never a command and never a password: such text is refused
/// and neither logged nor remembered.
class ConnectBar : public QToolBar {
    Q_OBJECT
public:
    ConnectBar(st::sessions::SessionManager* manager, QWidget* parent = nullptr);
    ~ConnectBar() override;

    [[nodiscard]] QLineEdit* field() const noexcept { return m_field; }
    [[nodiscard]] QCompleter* completer() const noexcept { return m_completer; }
    /// Offer recently used hosts (File > Recent Connections is on).
    void setRecentAllowed(bool on);
    void focusField();
    /// What Enter does with the field's text.
    void submit();

signals:
    void openSession(const QString& sessionId);
    void openTarget(const st::ssh::SshUri& target);  // may lack the user name
    void refused(const QString& why);
    /// Esc: back to the terminal.
    void left();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void rebuild();
    void choose(const QModelIndex& index);
    void done();

    st::sessions::SessionManager* m_manager;
    QLineEdit* m_field = nullptr;
    QStandardItemModel* m_model = nullptr;
    QCompleter* m_completer = nullptr;
    int m_observer = 0;
    bool m_recentAllowed = true;
    bool m_stale = true;  // rebuilt when the field is used, not on every change
};

}  // namespace st::ui

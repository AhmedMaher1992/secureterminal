#pragma once

#include <QObject>
#include <QThreadPool>
#include <functional>
#include <memory>
#include <vector>

#include "security/PasswordLock.h"
#include "workspace/WorkspaceModel.h"

namespace st::ui {

class WorkspaceController;

/// What a lock covers (docs/security/locking.md). Locks of different scopes add up.
enum class LockScope { None, Pane, Window, All };

/// Locks and unlocks: computes the slow hashes on a thread of its own, limits the attempts and tells the controller. Only
/// this class can unlock, and only with the right password. GUI thread.
class LockService final : public QObject {
    Q_OBJECT
public:
    explicit LockService(WorkspaceController& controller);
    ~LockService() override;

    /// `problem` is empty when it worked. Called once, later, on the GUI thread; not at all when the program ends first.
    using Done = std::function<void(const QString& problem)>;
    /// Panes: each gets a lock of its own with this password.
    void lockPanes(std::vector<st::workspace::PaneId> panes, st::security::SecureString password, bool hideOutput, Done done);
    void lockWindow(st::workspace::WindowId window, st::security::SecureString password, bool hideOutput, Done done);
    void lockAll(st::security::SecureString password, bool hideOutput, Done done);
    /// `id`: the pane or window (ignored for All). One attempt at a time, and none while a wait is on (waitMs()).
    void unlock(LockScope scope, std::uint64_t id, st::security::SecureString password, Done done);

    /// How long the next attempt has to wait; 0: not at all.
    [[nodiscard]] std::int64_t waitMs() const { return m_limiter.waitMs(); }
    [[nodiscard]] bool busy() const noexcept { return m_busy; }

    /// Tests: a hash that takes no time, and a clock of their own.
    void setHashForTesting(st::security::PasswordLock::SlowHash hash) { m_hash = std::move(hash); }
    void setClockForTesting(std::function<std::int64_t()> clock) { m_limiter = st::security::AttemptLimiter(std::move(clock)); }

private:
    using LockPtr = std::shared_ptr<const st::security::PasswordLock>;
    void create(st::security::SecureString password, std::function<void(LockPtr)> use, Done done);

    WorkspaceController& m_controller;
    st::security::PasswordLock::SlowHash m_hash;
    st::security::AttemptLimiter m_limiter;
    QThreadPool m_pool;
    bool m_busy = false;
};

}  // namespace st::ui

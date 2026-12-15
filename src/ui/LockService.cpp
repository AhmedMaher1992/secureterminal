#include "ui/LockService.h"

#include <chrono>

#include "common/Logger.h"
#include "platform/windows/SlowHash.h"
#include "ui/WorkspaceController.h"

namespace st::ui {

using st::security::PasswordLock;
using st::security::SecureString;

namespace {
constexpr std::uint64_t kRounds = 400000;
constexpr std::size_t kSaltBytes = 16;
std::int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

LockService::LockService(WorkspaceController& controller)
    : m_controller(controller),
      m_hash([](std::string_view password, const std::vector<std::uint8_t>& salt) { return st::platform::win::pbkdf2Sha512(password, salt, kRounds); }),
      m_limiter(steadyMs) {
    m_pool.setMaxThreadCount(1);
}

// The thread refers to this object: it ends first (a fraction of a second).
LockService::~LockService() { m_pool.waitForDone(); }

void LockService::create(SecureString password, std::function<void(LockPtr)> use, Done done) {
    if (password.empty()) {
        if (done) done(tr("Enter a password."));
        return;
    }
    auto secret = std::make_shared<SecureString>(std::move(password));
    m_pool.start([this, secret, hash = m_hash, use = std::move(use), done = std::move(done)] {
        LockPtr lock = PasswordLock::create(*secret, st::platform::win::randomBytes(kSaltBytes), hash);
        secret->clear();
        QMetaObject::invokeMethod(this, [lock = std::move(lock), use, done] {
            if (lock) use(lock);
            else ST_ERROR("lock", "Windows' cryptography refused to compute the hash; nothing was locked");
            if (done) done(lock ? QString() : tr("Windows could not protect the password, so nothing was locked."));
        }, Qt::QueuedConnection);
    });
}

void LockService::lockPanes(std::vector<st::workspace::PaneId> panes, SecureString password, bool hideOutput, Done done) {
    create(std::move(password), [this, panes = std::move(panes), hideOutput](const LockPtr& lock) {
        for (const auto pane : panes) m_controller.applyPaneLock(pane, lock, hideOutput);
    }, std::move(done));
}

void LockService::lockWindow(st::workspace::WindowId window, SecureString password, bool hideOutput, Done done) {
    create(std::move(password), [this, window, hideOutput](const LockPtr& lock) { m_controller.applyWindowLock(window, lock, hideOutput); }, std::move(done));
}

void LockService::lockAll(SecureString password, bool hideOutput, Done done) {
    create(std::move(password), [this, hideOutput](const LockPtr& lock) { m_controller.applyLockAll(lock, hideOutput); }, std::move(done));
}

void LockService::unlock(LockScope scope, std::uint64_t id, SecureString password, Done done) {
    const LockPtr lock = m_controller.lockFor(scope, id);
    if (!lock) {
        if (done) done(QString());  // not locked (any more)
        return;
    }
    if (m_busy) {
        if (done) done(tr("Another attempt is still being checked."));
        return;
    }
    if (const auto wait = m_limiter.waitMs(); wait > 0) {
        if (done) done(tr("Too many wrong passwords. Wait %n second(s).", nullptr, static_cast<int>((wait + 999) / 1000)));
        return;
    }
    if (password.empty()) {
        if (done) done(tr("Enter the password."));
        return;
    }
    m_busy = true;
    auto secret = std::make_shared<SecureString>(std::move(password));
    m_pool.start([this, scope, id, lock, secret, done = std::move(done)] {
        const bool right = lock->matches(*secret);
        secret->clear();
        QMetaObject::invokeMethod(this, [this, scope, id, lock, right, done] {
            m_busy = false;
            if (!right) {
                m_limiter.wrong();
                ST_WARN("lock", "wrong password ({} in a row)", m_limiter.wrongInARow());
                if (done) done(tr("Wrong password."));
                return;
            }
            m_limiter.right();
            m_controller.releaseLock(scope, id, lock);
            if (done) done(QString());
        }, Qt::QueuedConnection);
    });
}

}  // namespace st::ui

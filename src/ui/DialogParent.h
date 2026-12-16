#pragma once

#include <concepts>
#include <functional>
#include <type_traits>
#include <utility>

class QWidget;

namespace st::ui {

/// Where a question belongs (docs/security/locking.md, "Questions"). It answers two things, both at the moment the dialog
/// opens: which window it opens over (a pane or an SFTP browser may have moved to another window since its connection
/// started, and the first window may be gone), and whether a lock covers it. Without a rule of its own, the lock is the one
/// of that window.
class DialogParent {
public:
    DialogParent() = default;
    template <typename F>
        requires(std::is_invocable_r_v<QWidget*, F&> && !std::same_as<std::remove_cvref_t<F>, DialogParent>)
    DialogParent(F parent) : m_parent(std::move(parent)) {}  // NOLINT(google-explicit-constructor): a lambda is a place
    DialogParent(std::function<QWidget*()> parent, std::function<bool()> locked) : m_parent(std::move(parent)), m_locked(std::move(locked)) {}

    [[nodiscard]] explicit operator bool() const { return static_cast<bool>(m_parent); }
    [[nodiscard]] QWidget* operator()() const { return m_parent ? m_parent() : nullptr; }
    [[nodiscard]] bool locked() const;

private:
    std::function<QWidget*()> m_parent;
    std::function<bool()> m_locked;
};

}  // namespace st::ui

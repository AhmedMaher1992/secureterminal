#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QWidget>
#include <optional>

#include "ssh/Reconnect.h"

class QLabel;
class QPushButton;

namespace st::ui {

/// The reconnect policy of one connection (a terminal pane, an SFTP browser or a forwarding connection), on the GUI
/// thread. The owner reports how each connection ended and starts a new attempt when attemptRequested() fires; this
/// class decides whether, when and how often. It never touches a transport itself, so it is the same for all three.
///
///   Idle --end (retryable, Automatic)--> Waiting --deadline / reconnectNow--> Connecting --connected--> Idle
///   Idle --end (retryable, Ask)------> Asking  --reconnectNow--> Connecting
///   any --end (not retryable) / cap reached / cancel--> Stopped (until the next successful connection)
class ReconnectScheduler : public QObject {
    Q_OBJECT
public:
    enum class Phase { Idle, Waiting, Asking, Connecting, Stopped };

    explicit ReconnectScheduler(st::ssh::ReconnectSettings settings, QObject* parent = nullptr,
                                std::optional<std::uint64_t> seed = std::nullopt);

    void setSettings(const st::ssh::ReconnectSettings& settings);
    [[nodiscard]] const st::ssh::ReconnectSettings& settings() const noexcept { return m_backoff.settings(); }

    /// The connection ended. `reason` is shown to the user (never contains secrets).
    void connectionEnded(const st::ssh::ConnectionEnd& end, const QString& reason);
    /// The connection (or an attempt) reached its working state: the attempt counter starts again.
    void connected();
    /// The user does not want further attempts (also cancels a countdown). The owner aborts a running attempt.
    void cancel();
    /// Start an attempt now (from Waiting, Asking or Stopped).
    void reconnectNow();

    [[nodiscard]] Phase phase() const noexcept { return m_phase; }
    [[nodiscard]] int attempt() const noexcept { return m_backoff.attempts(); }
    [[nodiscard]] int maxAttempts() const noexcept { return m_backoff.settings().maxAttempts; }
    /// Milliseconds until the next automatic attempt (Waiting only).
    [[nodiscard]] qint64 remainingMs() const;
    /// The delay chosen for the pending attempt (Waiting only).
    [[nodiscard]] qint64 scheduledDelayMs() const noexcept { return m_delayMs; }
    [[nodiscard]] const QString& lastReason() const noexcept { return m_reason; }
    [[nodiscard]] const QString& stopReason() const noexcept { return m_stopReason; }
    /// One line for the bar: what happened and what happens next.
    [[nodiscard]] QString statusText() const;
    /// True when the bar should be visible.
    [[nodiscard]] bool wantsAttention() const noexcept { return m_phase != Phase::Idle; }

signals:
    void attemptRequested();
    void cancelled();
    void changed();

private:
    void setPhase(Phase phase);
    void stop(const QString& why);
    void fire();

    st::ssh::ReconnectBackoff m_backoff;
    Phase m_phase = Phase::Idle;
    QTimer m_deadline;
    QTimer m_tick;  // four times per second while waiting, for the countdown
    QElapsedTimer m_since;
    qint64 m_delayMs = 0;
    QString m_reason;
    QString m_stopReason;
};

[[nodiscard]] const char* toString(ReconnectScheduler::Phase phase) noexcept;

/// The visible part: "Connection lost: <reason>. Reconnecting in 7 s (attempt 3 of 8)  [Reconnect now] [Cancel]".
/// Hidden while the scheduler is idle. Used in terminal panes, SFTP browsers and forwarding views.
class ReconnectBar : public QWidget {
    Q_OBJECT
public:
    explicit ReconnectBar(QWidget* parent = nullptr);
    void setScheduler(ReconnectScheduler* scheduler);
    [[nodiscard]] ReconnectScheduler* scheduler() const noexcept { return m_scheduler; }
    [[nodiscard]] QString text() const;
    [[nodiscard]] QPushButton* reconnectButton() const noexcept { return m_now; }
    [[nodiscard]] QPushButton* cancelButton() const noexcept { return m_cancel; }

private:
    void refresh();

    QPointer<ReconnectScheduler> m_scheduler;
    QMetaObject::Connection m_connection;
    QLabel* m_label = nullptr;
    QPushButton* m_now = nullptr;
    QPushButton* m_cancel = nullptr;
};

}  // namespace st::ui

#include "ui/ReconnectScheduler.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <random>

#include "common/Logger.h"

namespace st::ui {

namespace {
constexpr const char* kLog = "reconnect";
}

const char* toString(ReconnectScheduler::Phase phase) noexcept {
    switch (phase) {
        case ReconnectScheduler::Phase::Idle: return "idle";
        case ReconnectScheduler::Phase::Waiting: return "waiting";
        case ReconnectScheduler::Phase::Asking: return "asking";
        case ReconnectScheduler::Phase::Connecting: return "connecting";
        case ReconnectScheduler::Phase::Stopped: return "stopped";
    }
    return "?";
}

ReconnectScheduler::ReconnectScheduler(st::ssh::ReconnectSettings settings, QObject* parent, std::optional<std::uint64_t> seed)
    : QObject(parent), m_backoff(settings, seed ? *seed : std::random_device{}()) {
    m_deadline.setSingleShot(true);
    m_deadline.setTimerType(Qt::PreciseTimer);
    connect(&m_deadline, &QTimer::timeout, this, &ReconnectScheduler::fire);
    // A precise quarter-second tick: a coarse 1 s timer can fire early and skip a number of the countdown.
    m_tick.setInterval(250);
    m_tick.setTimerType(Qt::PreciseTimer);
    connect(&m_tick, &QTimer::timeout, this, &ReconnectScheduler::changed);
}

void ReconnectScheduler::setSettings(const st::ssh::ReconnectSettings& settings) {
    const int attempts = m_backoff.attempts();
    m_backoff = st::ssh::ReconnectBackoff(settings, std::random_device{}());
    for (int i = 0; i < attempts && m_backoff.next(); ++i) {
    }
}

void ReconnectScheduler::setPhase(Phase phase) {
    if (phase != Phase::Waiting) {
        m_deadline.stop();
        m_tick.stop();
    }
    m_phase = phase;
    emit changed();
}

void ReconnectScheduler::stop(const QString& why) {
    m_stopReason = why;
    ST_INFO(kLog, "no further reconnect attempts: {}", why.toStdString());
    setPhase(Phase::Stopped);
}

void ReconnectScheduler::connectionEnded(const st::ssh::ConnectionEnd& end, const QString& reason) {
    if (m_phase == Phase::Stopped && end.cause == st::ssh::EndCause::LocalRequest) {
        return;  // the attempt the user cancelled was aborted: keep showing why it stopped
    }
    m_reason = reason;
    const auto mode = m_backoff.settings().mode;
    if (mode == st::ssh::ReconnectMode::Off) {
        setPhase(Phase::Idle);
        return;
    }
    if (const auto why = st::ssh::whyNotRetried(end)) {
        // Remote exit and local close are normal ends: nothing to show. Everything else is a visible stop.
        if (end.cause == st::ssh::EndCause::RemoteExit || end.cause == st::ssh::EndCause::LocalRequest) {
            setPhase(Phase::Idle);
        } else {
            stop(tr("Not reconnecting: %1.").arg(QString::fromStdString(*why)));
        }
        return;
    }
    if (mode == st::ssh::ReconnectMode::Ask) {
        setPhase(Phase::Asking);
        return;
    }
    const auto delay = m_backoff.next();
    if (!delay) {
        stop(tr("Gave up after %1 attempts.").arg(m_backoff.settings().maxAttempts));
        return;
    }
    m_delayMs = delay->count();
    ST_INFO(kLog, "attempt {}/{} in {} ms ({})", m_backoff.attempts(), m_backoff.settings().maxAttempts, m_delayMs,
            reason.toStdString());
    m_since.start();
    m_deadline.start(static_cast<int>(m_delayMs));
    m_tick.start();
    setPhase(Phase::Waiting);
}

void ReconnectScheduler::connected() {
    m_backoff.reset();
    m_reason.clear();
    m_stopReason.clear();
    setPhase(Phase::Idle);
}

void ReconnectScheduler::cancel() {
    if (m_phase == Phase::Idle || m_phase == Phase::Stopped) {
        return;
    }
    stop(tr("Reconnect cancelled."));
    emit cancelled();
}

void ReconnectScheduler::reconnectNow() {
    if (m_phase == Phase::Connecting) {
        return;
    }
    if (m_phase != Phase::Waiting) {
        // Ask mode and a manual retry after a stop count as attempts too, but never exhaust the user's own requests.
        if (!m_backoff.next()) {
            m_backoff.reset();
            (void)m_backoff.next();
        }
    }
    fire();
}

void ReconnectScheduler::fire() {
    setPhase(Phase::Connecting);
    emit attemptRequested();
}

qint64 ReconnectScheduler::remainingMs() const {
    if (m_phase != Phase::Waiting) {
        return 0;
    }
    return std::max<qint64>(0, m_delayMs - m_since.elapsed());
}

QString ReconnectScheduler::statusText() const {
    QString reason = m_reason.trimmed();
    while (reason.endsWith(QLatin1Char('.'))) reason.chop(1);
    const QString lost = reason.isEmpty() ? tr("Connection lost.") : tr("Connection lost: %1.").arg(reason);
    switch (m_phase) {
        case Phase::Idle: return {};
        case Phase::Waiting: {
            const qint64 seconds = (remainingMs() + 999) / 1000;
            return tr("%1 Reconnecting in %2 s (attempt %3 of %4).").arg(lost).arg(seconds).arg(attempt()).arg(maxAttempts());
        }
        case Phase::Asking: return tr("%1 Reconnect?").arg(lost);
        case Phase::Connecting: return tr("Reconnecting (attempt %1 of %2) ...").arg(attempt()).arg(maxAttempts());
        case Phase::Stopped: return m_reason.isEmpty() ? m_stopReason : tr("%1 %2").arg(lost, m_stopReason);
    }
    return {};
}

// ------------------------------------------------------------------------------------------------ bar

ReconnectBar::ReconnectBar(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("reconnectBar"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(6, 3, 6, 3);
    m_label = new QLabel(this);
    m_label->setObjectName(QStringLiteral("reconnectText"));
    m_label->setWordWrap(true);
    m_now = new QPushButton(tr("Reconnect now"), this);
    m_now->setObjectName(QStringLiteral("reconnectNow"));
    m_cancel = new QPushButton(tr("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("reconnectCancel"));
    layout->addWidget(m_label, 1);
    layout->addWidget(m_now);
    layout->addWidget(m_cancel);
    setAutoFillBackground(true);
    QPalette p = palette();
    p.setColor(QPalette::Window, QColor(0xFF, 0xF4, 0xCE));
    p.setColor(QPalette::WindowText, QColor(0x33, 0x2B, 0x00));
    setPalette(p);
    connect(m_now, &QPushButton::clicked, this, [this] {
        if (m_scheduler) m_scheduler->reconnectNow();
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        if (m_scheduler) m_scheduler->cancel();
    });
    hide();
}

void ReconnectBar::setScheduler(ReconnectScheduler* scheduler) {
    if (m_scheduler == scheduler) {
        refresh();
        return;
    }
    disconnect(m_connection);
    m_scheduler = scheduler;
    if (scheduler != nullptr) {
        m_connection = connect(scheduler, &ReconnectScheduler::changed, this, &ReconnectBar::refresh);
    }
    refresh();
}

QString ReconnectBar::text() const { return m_label->text(); }

void ReconnectBar::refresh() {
    if (!m_scheduler || !m_scheduler->wantsAttention()) {
        hide();
        return;
    }
    using Phase = ReconnectScheduler::Phase;
    const Phase phase = m_scheduler->phase();
    m_label->setText(m_scheduler->statusText());
    m_now->setVisible(phase != Phase::Connecting);
    m_now->setText(phase == Phase::Stopped ? tr("Reconnect") : tr("Reconnect now"));
    m_cancel->setVisible(phase != Phase::Stopped);
    show();
}

}  // namespace st::ui

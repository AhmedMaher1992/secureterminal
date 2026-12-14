#pragma once
// Phase 15: the parts of the soak's judgement that can be wrong on their own, without Qt and without a running soak
// (tests/unit/test_soak_judge.cpp).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>

namespace soak {

/// Minute at which the panes that print `linesPerSecond` have filled their history of `historyLines`. The shell's own
/// loop needs a little longer than a second per round (measured in Phase 14: minute 35 instead of 33.3), hence 10 %.
[[nodiscard]] inline int historyFullMinute(int historyLines, int linesPerSecond) {
    return static_cast<int>(std::ceil(static_cast<double>(historyLines) / (60.0 * std::max(1, linesPerSecond)) * 1.1));
}

struct Window {
    int from = 10;            // first minute that is judged
    bool historiesFull = false;  // false: they do not fill up in a run of this length; growth of the history is judged too
};
/// The judging window when none is given: it starts 3 minutes after the histories are full and is at least 20 minutes
/// long. A run that is too short for that is judged from minute 10, and the report says so.
[[nodiscard]] inline Window defaultWindow(int minutes, int historyLines, int linesPerSecond) {
    const int full = historyFullMinute(historyLines, linesPerSecond) + 3;
    if (full + 20 <= minutes) return {std::max(10, full), true};
    return {10, false};
}

/// Panes the soak itself disconnected and is about to reconnect. Such a pane is not down: it counts as "in its planned
/// gap" until it runs again or until the gap is longer than planned, whichever comes first.
class PlannedGaps {
public:
    /// The pause the soak makes before it reconnects, plus the time a connection may need.
    static constexpr std::int64_t kPauseMs = 4000;
    static constexpr std::int64_t kConnectMs = 30000;

    void begin(std::uint64_t pane, std::int64_t nowMs) { m_until[pane] = nowMs + kPauseMs + kConnectMs; }
    /// `running`: the pane's state right now. A pane that runs after the pause has left its gap.
    [[nodiscard]] bool inGap(std::uint64_t pane, bool running, std::int64_t nowMs) {
        const auto it = m_until.find(pane);
        if (it == m_until.end()) return false;
        const bool pauseOver = nowMs >= it->second - kConnectMs;
        if (nowMs > it->second || (running && pauseOver)) {
            m_until.erase(it);
            return false;
        }
        return !running;
    }

private:
    std::map<std::uint64_t, std::int64_t> m_until;
};

}  // namespace soak

#pragma once

#include <QString>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "terminal/core/LineSource.h"
#include "terminal/core/Selection.h"

namespace st::ui {

struct TerminalSearchOptions {
    bool caseSensitive = false;
    bool wholeWord = false;
    std::int64_t firstLine = -1;
    std::int64_t endLine = -1;
};

struct TerminalSearchMatch {
    st::term::LinePoint start;
    st::term::LinePoint end;
    friend bool operator==(const TerminalSearchMatch&, const TerminalSearchMatch&) = default;
};

/// Incremental, cell-aware search over a live terminal line source. Call advance() in
/// bounded batches from the UI event loop; no whole-buffer text snapshot is made.
class TerminalSearchProvider {
public:
    enum class Direction { Forward, Backward };

    void begin(const st::term::LineSource& source, QString query, TerminalSearchOptions options,
               st::term::LinePoint from, Direction direction, bool wrap);
    /// Scans at most lineBudget rows. Returns true when a match or end-of-search is reached.
    bool advance(std::size_t lineBudget);
    void cancel() noexcept;

    [[nodiscard]] bool active() const noexcept { return m_active; }
    [[nodiscard]] bool found() const noexcept { return m_found; }
    [[nodiscard]] bool exhausted() const noexcept { return m_exhausted; }
    [[nodiscard]] const TerminalSearchMatch& match() const noexcept { return m_match; }
    [[nodiscard]] std::int64_t scannedLines() const noexcept { return m_scanned; }

private:
    bool scanOne(std::int64_t lineId, bool secondPass);
    void startSecondPass();

    const st::term::LineSource* m_source = nullptr;
    QString m_query;
    QString m_compareQuery;
    TerminalSearchOptions m_options;
    st::term::LinePoint m_from;
    Direction m_direction = Direction::Forward;
    bool m_wrap = true;
    bool m_active = false;
    bool m_found = false;
    bool m_exhausted = false;
    bool m_secondPass = false;
    std::int64_t m_first = 0;
    std::int64_t m_end = 0;
    std::int64_t m_line = 0;
    std::int64_t m_scanned = 0;
    TerminalSearchMatch m_match;
    QString m_carry;
    std::vector<st::term::LinePoint> m_carryPoints;
    bool m_carryWrapped = false;
    // Reused per scanned line (no per-line allocations once warmed up).
    QString m_rowText;
    std::vector<st::term::LinePoint> m_rowPoints;
    bool m_rowWrapped = false;
    std::vector<st::term::Cell> m_scratch;
    std::string m_utf8;
    QString m_combined;
    std::vector<st::term::LinePoint> m_combinedPoints;
};

}  // namespace st::ui

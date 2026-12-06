#pragma once

#include <QtTest>
#include <string>
#include <string_view>

#include "terminal/core/Harness.h"
#include "terminal/core/Selection.h"

namespace tt {

using namespace st::term;

inline QString qs(const std::string& s) {
    return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size()));
}

// Expands readable escapes (\e, \r, \n, \xHH ...) used in raw string literals.
inline std::string S(std::string_view script) { return TerminalHarness::decodeScript(script); }

inline Color idx(int i) { return indexedColor(static_cast<std::uint8_t>(i)); }

// Verifies the structural invariants every terminal state must satisfy.
inline QString checkInvariants(const Terminal& t) {
    const Screen& s = t.screen();
    if (s.cols() != t.cols() || s.rows() != t.rows()) {
        return "screen size mismatch";
    }
    const CursorState& c = t.cursor();
    if (c.row < 0 || c.row >= t.rows() || c.col < 0 || c.col >= t.cols()) {
        return QString("cursor out of bounds (%1,%2)").arg(c.row).arg(c.col);
    }
    if (s.scrollTop() < 0 || s.scrollTop() > s.scrollBottom() || s.scrollBottom() >= t.rows()) {
        return "bad scroll region";
    }
    for (int r = 0; r < t.rows(); ++r) {
        const Row& row = s.row(r);
        if (static_cast<int>(row.cells.size()) != t.cols()) {
            return QString("row %1 has wrong width").arg(r);
        }
        for (int col = 0; col < t.cols(); ++col) {
            const Cell& cell = row.cells[static_cast<std::size_t>(col)];
            if (cell.isWide() &&
                (col + 1 >= t.cols() || !row.cells[static_cast<std::size_t>(col) + 1].isContinuation())) {
                return QString("dangling wide cell at %1,%2").arg(r).arg(col);
            }
            if (cell.isContinuation() &&
                (col == 0 || !row.cells[static_cast<std::size_t>(col) - 1].isWide())) {
                return QString("orphan continuation at %1,%2").arg(r).arg(col);
            }
        }
    }
    return {};
}

}  // namespace tt

#define COMPARE_TEXT(actual, expected) QCOMPARE(tt::qs(actual), QString::fromUtf8(expected))
#define VERIFY_INVARIANTS(term) \
    do { const QString why_ = tt::checkInvariants(term); QVERIFY2(why_.isEmpty(), qPrintable(why_)); } while (false)

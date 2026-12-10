#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QString>
#include <vector>

namespace st::ui {

/// Matches the wait patterns of macros and logon actions against a pane's output (GUI thread). Shared by MacroRunner
/// and LogonRunner (Phase 11).
///
/// * Output is reduced to plain text (escape sequences, CR, BEL and NUL removed) and kept as UTF-8 in a bounded window
///   (the newest kWindowLimit bytes, trimmed in steps so trimming stays cheap during a flood).
/// * The search is incremental: each piece of output is examined once. A literal is compared byte for byte (UTF-8) and
///   found anywhere in the stream, also across lines, chunks and characters split between chunks. A regular expression
///   is tried on the new output in pieces of whole lines (at most kPieceLimit bytes each); the line still being written
///   is tried again as more of it arrives, and `^` matches at the start of a piece. A regular expression therefore
///   never matches across two pieces: patterns that match within one line always work.
/// * Runtime budget, like the highlighting guard: when matching takes more than kBudgetMs within kBudgetWindowMs, the
///   search reports OverBudget and the runner stops with a message. The terminal never waits for a slow pattern.
class OutputMatcher {
public:
    static constexpr qsizetype kWindowLimit = 64 * 1024;
    static constexpr qsizetype kPieceLimit = 4096;
    static constexpr double kBudgetMs = 50.0;
    static constexpr qint64 kBudgetWindowMs = 500;

    enum class Result { NoMatch, Matched, OverBudget };

    /// Starts looking for `pattern` in the output kept so far and in what arrives later.
    void setPattern(const QString& pattern, bool regex);
    /// Stops looking (output is still kept for a later wait).
    void clearPattern() noexcept { m_active = false; }
    [[nodiscard]] bool active() const noexcept { return m_active; }

    /// Adds output (raw bytes as received) and, while a pattern is set, searches the new part.
    Result feed(const QByteArray& bytes);
    /// Searches what has not been searched yet. On a match, the output up to the end of the match is consumed (a later
    /// wait only sees what followed it) and the pattern is cleared.
    Result search();
    /// Forgets all output and the pattern.
    void clear();

    /// Appends the plain text of terminal output (escape sequences and CR/BEL/NUL removed) to `out`.
    static void appendPlain(const QByteArray& bytes, int& escapeState, QByteArray& out);
    [[nodiscard]] static QByteArray plainBytes(const QByteArray& bytes, int& escapeState) {
        QByteArray out;
        appendPlain(bytes, escapeState, out);
        return out;
    }

    /// Literals (UTF-8) that every match of `pattern` must contain, derived conservatively from the pattern text
    /// (Phase 12). Empty when nothing can be said for sure: a top-level alternation, inline options, \Q..\E, escapes
    /// with arguments (\x, \p, \c, back references), POSIX classes, unusual braces. Literal runs inside groups,
    /// character classes and characters under a quantifier that allows zero repetitions are left out.
    [[nodiscard]] static std::vector<QByteArray> requiredLiterals(const QString& pattern);
    /// Tests only: compare with and without the literal prefilter.
    void setPrefilterEnabled(bool on) noexcept { m_prefilterEnabled = on; }
    /// Pieces skipped by the prefilter since the pattern was set (diagnostics, tests).
    [[nodiscard]] qint64 skippedPieces() const noexcept { return m_skipped; }

    /// The kept output (plain UTF-8).
    [[nodiscard]] const QByteArray& window() const noexcept { return m_window; }
    /// Milliseconds spent matching in the current budget window (diagnostics, tests).
    [[nodiscard]] double spentMs() const noexcept { return m_spentMs; }

private:
    Result searchLiteral();
    Result searchRegex();
    void consume(qsizetype end);
    void trim();
    bool charge(qint64 nanos);  // true when over budget

    QByteArray m_window;
    int m_escape = 0;
    qsizetype m_scanned = 0;  // m_window before this index was already searched for the current pattern
    bool m_active = false;
    bool m_regex = false;
    QByteArray m_needle;  // UTF-8
    QRegularExpression m_re;
    std::vector<QByteArray> m_required;  // a piece without all of these cannot match (requiredLiterals)
    bool m_prefilterEnabled = true;
    qint64 m_skipped = 0;
    QElapsedTimer m_budgetClock;
    double m_spentMs = 0;
};

}  // namespace st::ui

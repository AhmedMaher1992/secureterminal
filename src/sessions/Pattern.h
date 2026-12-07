#pragma once

#include <optional>
#include <string>

namespace st::sessions {

/// Literal or regular-expression patterns used by keyword highlighting and logon actions. Regular expressions are
/// PCRE2 (QRegularExpression, the engine that also evaluates them at run time). A pattern is data: it can only match.
struct PatternCheck {
    bool ok = false;
    std::string error;        // why it was rejected (syntax, empty, too slow)
    double worstMicros = 0;   // slowest match over the adversarial sample rows
};

/// Largest time one pattern may take on one 200-column row of the adversarial sample (repeated characters, long words,
/// near-misses that drive backtracking). Ten rules at this limit would still repaint 60 rows in well under a frame.
inline constexpr double kPatternBudgetMicros = 1000.0;
inline constexpr std::size_t kMaxPatternLength = 512;

/// Compiles the pattern and times it against the sample; rejects empty, invalid or too slow patterns.
[[nodiscard]] PatternCheck checkPattern(const std::string& pattern, bool regex, bool caseSensitive);

}  // namespace st::sessions

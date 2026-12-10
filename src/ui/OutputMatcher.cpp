#include "ui/OutputMatcher.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#define ST_MATCHER_SSE2 1
#endif

namespace st::ui {

namespace {

bool special(unsigned char c) { return c == 0x1b || c == '\r' || c == 0x07 || c == 0; }

// The first byte in [p, end) that is ESC, CR, BEL or NUL (or end): the rest of a run of ordinary text.
const char* nextSpecial(const char* p, const char* end) {
#ifdef ST_MATCHER_SSE2
    const __m128i esc = _mm_set1_epi8(0x1b), cr = _mm_set1_epi8('\r'), bel = _mm_set1_epi8(0x07), nul = _mm_setzero_si128();
    while (end - p >= 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
        const __m128i hit = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, esc), _mm_cmpeq_epi8(v, cr)),
                                         _mm_or_si128(_mm_cmpeq_epi8(v, bel), _mm_cmpeq_epi8(v, nul)));
        const int mask = _mm_movemask_epi8(hit);
        if (mask != 0) {
            unsigned long index = 0;
#if defined(_MSC_VER)
            _BitScanForward(&index, static_cast<unsigned long>(mask));
#else
            index = static_cast<unsigned long>(__builtin_ctz(static_cast<unsigned>(mask)));
#endif
            return p + index;
        }
        p += 16;
    }
#endif
    while (p < end && !special(static_cast<unsigned char>(*p))) ++p;
    return p;
}

}  // namespace

void OutputMatcher::appendPlain(const QByteArray& bytes, int& state, QByteArray& out) {
    // States: 0 text, 1 after ESC, 2 CSI, 3 OSC/DCS string, 4 ESC inside a string (possible ST).
    const char* p = bytes.constData();
    const char* const end = p + bytes.size();
    while (p < end) {
        if (state == 0) {
            const char* run = p;
            p = nextSpecial(p, end);  // most output is plain text: copied in one go
            if (p > run) out.append(run, p - run);
            if (p == end) break;
            if (*p == 0x1b) state = 1;
            ++p;  // CR, BEL and NUL are dropped
            continue;
        }
        const auto c = static_cast<unsigned char>(*p++);
        switch (state) {
            case 1: state = c == '[' ? 2 : (c == ']' || c == 'P' || c == '_' || c == '^') ? 3 : 0; break;
            case 2:
                if (c >= 0x40 && c <= 0x7e) state = 0;
                break;
            case 3:
                if (c == 0x07) state = 0;
                else if (c == 0x1b) state = 4;
                break;
            case 4: state = c == '\\' ? 0 : 3; break;
            default: state = 0;
        }
    }
}

namespace {

bool isDigit(char32_t c) { return c >= '0' && c <= '9'; }
bool isAlnum(char32_t c) { return isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Reads a quantifier at p[i]. Returns its length (0: none) and its minimum; -1 for a brace that is not a quantifier
// of the plain {n}, {n,} or {n,m} form (the caller gives up rather than guess what PCRE2 makes of it).
int quantifierAt(const std::u32string& p, size_t i, int& min) {
    if (i >= p.size()) return 0;
    if (p[i] == '?' || p[i] == '*') { min = 0; return 1; }
    if (p[i] == '+') { min = 1; return 1; }
    if (p[i] != '{') return 0;
    size_t j = i + 1;
    long n = 0;
    if (j >= p.size() || !isDigit(p[j])) return -1;
    while (j < p.size() && isDigit(p[j])) { n = std::min<long>(n * 10 + static_cast<long>(p[j] - '0'), 100000); ++j; }
    if (j < p.size() && p[j] == ',') {
        ++j;
        while (j < p.size() && isDigit(p[j])) ++j;
    }
    if (j >= p.size() || p[j] != '}') return -1;
    min = static_cast<int>(n);
    return static_cast<int>(j - i + 1);
}

// Skips a quantifier (with its lazy/possessive suffix) at p[i]. Returns false when the text cannot be read safely.
bool skipQuantifier(const std::u32string& p, size_t& i, int* minOut) {
    int min = 1;
    const int len = quantifierAt(p, i, min);
    if (len < 0) return false;
    if (minOut != nullptr) *minOut = len == 0 ? 1 : min;
    if (len == 0) return true;
    i += static_cast<size_t>(len);
    if (i < p.size() && (p[i] == '?' || p[i] == '+')) ++i;
    int dummy = 0;
    return quantifierAt(p, i, dummy) == 0;  // a quantifier on a quantifier: give up
}

// Skips a character class starting at p[i] == '['. Returns false if it does not end.
bool skipClass(const std::u32string& p, size_t& i) {
    ++i;
    if (i < p.size() && p[i] == '^') ++i;
    if (i < p.size() && p[i] == ']') ++i;  // a leading ] is a member
    while (i < p.size() && p[i] != ']') {
        if (p[i] == '\\') ++i;
        ++i;
    }
    if (i >= p.size()) return false;
    ++i;
    return true;
}

// Escapes without arguments that match something other than one literal character (or nothing).
bool plainEscape(char32_t c) { return std::u32string_view(U"dDwWsSbBhHvVRAzZGntrfe").find(c) != std::u32string_view::npos; }

}  // namespace

std::vector<QByteArray> OutputMatcher::requiredLiterals(const QString& pattern) {
    std::u32string p;
    for (const char32_t c : pattern.toUcs4()) p.push_back(c);
    // Constructs whose effect on literals is not read here: give up.
    const auto has = [&p](std::u32string_view s) { return p.find(s) != std::u32string::npos; };
    if (has(U"\\Q") || has(U"[:") || has(U"[.") || has(U"[=") || has(U"(*")) return {};

    std::vector<std::u32string> runs;
    std::u32string run;
    const auto endRun = [&] {
        if (!run.empty()) runs.push_back(run);
        run.clear();
    };
    size_t i = 0;
    while (i < p.size()) {
        const char32_t c = p[i];
        if (c == '|') return {};  // a top-level alternative: no literal is required
        if (c == '(') {
            if (i + 1 < p.size() && p[i + 1] == '?') {
                // Groups that do not change how the rest is matched; anything else (inline options) gives up.
                const std::u32string_view rest(p.data() + i + 2, p.size() - i - 2);
                const bool known = rest.starts_with(U":") || rest.starts_with(U"=") || rest.starts_with(U"!") || rest.starts_with(U"<=") ||
                                   rest.starts_with(U"<!") || rest.starts_with(U"P<") || (rest.starts_with(U"<") && rest.size() > 1 && isAlnum(rest[1])) ||
                                   rest.starts_with(U"'");
                if (!known) return {};
            }
            endRun();
            int depth = 0;
            while (i < p.size()) {
                if (p[i] == '\\') { i += 2; continue; }
                if (p[i] == '[') {
                    if (!skipClass(p, i)) return {};
                    continue;
                }
                if (p[i] == '(') ++depth;
                if (p[i] == ')' && --depth == 0) break;
                ++i;
            }
            if (i >= p.size()) return {};
            ++i;
            if (!skipQuantifier(p, i, nullptr)) return {};
            continue;
        }
        if (c == ')') return {};  // unbalanced
        if (c == '[') {
            endRun();
            if (!skipClass(p, i) || !skipQuantifier(p, i, nullptr)) return {};
            continue;
        }
        if (c == '.' || c == '^' || c == '$') {
            endRun();
            ++i;
            if (!skipQuantifier(p, i, nullptr)) return {};
            continue;
        }
        if (c == '?' || c == '*' || c == '+') return {};  // a quantifier with nothing before it
        int ignored = 0;
        if (c == '{' && quantifierAt(p, i, ignored) != 0) return {};  // a brace quantifier with nothing before it
        char32_t literal = c;
        size_t next = i + 1;
        if (c == '\\') {
            if (i + 1 >= p.size()) return {};
            const char32_t e = p[i + 1];
            if (isAlnum(e)) {
                if (!plainEscape(e)) return {};  // \x.., \p{..}, \c., \k<..>, \1, ...: not read here
                endRun();
                i += 2;
                if (!skipQuantifier(p, i, nullptr)) return {};
                continue;
            }
            literal = e;  // an escaped punctuation character stands for itself
            next = i + 2;
        }
        i = next;
        int min = 1;
        const size_t before = i;
        if (!skipQuantifier(p, i, &min)) return {};
        if (i == before) {
            run.push_back(literal);
        } else {
            if (min >= 1) run.push_back(literal);  // present at least once, but what follows need not be adjacent
            endRun();
        }
    }
    endRun();
    std::vector<QByteArray> out;
    for (const std::u32string& r : runs) {
        // Invalid UTF-8 in the output decodes to U+FFFD, which a byte search would not find: give up on such a pattern.
        if (r.find(char32_t{0xFFFD}) != std::u32string::npos) return {};
        const QByteArray utf8 = QString::fromUcs4(r.data(), static_cast<qsizetype>(r.size())).toUtf8();
        if (std::find(out.begin(), out.end(), utf8) == out.end()) out.push_back(utf8);
    }
    // Longest first: the rarest literal usually rules a piece out soonest.
    std::stable_sort(out.begin(), out.end(), [](const QByteArray& a, const QByteArray& b) { return a.size() > b.size(); });
    return out;
}

void OutputMatcher::setPattern(const QString& pattern, bool regex) {
    m_active = !pattern.isEmpty();
    m_regex = regex;
    m_scanned = 0;
    m_skipped = 0;
    m_required.clear();
    if (regex) {
        m_re = QRegularExpression(pattern);
        m_re.optimize();
        m_needle.clear();
        // No options are set on m_re; requiredLiterals relies on case-sensitive, non-extended matching.
        if (m_re.isValid()) m_required = requiredLiterals(pattern);
    } else {
        m_needle = pattern.toUtf8();
        m_re = QRegularExpression();
    }
}

OutputMatcher::Result OutputMatcher::feed(const QByteArray& bytes) {
    appendPlain(bytes, m_escape, m_window);
    Result r = Result::NoMatch;
    if (m_active) r = search();  // before trimming: a large chunk is searched completely
    trim();
    return r;
}

OutputMatcher::Result OutputMatcher::search() {
    if (!m_active) return Result::NoMatch;
    return m_regex ? searchRegex() : searchLiteral();
}

OutputMatcher::Result OutputMatcher::searchLiteral() {
    QElapsedTimer t;
    t.start();
    const qsizetype from = std::max<qsizetype>(0, m_scanned - (m_needle.size() - 1));
    const qsizetype at = m_window.indexOf(m_needle, from);
    const bool over = charge(t.nsecsElapsed());
    if (at >= 0) {
        consume(at + m_needle.size());
        return Result::Matched;
    }
    m_scanned = m_window.size();
    return over ? Result::OverBudget : Result::NoMatch;
}

OutputMatcher::Result OutputMatcher::searchRegex() {
    const qsizetype size = m_window.size();
    qsizetype pos = m_scanned;
    while (pos < size) {
        const qsizetype limit = std::min(size, pos + kPieceLimit);
        // The piece ends after its last complete line; the rest of the window follows in the next piece.
        qsizetype end = limit;
        qsizetype completeEnd = pos;  // where the next search starts if nothing matches here
        const qsizetype lastNl = m_window.lastIndexOf('\n', limit - 1);
        if (lastNl >= pos) completeEnd = lastNl + 1;
        if (limit < size) {
            if (lastNl >= pos) {
                end = lastNl + 1;
            } else {
                // A line longer than a piece is cut, but never inside a UTF-8 character.
                while (end > pos + 1 && (static_cast<unsigned char>(m_window[end]) & 0xC0) == 0x80) --end;
            }
            completeEnd = end;
        }
        QElapsedTimer t;
        t.start();
        if (m_prefilterEnabled && !m_required.empty()) {
            // A piece that lacks a required literal cannot match: no UTF-16 conversion, no PCRE2 (Phase 12).
            const QByteArrayView view(m_window.constData() + pos, end - pos);
            const bool possible = std::all_of(m_required.begin(), m_required.end(), [&view](const QByteArray& lit) { return view.indexOf(lit) >= 0; });
            if (!possible) {
                const bool over = charge(t.nsecsElapsed());
                ++m_skipped;
                m_scanned = std::max(m_scanned, completeEnd);
                if (over) return Result::OverBudget;
                if (end == size) break;
                pos = end;
                continue;
            }
        }
        const QString piece = QString::fromUtf8(m_window.constData() + pos, end - pos);
        const auto m = m_re.match(piece);
        const bool over = charge(t.nsecsElapsed());
        if (m.hasMatch()) {
            // UTF-16 end of the match back to bytes (clamped: invalid UTF-8 decodes to longer replacement characters).
            consume(pos + std::min<qsizetype>(end - pos, piece.left(m.capturedEnd()).toUtf8().size()));
            return Result::Matched;
        }
        m_scanned = std::max(m_scanned, completeEnd);
        if (over) return Result::OverBudget;
        if (end == size) break;  // the unfinished last line (if any) is tried again when more of it arrives
        pos = end;
    }
    return Result::NoMatch;
}

bool OutputMatcher::charge(qint64 nanos) {
    if (!m_budgetClock.isValid() || m_budgetClock.elapsed() > kBudgetWindowMs) {
        m_budgetClock.start();
        m_spentMs = 0;
    }
    m_spentMs += static_cast<double>(nanos) / 1e6;
    return m_spentMs > kBudgetMs;
}

void OutputMatcher::consume(qsizetype end) {
    m_window.remove(0, end);  // later waits only see output after this match
    m_scanned = 0;
    m_active = false;
}

void OutputMatcher::trim() {
    // Trimmed in steps (at twice the limit, down to the limit) so a flood does not move 64 KiB per chunk.
    if (m_window.size() <= 2 * kWindowLimit) return;
    qsizetype drop = m_window.size() - kWindowLimit;
    while (drop < m_window.size() && (static_cast<unsigned char>(m_window[drop]) & 0xC0) == 0x80) ++drop;  // whole characters
    m_window.remove(0, drop);
    m_scanned = std::max<qsizetype>(0, m_scanned - drop);
}

void OutputMatcher::clear() {
    m_window.clear();
    m_escape = 0;
    m_scanned = 0;
    m_active = false;
}

}  // namespace st::ui

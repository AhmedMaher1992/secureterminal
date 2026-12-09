#include "ui/OutputMatcher.h"

#include <algorithm>
#include <cstring>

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

void OutputMatcher::setPattern(const QString& pattern, bool regex) {
    m_active = !pattern.isEmpty();
    m_regex = regex;
    m_scanned = 0;
    if (regex) {
        m_re = QRegularExpression(pattern);
        m_re.optimize();
        m_needle.clear();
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

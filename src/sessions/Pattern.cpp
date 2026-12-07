#include "sessions/Pattern.h"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QString>
#include <algorithm>
#include <vector>

namespace st::sessions {

namespace {

// Rows that make backtracking regular expressions slow: long runs of one character ending in a mismatch, alternating
// characters, words, digits, punctuation and spaces, each 200 columns wide.
const std::vector<QString>& adversarialRows() {
    static const std::vector<QString> rows = [] {
        std::vector<QString> r;
        r.push_back(QString(199, QLatin1Char('a')) + QLatin1Char('!'));
        r.push_back(QString(200, QLatin1Char(' ')));
        r.push_back(QString(200, QLatin1Char('0')));
        r.push_back(QString(QStringLiteral("ab")).repeated(100));
        r.push_back(QString(QStringLiteral("error warning failed ")).repeated(10).left(200));
        r.push_back(QString(QStringLiteral("x=1;y=22,z:333 /path/to/file.log ")).repeated(7).left(200));
        r.push_back(QString(QStringLiteral("https://example.com/a/b?c=d&e=f ")).repeated(7).left(200));
        r.push_back(QString(QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaX")).repeated(7).left(200));
        return r;
    }();
    return rows;
}

}  // namespace

PatternCheck checkPattern(const std::string& pattern, bool regex, bool caseSensitive) {
    PatternCheck out;
    if (pattern.empty()) {
        out.error = "the pattern is empty";
        return out;
    }
    if (pattern.size() > kMaxPatternLength) {
        out.error = "the pattern is longer than 512 characters";
        return out;
    }
    const QString text = QString::fromUtf8(pattern.data(), static_cast<qsizetype>(pattern.size()));
    QRegularExpression re(regex ? text : QRegularExpression::escape(text),
                          caseSensitive ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption);
    if (!re.isValid()) {
        out.error = "invalid regular expression: " + re.errorString().toStdString();
        return out;
    }
    if (regex && re.match(QString()).hasMatch()) {
        out.error = "the regular expression matches empty text";
        return out;
    }
    re.optimize();
    // Wall-clock time is noisy (a preempted thread, the first JIT compilation), so each row is timed three times after
    // a warm-up and the fastest run counts. A pattern with catastrophic backtracking is slow on every run.
    (void)re.match(adversarialRows().front());
    QElapsedTimer t;
    for (const QString& row : adversarialRows()) {
        double best = -1;
        for (int run = 0; run < 3; ++run) {
            t.start();
            auto it = re.globalMatch(row);
            int matches = 0;
            while (it.hasNext() && matches < 400) {
                (void)it.next();
                ++matches;
            }
            const double us = static_cast<double>(t.nsecsElapsed()) / 1000.0;
            best = best < 0 ? us : std::min(best, us);
            if (us > kPatternBudgetMicros * 20) {
                break;  // clearly too slow; one run is enough
            }
        }
        out.worstMicros = std::max(out.worstMicros, best);
        if (out.worstMicros > kPatternBudgetMicros * 20) {
            break;
        }
    }
    if (out.worstMicros > kPatternBudgetMicros) {
        out.error = "the regular expression is too slow (" + std::to_string(static_cast<long long>(out.worstMicros)) +
                    " us on a 200-column row; the limit is 1000 us)";
        return out;
    }
    out.ok = true;
    return out;
}

}  // namespace st::sessions

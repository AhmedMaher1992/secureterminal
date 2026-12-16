#include "ui/SendQueue.h"

#include <algorithm>
#include <utility>

#include "common/Logger.h"
#include "security/SecureString.h"

namespace st::ui {

namespace {

constexpr int kPollMs = 25;
constexpr int kUnknownMs = 100;
constexpr qsizetype kMaxTyped = 64 * 1024;

int countLines(const QByteArray& bytes) {
    int n = static_cast<int>(bytes.count('\r') + bytes.count('\n')) - static_cast<int>(bytes.count("\r\n"));
    return n;
}

// The length of the character that starts at `at` (UTF-8; CR LF counts as one).
qsizetype characterAt(const QByteArray& b, qsizetype at) {
    const auto c = static_cast<unsigned char>(b[at]);
    if (c == '\r' && at + 1 < b.size() && b[at + 1] == '\n') return 2;
    const qsizetype want = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    qsizetype n = 1;
    while (n < want && at + n < b.size() && (static_cast<unsigned char>(b[at + n]) & 0xC0) == 0x80) ++n;
    return n;
}

bool endsLine(const QByteArray& piece) { return piece.endsWith('\r') || piece.endsWith('\n'); }

}  // namespace

SendQueue::SendQueue(Rules rules, QObject* parent) : QObject(parent), m_rules(std::move(rules)) {
    m_timer.setSingleShot(true);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, [this] { pump(); });
    m_changeTimer.setSingleShot(true);
    connect(&m_changeTimer, &QTimer::timeout, this, &SendQueue::changed);
}

SendQueue::~SendQueue() {
    // The pane goes: nobody is told, but secrets do not stay behind.
    if (m_current) wipe(m_current->job);
    for (Job& j : m_waiting) wipe(j);
}

void SendQueue::wipe(Job& job) {
    if (job.secret && !job.bytes.isEmpty()) st::security::secureZero(job.bytes.data(), static_cast<std::size_t>(job.bytes.size()));
    job.bytes.clear();
}

bool SendQueue::send(Job job, QString* why) {
    const auto refuse = [&](const QString& reason) {
        if (why != nullptr) *why = reason;
        wipe(job);
        return false;
    };
    if (const auto reason = m_rules.refused()) return refuse(*reason);
    if (m_waiting.size() >= kMaxJobs) return refuse(tr("too much is waiting to be sent here already"));
    if (!job.source && job.bytes.isEmpty()) {
        if (job.done) job.done({true, 0, 0, 0, {}});
        return true;
    }
    if (!m_notice.isEmpty()) m_notice.clear();
    const bool direct = !busy();
    if (!direct) job.answersPrompt = false;  // whatever the pane asks when its turn comes, this was not meant as the answer
    m_waiting.push_back(std::move(job));
    pump(direct);
    touch();
    return true;
}

bool SendQueue::exhausted() const {
    const Active& a = *m_current;
    return a.offset >= a.job.bytes.size() && (!a.job.source || a.job.source->atEnd());
}

// The next bytes to write, by the pacing of the job. A piece never ends inside a character.
QByteArray SendQueue::nextPiece() {
    Active& a = *m_current;
    if (a.job.source && a.job.bytes.size() - a.offset < kPiece && !a.job.source->atEnd()) {
        a.job.bytes.remove(0, a.offset);  // what was sent goes; at most one piece is kept
        a.offset = 0;
        a.job.bytes += a.job.source->take(kPiece);
    }
    const qsizetype left = a.job.bytes.size() - a.offset;
    if (left <= 0) return {};
    const QByteArray& b = a.job.bytes;
    qsizetype n = left;
    if (a.job.binary) {
        n = std::min(left, a.job.pacing.charDelayMs > 0 ? qsizetype(1) : kPiece);
    } else if (a.job.pacing.charDelayMs > 0) {
        n = characterAt(b, a.offset);
    } else if (!a.job.pacing.immediate()) {
        qsizetype end = a.offset;
        while (end < b.size() && b[end] != '\r' && b[end] != '\n') ++end;
        if (end < b.size()) n = end + characterAt(b, end) - a.offset;
        n = std::min(n, kPiece);
    } else if (left > kPiece) {
        // Whole lines where there are any: whether the pane asks for a password is only looked at between lines.
        const qsizetype cr = b.lastIndexOf('\r', a.offset + kPiece - 1);
        n = cr >= a.offset ? cr + 1 - a.offset : kPiece;
    }
    if (n < left && !a.job.binary) {
        while (n > 1 && (static_cast<unsigned char>(b[a.offset + n]) & 0xC0) == 0x80) --n;  // not inside a character
    }
    QByteArray piece = b.mid(a.offset, n);
    a.offset += n;
    return piece;
}

void SendQueue::write(const QByteArray& bytes, bool binary) { m_rules.write(bytes, binary); }

void SendQueue::flushTyped() {
    if (m_typed.isEmpty()) return;
    const QByteArray typed = std::exchange(m_typed, {});
    write(typed, false);
}

void SendQueue::waitFor(Wait wait, int ms) {
    m_wait = wait;
    m_timer.start(std::max(0, ms));
    touch();
}

void SendQueue::pump(bool direct) {
    if (m_pumping) return;  // a write that delivered output or ended the connection at once
    m_pumping = true;
    // Ends when there is nothing to do, or something to wait for.
    for (;;) {
        if (!m_current) {
            if (m_waiting.empty()) {
                m_wait = Wait::Nothing;
                break;
            }
            m_current = std::make_unique<Active>();
            m_current->job = std::move(m_waiting.front());
            m_current->direct = std::exchange(direct, false);
            m_waiting.pop_front();
            m_current->totalLines = m_current->job.source || m_current->job.binary ? 0 : countLines(m_current->job.bytes);
        }
        if (const auto reason = m_rules.refused()) {
            m_pumping = false;
            stop(*reason);
            return;
        }
        Active& a = *m_current;
        if (m_wait == Wait::Prompt && m_timer.isActive()) break;  // feed() goes on
        if (m_wait == Wait::Prompt) {  // the timer ran out
            m_pumping = false;
            stop(tr("\"%1\" did not appear within %2 s").arg(QString::fromStdString(a.job.pacing.prompt).left(60)).arg(a.job.pacing.promptTimeoutMs / 1000.0));
            return;
        }
        if (m_gapMs > 0) {  // the pause after the last write
            const qint64 left = m_gapMs * qint64(1000000) - m_gap.nsecsElapsed();
            if (left > 0) {
                waitFor(Wait::Pace, static_cast<int>((left + 999999) / 1000000));
                break;
            }
            m_gapMs = 0;
        }
        if (a.handedOver) {
            if (m_rules.unsent() > kTail) {
                waitFor(Wait::Slow, kPollMs);
                break;
            }
            finish(true, {});
            continue;
        }
        if (a.lineStart) flushTyped();
        if (m_rules.unsent() > kUnsentHigh) {
            waitFor(Wait::Slow, kPollMs);
            break;
        }
        if (a.lineStart && !a.job.binary && !(a.first && a.job.answersPrompt)) {
            const Prompt prompt = m_rules.prompt();
            if (prompt == Prompt::Secret) {
                m_unknown.invalidate();
                waitFor(Wait::Secret, kPollMs);
                break;
            }
            // The first line of a text that begins now goes out with the call, as it always did.
            if (prompt == Prompt::Unknown && !(a.first && a.direct)) {
                // Not for ever: a program that prints without end never lets the screen catch up.
                if (!m_unknown.isValid()) m_unknown.start();
                if (m_unknown.elapsed() < kUnknownMs) {
                    waitFor(m_wait == Wait::Secret ? Wait::Secret : Wait::Pace, 2);
                    break;
                }
            }
            m_unknown.invalidate();
        }
        const QByteArray piece = nextPiece();
        if (piece.isEmpty()) {
            if (a.job.source && !a.job.source->error().isEmpty()) {
                m_pumping = false;
                stop(a.job.source->error());
                return;
            }
            if (!exhausted()) {
                waitFor(Wait::Source, kPollMs);
                break;
            }
            finish(true, {});
            continue;
        }
        a.first = false;
        a.lineStart = !a.job.binary && endsLine(piece);
        a.lines += a.job.binary ? 0 : countLines(piece);
        a.sent += piece.size();
        const auto pacing = a.job.pacing;
        const bool more = !exhausted();
        const bool waitsForPrompt = more && a.lineStart && !pacing.prompt.empty();
        if (waitsForPrompt) {  // before the write: the answer can come during it
            m_matcher.clear();
            m_matcher.setPattern(QString::fromStdString(pacing.prompt), pacing.promptRegex);
            m_wait = Wait::Prompt;
            m_timer.start(pacing.promptTimeoutMs);
        } else {
            m_wait = Wait::Nothing;
        }
        const int pause = a.lineStart && pacing.lineDelayMs > 0 ? pacing.lineDelayMs : pacing.charDelayMs;
        if (pause > 0) {
            m_gapMs = pause;
            m_gap.start();
        }
        const Active* before = m_current.get();
        write(piece, a.job.binary || a.job.verbatim);
        touch();
        if (m_current.get() != before) continue;  // stopped during the write
        if (!more) {
            if (m_rules.unsent() > kTail) a.handedOver = true;
            else finish(true, {});
            continue;
        }
        if (waitsForPrompt) {
            if (m_wait == Wait::Prompt) break;
            continue;  // it came during the write
        }
        if (pause <= 0) {  // a long text: the event loop gets its turn
            waitFor(Wait::Nothing, 0);
            break;
        }
    }
    m_pumping = false;
}

void SendQueue::feed(const QByteArray& bytes) {
    if (m_wait != Wait::Prompt) return;
    const auto result = m_matcher.feed(bytes);
    if (result == OutputMatcher::Result::NoMatch) return;
    m_wait = Wait::Nothing;
    m_timer.stop();
    if (result == OutputMatcher::Result::OverBudget) {
        stop(tr("looking for the prompt takes too long for this much output; a plain text or a simpler pattern keeps up"));
        return;
    }
    // From the event loop: this runs inside the delivery of output.
    m_timer.start(0);
}

bool SendQueue::typed(const QByteArray& bytes) {
    if (!busy()) return false;
    if (bytes.contains('\x03')) {
        m_typed.clear();  // it was typed into a line that Ctrl+C throws away
        stop(tr("you pressed Ctrl+C"));
        return false;
    }
    if (!m_current || m_current->lineStart || m_current->job.binary) return false;
    if (m_typed.size() + bytes.size() <= kMaxTyped) m_typed += bytes;
    touch();
    return true;
}

QString SendQueue::describe(const Active& a) const {
    if (a.job.binary || a.totalLines <= 1) {
        const qint64 total = a.job.source ? a.job.source->totalBytes() : a.sent + a.job.bytes.size() - a.offset;
        return total > 0 ? tr("%1 of %2 bytes").arg(a.sent).arg(total) : tr("%1 bytes").arg(a.sent);
    }
    return tr("%1 of %2 lines").arg(a.lines).arg(a.totalLines);
}

void SendQueue::finish(bool complete, const QString& reason) {
    const std::unique_ptr<Active> a = std::move(m_current);
    wipe(a->job);
    if (complete && !a->lineStart && !m_typed.isEmpty()) flushTyped();  // the text had no line end: typing follows it
    if (a->job.done) a->job.done({complete, a->lines, a->totalLines, a->sent, reason});
}

void SendQueue::stop(const QString& reason) {
    if (!busy()) return;
    m_timer.stop();
    m_wait = Wait::Nothing;
    m_gapMs = 0;
    QString text;
    // What the connection holds is not sent any more either. Counted back, so that the message is true.
    if (const std::size_t dropped = m_rules.discard ? m_rules.discard() : 0; dropped > 0 && m_current) {
        Active& a = *m_current;
        const qint64 back = std::min<qint64>(static_cast<qint64>(dropped), a.sent);
        a.sent -= back;
        if (!a.job.binary && !a.job.source && back <= a.offset) a.lines -= countLines(a.job.bytes.mid(a.offset - back, back));
    }
    if (m_current && !m_current->job.quiet) {
        text = tr("Stopped sending %1 after %2: %3. The rest was discarded.").arg(m_current->job.what, describe(*m_current), reason);
    }
    std::deque<Job> dropped = std::move(m_waiting);
    m_waiting.clear();
    const int others = static_cast<int>(std::count_if(dropped.begin(), dropped.end(), [](const Job& j) { return !j.quiet; }));
    if (others > 0) {
        text += (text.isEmpty() ? QString() : QStringLiteral(" ")) +
                tr("%n more text(s) waited and were not sent: %1.", nullptr, others).arg(reason);
    }
    ST_INFO("send", "stopped ({} waiting)", dropped.size());
    // Typed into the line that ends here: kept only when the connection may still get it.
    if (!m_rules.refused()) flushTyped();
    m_typed.clear();
    if (m_current) finish(false, reason);
    for (Job& j : dropped) {
        wipe(j);
        if (j.done) j.done({false, 0, 0, 0, reason});
    }
    if (!text.isEmpty()) {
        m_notice = text;
        emit stopped(text);
    }
    emit changed();
}

void SendQueue::cancel(const void* owner) {
    if (owner == nullptr) return;
    for (auto it = m_waiting.begin(); it != m_waiting.end();) {
        if (it->owner == owner) {
            wipe(*it);
            it = m_waiting.erase(it);
        } else {
            ++it;
        }
    }
    if (m_current && m_current->job.owner == owner) {
        m_current->job.done = {};
        if (m_rules.discard) (void)m_rules.discard();
        m_timer.stop();
        m_wait = Wait::Nothing;
        finish(false, {});
        if (!m_pumping) m_timer.start(0);  // the next one, from the event loop
    }
    touch();
}

void SendQueue::dismiss() {
    if (m_notice.isEmpty()) return;
    m_notice.clear();
    emit changed();
}

qint64 SendQueue::heldBytes() const {
    qint64 n = m_typed.size();
    if (m_current) n += m_current->job.bytes.size();
    for (const Job& j : m_waiting) n += j.bytes.size();
    return n;
}

QString SendQueue::statusText() const {
    if (!m_current || m_current->job.quiet) return m_notice;
    const Active& a = *m_current;
    QString text = tr("Sending %1: %2").arg(a.job.what, describe(a));
    switch (m_wait) {
        case Wait::Prompt: text += tr(", waiting for \"%1\"").arg(QString::fromStdString(a.job.pacing.prompt).left(60)); break;
        case Wait::Secret: text += tr(", waiting: the session asks for a password or a code"); break;
        case Wait::Slow: text += tr(", waiting: the connection is slow"); break;
        case Wait::Source: text += tr(", reading the file"); break;
        case Wait::Nothing:
        case Wait::Pace: break;
    }
    if (!m_waiting.empty()) text += tr(" (%n more waiting)", nullptr, static_cast<int>(m_waiting.size()));
    return text;
}

constexpr int kChangedMs = 250;

// Progress for the bar, at most four times a second.
void SendQueue::touch() {
    if (m_changeTimer.isActive()) return;
    if (!m_changed.isValid() || m_changed.elapsed() >= kChangedMs) {
        m_changed.start();
        emit changed();
    } else {
        m_changeTimer.start(kChangedMs - static_cast<int>(m_changed.elapsed()));
    }
}

}  // namespace st::ui

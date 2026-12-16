#include "terminal/TerminalSession.h"

#include <QDateTime>
#include <algorithm>
#include <QMetaObject>

#include "common/Logger.h"

namespace st::terminal {

namespace {
// Parse step: sized from the measured parse rate so that one step costs about kStepTime. A step cannot be interrupted,
// so a fixed 64 KB step overran the 8 ms slice by up to 70x on unoptimised builds (risk 8 in docs/decisions.md).
constexpr qsizetype kMinStep = 256;
constexpr qsizetype kMaxStep = 64 * 1024;
constexpr double kStepSeconds = 0.002;
// Flow control: the backlog may hold at most kBacklogSeconds of parsing at the measured rate, so the time to drain
// it (and therefore to show the answer to Ctrl+C) is bounded on slow machines and builds too.
constexpr double kBacklogSeconds = 0.25;
constexpr qint64 kMinHighWater = 64 * 1024;
constexpr qint64 kMaxHighWater = 4 * 1024 * 1024;
constexpr qint64 kInitialHighWater = 1024 * 1024;
}

TerminalSession::TerminalSession(const st::term::TerminalConfig& config, QObject* parent)
    : QObject(parent), m_terminal(std::make_unique<st::term::Terminal>(config)),
      m_recorder(std::make_unique<TerminalRecorder>()) {
    connect(m_recorder.get(), &TerminalRecorder::stateChanged, this, &TerminalSession::recordingStateChanged);
    connect(m_recorder.get(), &TerminalRecorder::failed, this, &TerminalSession::recordingError);
    auto& cb = m_terminal->callbacks;
    cb.output = [this](std::string_view bytes) {
        emit outputReady(QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size())));
    };
    cb.titleChanged = [this](std::string_view title) {
        emit titleChanged(QString::fromUtf8(title.data(), static_cast<qsizetype>(title.size())));
    };
    cb.bell = [this] { emit bell(); };
    cb.screenSwitched = [this](bool alternate) {
        clearSelection();
        emit screenSwitched(alternate);
    };
}

TerminalSession::~TerminalSession() = default;

void TerminalSession::attachTransport(TerminalTransport* transport) {
    m_transport = transport;
    m_outputPaused = false;  // a replacement transport starts reading; flow control re-evaluates on the next enqueue
    connect(transport, &TerminalTransport::dataReceived, this, &TerminalSession::receiveFromTransport);
    // Terminal replies (DA, DSR...) of output parsed before a transfer started must not land in the transfer stream.
    connect(this, &TerminalSession::outputReady, transport, [this, transport](const QByteArray& bytes) {
        if (!m_inputBlocked) transport->write(bytes);
    });
    connect(this, &TerminalSession::resized, transport, [transport](int cols, int rows) {
        transport->resize(TerminalSize{static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)});
    });
}

qint64 TerminalSession::highWater() const noexcept {
    if (m_parseRate <= 0.0) {
        return kInitialHighWater;
    }
    return std::clamp(static_cast<qint64>(m_parseRate * kBacklogSeconds), kMinHighWater, kMaxHighWater);
}

// Backpressure: ask the transport to stop reading while a large backlog is unparsed.
void TerminalSession::updateFlowControl() {
    if (m_transport.isNull()) {
        return;
    }
    const qint64 highWater = this->highWater();
    const qint64 lowWater = highWater / 4;
    if (!m_outputPaused && m_pendingBytes >= highWater) {
        m_outputPaused = true;
        m_transport->setOutputPaused(true);
    } else if (m_outputPaused && m_pendingBytes <= lowWater && !m_flowHold) {
        m_outputPaused = false;
        m_transport->setOutputPaused(false);
    }
}

void TerminalSession::receiveFromTransport(const QByteArray& data) {
    if (m_filter) {
        const QByteArray shown = m_filter(data);
        m_receivedBytes += static_cast<quint64>(shown.size());
        if (!shown.isEmpty()) {
            emit received(shown);
            enqueue(shown);
        }
        return;
    }
    m_receivedBytes += static_cast<quint64>(data.size());
    emit received(data);
    enqueue(data);
}

void TerminalSession::setFlowHold(bool hold) {
    if (m_flowHold == hold) return;
    m_flowHold = hold;
    if (m_transport.isNull()) return;
    if (hold && !m_outputPaused) {
        m_outputPaused = true;
        m_transport->setOutputPaused(true);
    } else if (!hold) {
        updateFlowControl();
    }
}

void TerminalSession::enqueue(const QByteArray& data) {
    if (data.isEmpty()) {
        return;
    }
    if (m_recordFormat == RecordingOptions::Format::Raw) {
        m_recorder->append(data);
    }
    m_queue.push_back(data);
    m_pendingBytes += data.size();
    updateFlowControl();
    if (!m_scheduled) {
        m_scheduled = true;
        QMetaObject::invokeMethod(this, &TerminalSession::processQueue, Qt::QueuedConnection);
    }
}

void TerminalSession::parse(const char* data, qsizetype size) {
    m_terminal->feed(reinterpret_cast<const std::uint8_t*>(data), static_cast<std::size_t>(size));
}

void TerminalSession::feedNow(const QByteArray& data) {
    if (m_recordFormat == RecordingOptions::Format::Raw) {
        m_recorder->append(data);
    }
    parse(data.constData(), data.size());
    flushTranscript();
    emit updated();
}

void TerminalSession::processQueue() {
    using Clock = std::chrono::steady_clock;
    m_scheduled = false;
    const auto start = Clock::now();
    bool fed = false;
    while (!m_queue.empty()) {
        const QByteArray& front = m_queue.front();
        const qsizetype n = std::min(m_step, front.size() - m_frontOffset);
        const auto stepStart = Clock::now();
        parse(front.constData() + m_frontOffset, n);
        const auto stepEnd = Clock::now();
        fed = true;
        m_frontOffset += n;
        m_pendingBytes -= n;
        if (m_frontOffset >= front.size()) {
            m_queue.pop_front();
            m_frontOffset = 0;
        }
        adaptStep(n, std::chrono::duration<double>(stepEnd - stepStart).count());
        if (stepEnd - start >= m_budget) {
            break;
        }
    }
    flushTranscript();
    if (fed) {
        emit updated();
    }
    updateFlowControl();
    if (!m_queue.empty() && !m_scheduled) {
        m_scheduled = true;
        QMetaObject::invokeMethod(this, &TerminalSession::processQueue, Qt::QueuedConnection);
    }
}

// Measures the parse rate of the step just done and sizes the next one. Decreases take effect at once (the content
// got more expensive, e.g. from long lines to line feeds); increases are limited to doubling per step.
void TerminalSession::adaptStep(qsizetype bytes, double seconds) {
    if (seconds < 20e-6 || bytes < kMinStep) {
        if (seconds < 20e-6 && bytes >= m_step) {
            m_step = std::min(m_step * 2, kMaxStep);  // too fast to measure: grow
        }
        return;
    }
    const double rate = static_cast<double>(bytes) / seconds;
    m_parseRate = m_parseRate <= 0.0 ? rate : 0.8 * m_parseRate + 0.2 * rate;
    const auto target = static_cast<qsizetype>(rate * kStepSeconds);
    m_step = std::clamp(std::min(target, m_step * 2), kMinStep, kMaxStep);
}

void TerminalSession::sendBytes(const QByteArray& bytes) {
    if (m_inputBlocked) return;  // a file transfer owns the connection
    if (!bytes.isEmpty()) {
        emit outputReady(bytes);
    }
}

void TerminalSession::sendKey(const st::term::KeyEvent& event) {
    const std::string bytes = st::term::encodeKey(event, m_terminal->inputModes());
    sendBytes(QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size())));
}

void TerminalSession::sendText(const QString& text) {
    sendBytes(text.toUtf8());
}

void TerminalSession::paste(const QString& text) {
    const std::string bytes =
        st::term::encodePaste(text.toStdString(), m_terminal->mode(st::term::Mode::BracketedPaste));
    sendBytes(QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size())));
}

void TerminalSession::sendFocus(bool focused) {
    const std::string bytes = st::term::encodeFocus(focused, m_terminal->inputModes());
    sendBytes(QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size())));
}

void TerminalSession::sendMouse(const st::term::MouseEvent& event) {
    const std::string bytes = st::term::encodeMouse(event, m_terminal->inputModes());
    sendBytes(QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size())));
}

void TerminalSession::resize(int cols, int rows) {
    if (cols == m_terminal->cols() && rows == m_terminal->rows()) {
        return;
    }
    m_terminal->resize(cols, rows);
    clearSelection();
    ST_DEBUG("terminal", "resized to {}x{}", m_terminal->cols(), m_terminal->rows());
    emit resized(m_terminal->cols(), m_terminal->rows());
    emit updated();
}

bool TerminalSession::startRecording(const QString& path, quint64 maxFileBytes, int retainedFiles) {
    RecordingOptions o;
    o.maxFileBytes = maxFileBytes;
    o.retainedFiles = retainedFiles;
    return startRecording(path, o);
}

bool TerminalSession::startRecording(const QString& path, const RecordingOptions& options) {
    if (!m_recorder->start(path, options.maxFileBytes, options.retainedFiles)) {
        return false;
    }
    m_recordFormat = options.format;
    m_transcriptTimestamps = options.timestamps;
    m_transcriptMidLine = false;
    m_transcript.clear();
    if (m_recordFormat == RecordingOptions::Format::PlainText) {
        m_terminal->callbacks.lineScrolledOut = [this](std::span<const st::term::Cell> cells, bool wrapped) { transcribe(cells, wrapped); };
    } else {
        m_terminal->callbacks.lineScrolledOut = nullptr;
    }
    return true;
}

void TerminalSession::transcribe(std::span<const st::term::Cell> cells, bool wrapped) {
    if (!m_transcriptMidLine && m_transcriptTimestamps) {
        // Formatting a date per line is expensive at tens of MB/s; the stamp only changes once per millisecond.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now != m_stampMs) {
            m_stampMs = now;
            m_stamp = '[' + QDateTime::fromMSecsSinceEpoch(now).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")).toStdString() + "] ";
        }
        m_transcript += m_stamp;
    }
    const std::size_t before = m_transcript.size();
    for (const st::term::Cell& c : cells) {
        if (c.isContinuation()) continue;
        if (!c.hasCluster() && c.cp < 0x80) {
            m_transcript += c.cp == 0 ? ' ' : static_cast<char>(c.cp);  // ASCII fast path
        } else {
            st::term::appendCellText(m_transcript, c, m_terminal->clusters());
        }
    }
    if (!wrapped) {
        // Trailing blanks are padding, not text (a soft-wrapped row keeps them: the line continues).
        while (m_transcript.size() > before && m_transcript.back() == ' ') m_transcript.pop_back();
        m_transcript += '\n';
    }
    m_transcriptMidLine = wrapped;
}

void TerminalSession::flushTranscript() {
    if (m_transcript.empty()) return;
    m_recorder->append(QByteArray(m_transcript.data(), static_cast<qsizetype>(m_transcript.size())));
    m_transcript.clear();
}

void TerminalSession::pauseRecording() { m_recorder->pause(); }

void TerminalSession::resumeRecording() { m_recorder->resume(); }

void TerminalSession::stopRecording() {
    if (m_recordFormat == RecordingOptions::Format::PlainText) {
        // The lines still on the screen have not scrolled out yet: write them up to the last non-blank row.
        if (!m_terminal->alternateScreenActive()) {
            const auto& screen = m_terminal->screen();
            int last = -1;
            for (int r = 0; r < screen.rows(); ++r) {
                for (const st::term::Cell& c : screen.row(r).cells) {
                    if (!c.isEmptyText()) {
                        last = r;
                        break;
                    }
                }
            }
            for (int r = 0; r <= last; ++r) {
                const auto& row = screen.row(r);
                transcribe(std::span<const st::term::Cell>(row.cells.data(), row.cells.size()), row.wrapped && r < last);
            }
        }
        flushTranscript();
        m_terminal->callbacks.lineScrolledOut = nullptr;
    }
    m_recorder->stop();
    m_recordFormat = RecordingOptions::Format::Raw;
}

TerminalRecorder::State TerminalSession::recordingState() const noexcept { return m_recorder->state(); }

QString TerminalSession::selectedText() const {
    const std::string text = m_selection.text(*m_terminal);
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

void TerminalSession::clearSelection() {
    if (m_selection.active()) {
        m_selection.clear();
        emit selectionChanged();
    }
}

}  // namespace st::terminal

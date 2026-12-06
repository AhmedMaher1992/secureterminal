#include "terminal/TerminalSession.h"

#include <QMetaObject>

#include "common/Logger.h"

namespace st::terminal {

namespace {
constexpr qsizetype kSliceChunk = 64 * 1024;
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
    connect(transport, &TerminalTransport::dataReceived, this, &TerminalSession::enqueue);
    connect(this, &TerminalSession::outputReady, transport, &TerminalTransport::write);
    connect(this, &TerminalSession::resized, transport, [transport](int cols, int rows) {
        transport->resize(TerminalSize{static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)});
    });
}

// Backpressure: ask the transport to stop reading while a large backlog is unparsed.
void TerminalSession::updateFlowControl() {
    if (m_transport.isNull()) {
        return;
    }
    constexpr qint64 kHighWater = 4 * 1024 * 1024;
    constexpr qint64 kLowWater = 1024 * 1024;
    if (!m_outputPaused && m_pendingBytes >= kHighWater) {
        m_outputPaused = true;
        m_transport->setOutputPaused(true);
    } else if (m_outputPaused && m_pendingBytes <= kLowWater) {
        m_outputPaused = false;
        m_transport->setOutputPaused(false);
    }
}

void TerminalSession::enqueue(const QByteArray& data) {
    if (data.isEmpty()) {
        return;
    }
    m_recorder->append(data);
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
    m_recorder->append(data);
    parse(data.constData(), data.size());
    emit updated();
}

void TerminalSession::processQueue() {
    m_scheduled = false;
    const auto start = std::chrono::steady_clock::now();
    bool fed = false;
    while (!m_queue.empty()) {
        const QByteArray& front = m_queue.front();
        const qsizetype n = std::min(kSliceChunk, front.size() - m_frontOffset);
        parse(front.constData() + m_frontOffset, n);
        fed = true;
        m_frontOffset += n;
        m_pendingBytes -= n;
        if (m_frontOffset >= front.size()) {
            m_queue.pop_front();
            m_frontOffset = 0;
        }
        if (std::chrono::steady_clock::now() - start >= m_budget) {
            break;
        }
    }
    if (fed) {
        emit updated();
    }
    updateFlowControl();
    if (!m_queue.empty() && !m_scheduled) {
        m_scheduled = true;
        QMetaObject::invokeMethod(this, &TerminalSession::processQueue, Qt::QueuedConnection);
    }
}

void TerminalSession::sendBytes(const QByteArray& bytes) {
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
    return m_recorder->start(path, maxFileBytes, retainedFiles);
}

void TerminalSession::pauseRecording() { m_recorder->pause(); }

void TerminalSession::resumeRecording() { m_recorder->resume(); }

void TerminalSession::stopRecording() { m_recorder->stop(); }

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

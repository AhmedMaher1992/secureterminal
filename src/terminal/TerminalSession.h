#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <chrono>
#include <deque>
#include <functional>
#include <span>
#include <memory>

#include "terminal/TerminalTransport.h"
#include "terminal/TerminalRecorder.h"
#include "terminal/core/Input.h"
#include "terminal/core/Selection.h"
#include "terminal/core/Terminal.h"

namespace st::terminal {

// Qt-facing owner of one terminal: the engine, its selection, and the glue to
// a transport. It lives on the GUI thread.
//
// Output from the application is queued and parsed in time-boxed slices
// (default 8 ms) per event-loop turn, so a flood of output cannot starve
// input handling or painting. `updated()` is emitted at most once per slice,
// which also bounds the repaint rate under heavy output.
class TerminalSession : public QObject {
    Q_OBJECT
public:
    explicit TerminalSession(const st::term::TerminalConfig& config = {}, QObject* parent = nullptr);
    ~TerminalSession() override;

    [[nodiscard]] st::term::Terminal& terminal() noexcept { return *m_terminal; }
    [[nodiscard]] const st::term::Terminal& terminal() const noexcept { return *m_terminal; }
    [[nodiscard]] st::term::Selection& selection() noexcept { return m_selection; }
    [[nodiscard]] const st::term::Selection& selection() const noexcept { return m_selection; }

    // Connects a transport (not owned): its data feeds the terminal, user
    // input and resizes are forwarded to it.
    void attachTransport(TerminalTransport* transport);

    // --- Application output -> terminal ---
    void enqueue(const QByteArray& data);
    // Parses immediately, bypassing the queue (tests, harness, benchmarks).
    void feedNow(const QByteArray& data);
    [[nodiscard]] qint64 pendingBytes() const noexcept { return m_pendingBytes; }
    /// Bytes the connection delivered for the screen so far (not the application's own notes, not file transfers).
    [[nodiscard]] quint64 receivedBytes() const noexcept { return m_receivedBytes; }
    /// Flow control: the transport is paused when the parse backlog reaches highWater() and resumed at a quarter of
    /// it. The mark is the backlog this machine parses in about 250 ms (measured), between 64 KB and 4 MB.
    [[nodiscard]] qint64 highWater() const noexcept;
    /// Measured parse rate in bytes per second (smoothed); 0 until something was parsed.
    [[nodiscard]] double parseRate() const noexcept { return m_parseRate; }
    [[nodiscard]] qsizetype parseStep() const noexcept { return m_step; }
    void setSliceBudget(std::chrono::microseconds budget) noexcept { m_budget = budget; }

    // --- User input -> application ---
    void sendKey(const st::term::KeyEvent& event);
    void sendText(const QString& text);
    void paste(const QString& text);
    void sendFocus(bool focused);
    void sendMouse(const st::term::MouseEvent& event);
    void sendBytes(const QByteArray& bytes);

    void resize(int cols, int rows);

    /// File transfers (Phase 10). The filter sees every chunk the transport delivers and returns the part the terminal
    /// shows (empty while a transfer owns the stream). Application notes written with enqueue() bypass it.
    using ReceiveFilter = std::function<QByteArray(const QByteArray&)>;
    void setReceiveFilter(ReceiveFilter filter) { m_filter = std::move(filter); }
    /// While set, keyboard, paste, mouse and sendBytes() input is dropped (a transfer owns the connection).
    void setInputBlocked(bool blocked) noexcept { m_inputBlocked = blocked; }
    [[nodiscard]] bool inputBlocked() const noexcept { return m_inputBlocked; }
    /// Keeps the transport paused regardless of the parse backlog (a transfer's disk side is behind).
    void setFlowHold(bool hold);

    /// Terminal logging. Raw records the received bytes before parsing (escape sequences included). PlainText records
    /// the rendered text of each line when it scrolls off the top of the primary screen (soft-wrapped rows joined, no
    /// escape sequences), optionally prefixed with the local time, plus the visible screen when logging stops.
    /// Full-screen programs on the alternate screen are not transcribed. Both go through the same bounded recorder
    /// queue: a slow disk makes recording fail, it never slows the terminal down.
    struct RecordingOptions {
        enum class Format { Raw, PlainText };
        Format format = Format::Raw;
        bool timestamps = false;  // PlainText: "[yyyy-MM-dd hh:mm:ss.zzz] " at the start of each line
        quint64 maxFileBytes = 100ull * 1024 * 1024;
        int retainedFiles = 10;
    };
    [[nodiscard]] bool startRecording(const QString& path, const RecordingOptions& options);
    [[nodiscard]] bool startRecording(const QString& path, quint64 maxFileBytes = 100ull * 1024 * 1024,
                                      int retainedFiles = 10);
    [[nodiscard]] RecordingOptions::Format recordingFormat() const noexcept { return m_recordFormat; }
    void pauseRecording();
    void resumeRecording();
    void stopRecording();
    [[nodiscard]] TerminalRecorder::State recordingState() const noexcept;
    [[nodiscard]] TerminalRecorder* recorder() const noexcept { return m_recorder.get(); }

    // --- Selection helpers ---
    [[nodiscard]] QString selectedText() const;
    void clearSelection();
    void notifySelectionChanged() { emit selectionChanged(); }

signals:
    void updated();
    void titleChanged(const QString& title);
    void bell();
    /// Output of the remote side on its way to the screen: without file transfers, and without what the program itself writes.
    void received(const QByteArray& bytes);
    void outputReady(const QByteArray& bytes);
    void resized(int cols, int rows);
    void screenSwitched(bool alternate);
    void selectionChanged();
    void recordingStateChanged(st::terminal::TerminalRecorder::State state);
    void recordingError(const QString& message);

private slots:
    void processQueue();
    void receiveFromTransport(const QByteArray& data);

private:
    void parse(const char* data, qsizetype size);
    void updateFlowControl();
    void adaptStep(qsizetype bytes, double seconds);
    void transcribe(std::span<const st::term::Cell> cells, bool wrapped);
    void flushTranscript();

    std::unique_ptr<st::term::Terminal> m_terminal;
    std::unique_ptr<TerminalRecorder> m_recorder;
    QPointer<TerminalTransport> m_transport;
    bool m_outputPaused = false;
    ReceiveFilter m_filter;
    bool m_inputBlocked = false;
    bool m_flowHold = false;
    st::term::Selection m_selection;
    std::deque<QByteArray> m_queue;
    qint64 m_pendingBytes = 0;
    quint64 m_receivedBytes = 0;
    qsizetype m_frontOffset = 0;
    bool m_scheduled = false;
    std::chrono::microseconds m_budget{8000};
    qsizetype m_step = 4 * 1024;  // adaptive parse step, see adaptStep()
    double m_parseRate = 0.0;     // bytes per second, smoothed
    RecordingOptions::Format m_recordFormat = RecordingOptions::Format::Raw;
    bool m_transcriptTimestamps = false;
    bool m_transcriptMidLine = false;  // the last transcribed row was soft-wrapped: the next one continues it
    std::string m_transcript;          // formatted text waiting for the end of the parse slice
    qint64 m_stampMs = -1;             // the millisecond m_stamp was formatted for
    std::string m_stamp;
};

}  // namespace st::terminal

#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <chrono>
#include <deque>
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
    void setSliceBudget(std::chrono::microseconds budget) noexcept { m_budget = budget; }

    // --- User input -> application ---
    void sendKey(const st::term::KeyEvent& event);
    void sendText(const QString& text);
    void paste(const QString& text);
    void sendFocus(bool focused);
    void sendMouse(const st::term::MouseEvent& event);
    void sendBytes(const QByteArray& bytes);

    void resize(int cols, int rows);

    [[nodiscard]] bool startRecording(const QString& path, quint64 maxFileBytes = 100ull * 1024 * 1024,
                                      int retainedFiles = 10);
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
    void outputReady(const QByteArray& bytes);
    void resized(int cols, int rows);
    void screenSwitched(bool alternate);
    void selectionChanged();
    void recordingStateChanged(st::terminal::TerminalRecorder::State state);
    void recordingError(const QString& message);

private slots:
    void processQueue();

private:
    void parse(const char* data, qsizetype size);
    void updateFlowControl();

    std::unique_ptr<st::term::Terminal> m_terminal;
    std::unique_ptr<TerminalRecorder> m_recorder;
    QPointer<TerminalTransport> m_transport;
    bool m_outputPaused = false;
    st::term::Selection m_selection;
    std::deque<QByteArray> m_queue;
    qint64 m_pendingBytes = 0;
    qsizetype m_frontOffset = 0;
    bool m_scheduled = false;
    std::chrono::microseconds m_budget{8000};
};

}  // namespace st::terminal

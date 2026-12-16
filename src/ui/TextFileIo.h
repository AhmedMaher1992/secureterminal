#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

#include "platform/windows/BlockingIo.h"
#include "ui/SendQueue.h"

namespace st::ui {

/// What ends a line of a text file becomes when it is sent.
enum class FileLineEnd { Enter, CrLf, Lf, AsInFile };

/// A file for the send queue (docs/terminal/text-files.md): read on a thread of its own, at most four blocks of 64 KB ahead. Text: line
/// ends are converted and a byte-order mark is left out; binary: byte for byte.
class FileSource final : public QObject, public SendSource {
    Q_OBJECT
public:
    FileSource(const QString& path, bool binary, FileLineEnd lineEnd);
    ~FileSource() override;
    QByteArray take(qsizetype max) override;
    [[nodiscard]] bool atEnd() const override;
    [[nodiscard]] QString error() const override;
    [[nodiscard]] qint64 totalBytes() const override { return m_size; }

    /// The beginning of the file, and whether it looks like text (no NUL, few control characters). Reads: not on the GUI thread.
    struct Preview {
        QString error;
        qint64 size = 0;
        QString firstLines;
        bool text = true;
    };
    [[nodiscard]] static Preview preview(const QString& path);

    static constexpr qsizetype kBlock = 64 * 1024;
    static constexpr std::size_t kBlocks = 4;

private:
    void run();
    QString m_path;
    bool m_binary;
    FileLineEnd m_lineEnd;
    qint64 m_size = -1;
    mutable std::mutex m_mutex;
    std::condition_variable m_room;
    std::deque<QByteArray> m_blocks;
    qsizetype m_offset = 0;  // in the first block
    QString m_error;
    bool m_done = false;
    std::atomic<bool> m_stop{false};
    st::platform::win::IoThreadEnd m_ended;
    std::thread m_thread;
};

/// "Receive ASCII": what a session shows goes into a file until it is stopped (docs/terminal/text-files.md). Written on a thread of its
/// own. The target keeps its old content until the end; meanwhile the data is in `.<name>.stpart` next to it. Separate from
/// session logging: both can run at once.
class OutputCapture final : public QObject {
    Q_OBJECT
public:
    /// `plain`: without escape sequences, line ends as Windows writes them; otherwise the bytes as they came.
    OutputCapture(QString path, bool plain, QObject* parent = nullptr);
    ~OutputCapture() override;

    void feed(const QByteArray& bytes);
    /// No more data: the file is put in place, then finished() comes. Idempotent.
    void stop(const QString& why = {});
    [[nodiscard]] const QString& path() const noexcept { return m_path; }
    [[nodiscard]] qint64 bytes() const noexcept { return m_written.load(); }
    [[nodiscard]] bool active() const noexcept { return !m_stopping; }

    /// More than this waiting for the disk: the capture ends with an error instead of growing.
    static constexpr qint64 kMaxWaiting = 16 * 1024 * 1024;

signals:
    /// `problem` empty: the file is complete. `why`: what stop() was given.
    void finished(const QString& problem, const QString& why);

private:
    void run();
    QString m_path;
    bool m_plain;
    int m_escape = 0;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<QByteArray> m_queue;
    qint64 m_waiting = 0;
    bool m_end = false;
    bool m_stopping = false;
    QString m_why;
    std::atomic<qint64> m_written{0};
    std::thread m_thread;
};

}  // namespace st::ui

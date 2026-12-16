#include "ui/TextFileIo.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <filesystem>
#include <fstream>

#include "common/Logger.h"
#include "sftp/LocalFiles.h"
#include "ui/OutputMatcher.h"

namespace st::ui {

namespace {

std::filesystem::path native(const QString& path) { return std::filesystem::path(QDir::toNativeSeparators(path).toStdWString()); }

// Line ends of any kind to the chosen one. `pendingCr`: the block before ended with a CR whose LF may follow.
QByteArray convert(const QByteArray& in, FileLineEnd to, bool& pendingCr, bool last) {
    if (to == FileLineEnd::AsInFile) return in;
    const char* end = to == FileLineEnd::Enter ? "\r" : to == FileLineEnd::CrLf ? "\r\n" : "\n";
    QByteArray out;
    out.reserve(in.size() + in.size() / 16);
    for (const char c : in) {
        if (pendingCr) {
            pendingCr = false;
            out += end;
            if (c == '\n') continue;
        }
        if (c == '\r') pendingCr = true;
        else if (c == '\n') out += end;
        else out += c;
    }
    if (last && pendingCr) {
        pendingCr = false;
        out += end;
    }
    return out;
}

const QByteArray kBom("\xef\xbb\xbf");

}  // namespace

// ----------------------------------------------------------------------------------------------- reading

FileSource::FileSource(const QString& path, bool binary, FileLineEnd lineEnd) : m_path(path), m_binary(binary), m_lineEnd(lineEnd) {
    m_thread = std::thread([this] {
        run();
        m_ended.finished();
    });
}

FileSource::~FileSource() {
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_room.notify_all();
    m_ended.joinCancellingIo(m_thread);  // a dead network drive does not hold the window
}

void FileSource::run() {
    const auto ready = [this] {
        QMetaObject::invokeMethod(this, [this] {
            if (onReady) onReady();
        }, Qt::QueuedConnection);
    };
    QFile f(m_path);
    const auto end = [&](const QString& problem) {
        {
            std::lock_guard lock(m_mutex);
            m_error = problem;
            m_done = true;
        }
        ready();
    };
    if (!f.open(QIODevice::ReadOnly)) return end(tr("the file cannot be read: %1").arg(f.errorString()));
    {
        std::lock_guard lock(m_mutex);
        m_size = f.size();
    }
    bool pendingCr = false, first = true;
    for (;;) {
        {
            std::unique_lock lock(m_mutex);
            m_room.wait(lock, [this] { return m_stop || m_blocks.size() < kBlocks; });
            if (m_stop) return;
        }
        QByteArray block = f.read(kBlock);
        if (f.error() != QFileDevice::NoError) return end(tr("reading the file failed: %1").arg(f.errorString()));
        const bool last = block.isEmpty() || f.atEnd();
        if (!m_binary) {
            if (first && block.startsWith(kBom)) block.remove(0, kBom.size());
            block = convert(block, m_lineEnd, pendingCr, last);
        }
        first = false;
        {
            std::lock_guard lock(m_mutex);
            if (!block.isEmpty()) m_blocks.push_back(std::move(block));
            if (last) m_done = true;
        }
        ready();
        if (last) return;
    }
}

QByteArray FileSource::take(qsizetype max) {
    QByteArray out;
    {
        std::lock_guard lock(m_mutex);
        while (!m_blocks.empty() && out.size() < max) {
            const QByteArray& b = m_blocks.front();
            const qsizetype n = std::min(max - out.size(), b.size() - m_offset);
            out.append(b.constData() + m_offset, n);
            m_offset += n;
            if (m_offset >= b.size()) {
                m_blocks.pop_front();
                m_offset = 0;
            }
        }
    }
    m_room.notify_all();
    return out;
}

bool FileSource::atEnd() const {
    std::lock_guard lock(m_mutex);
    return m_done && m_blocks.empty();
}

QString FileSource::error() const {
    std::lock_guard lock(m_mutex);
    return m_error;
}

FileSource::Preview FileSource::preview(const QString& path) {
    Preview p;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        p.error = f.errorString();
        return p;
    }
    p.size = f.size();
    QByteArray head = f.read(4096);
    if (head.startsWith(kBom)) head.remove(0, kBom.size());
    const auto strange = std::count_if(head.begin(), head.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 && c != '\r' && c != '\n' && c != '\t' && c != '\x1b' && c != '\f'; });
    p.text = !head.contains('\0') && strange * 20 <= head.size();
    if (p.text) {
        QString text = QString::fromUtf8(head);
        text.replace(QLatin1String("\r\n"), QLatin1String("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
        const QStringList lines = text.split(QLatin1Char('\n'));
        p.firstLines = lines.mid(0, 20).join(QLatin1Char('\n'));
        if (lines.size() > 20 || p.size > head.size() + kBom.size()) p.firstLines += QStringLiteral("\n…");
    } else {
        p.firstLines = QString::fromLatin1(head.left(256).toHex(' '));
    }
    return p;
}

// ---------------------------------------------------------------------------------------------- receiving

OutputCapture::OutputCapture(QString path, bool plain, QObject* parent) : QObject(parent), m_path(std::move(path)), m_plain(plain) {
    m_thread = std::thread([this] { run(); });
}

OutputCapture::~OutputCapture() {
    stop();
    if (m_thread.joinable()) m_thread.join();
}

void OutputCapture::feed(const QByteArray& bytes) {
    if (m_stopping || bytes.isEmpty()) return;
    QByteArray data = bytes;
    if (m_plain) {
        data = OutputMatcher::plainBytes(bytes, m_escape);  // without escape sequences and carriage returns
        data.replace('\n', "\r\n");
    }
    bool full = false;
    {
        std::lock_guard lock(m_mutex);
        m_waiting += data.size();
        m_queue.push_back(std::move(data));
        full = m_waiting > kMaxWaiting;
    }
    m_wake.notify_all();
    if (full) stop(tr("the disk is too slow for this output"));
}

void OutputCapture::stop(const QString& why) {
    if (m_stopping) return;
    m_stopping = true;
    {
        std::lock_guard lock(m_mutex);
        m_end = true;
        m_why = why;
    }
    m_wake.notify_all();
}

void OutputCapture::run() {
    const auto target = native(m_path);
    const auto partial = native(QFileInfo(m_path).dir().filePath(QStringLiteral(".") + QFileInfo(m_path).fileName() + QStringLiteral(".stpart")));
    const auto files = st::sftp::systemLocalFiles();
    const auto end = [this](const QString& problem) {
        QString why;
        {
            std::lock_guard lock(m_mutex);
            why = m_why;
            m_queue.clear();
            m_waiting = 0;
        }
        QMetaObject::invokeMethod(this, [this, problem, why] {
            m_stopping = true;
            emit finished(problem, why);
        }, Qt::QueuedConnection);
    };
    std::error_code ec;
    std::filesystem::remove(partial, ec);
    // As for downloads: what will replace a file can be opened by this user only, from its first moment on; a new file
    // has the rights of its folder.
    if (std::filesystem::exists(target, ec)) {
        if (const auto e = files->createPrivate(partial)) ST_WARN("ui", "the file that receives output could not be made private ({})", *e);
    }
    std::ofstream out(partial, std::ios::binary | std::ios::app);
    if (!out) return end(tr("the file cannot be created (is the folder writable?)"));
    for (;;) {
        std::deque<QByteArray> batch;
        bool last = false;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this] { return m_end || !m_queue.empty(); });
            batch.swap(m_queue);
            m_waiting = 0;
            last = m_end;
        }
        for (const QByteArray& b : batch) {
            out.write(b.constData(), b.size());
            m_written += b.size();
        }
        out.flush();
        if (!out) return end(tr("writing failed (is the disk full?); what arrived is in %1").arg(QString::fromStdWString(partial.wstring())));
        if (last) break;
    }
    out.close();
    const auto placed = files->replaceKeepingAccess(target, partial);
    end(placed.error ? tr("the file could not be put in place; the data is in %1").arg(QString::fromStdWString(partial.wstring())) : QString());
}

}  // namespace st::ui

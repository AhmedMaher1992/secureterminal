#include "ui/Preferences.h"
#include "ui/TerminalTransfer.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <utility>

#include "common/Logger.h"
#include "terminal/TerminalSession.h"
#include "ui/Question.h"
#include "terminal/TerminalTransport.h"

namespace st::ui {

using st::xfer::Disposition;
using st::xfer::Kind;
using st::xfer::TransferWorker;

namespace {
constexpr const char* kLog = "xfer";
constexpr qsizetype kHoldLimit = 256 * 1024;          // bytes kept while an offer waits for the user
constexpr std::size_t kSendWindow = 1024 * 1024;      // output the transport may hold unsent
constexpr std::size_t kSendLowWater = 256 * 1024;     // grant more once below this
constexpr std::size_t kBacklogHigh = 8 * 1024 * 1024; // received bytes the worker has not processed: pause the transport
constexpr std::size_t kBacklogLow = 2 * 1024 * 1024;
st::sftp::TransferId g_nextId = 1ull << 40;  // apart from SFTP ids (a separate model anyway)

std::filesystem::path toPath(const QString& s) { return std::filesystem::path(s.toStdWString()); }

QString formatBytes(std::uint64_t n) { return QLocale().formattedDataSize(static_cast<qint64>(n), 1, QLocale::DataSizeTraditionalFormat); }
QString files(int n) { return n == 1 ? QObject::tr("1 file") : QObject::tr("%1 files").arg(n); }
QString formatRate(double bytesPerSecond) { return formatBytes(static_cast<std::uint64_t>(bytesPerSecond)) + QStringLiteral("/s"); }
}  // namespace

TerminalTransferDialogs TerminalTransferDialogs::defaults(QWidget* parent) {
    return defaults(DialogParent([parent] { return parent; }));
}

TerminalTransferDialogs TerminalTransferDialogs::defaults(DialogParent parent) {
    TerminalTransferDialogs d;
    d.confirmDetected = [parent](bool remoteSends) {
        QMessageBox box(QMessageBox::Question, QObject::tr("ZMODEM transfer"),
                        remoteSends ? QObject::tr("The remote side started a ZMODEM transfer: it wants to send files to this computer.\n\n"
                                                  "Receive them? You choose the folder next, and every file is confirmed.")
                                    : QObject::tr("The remote side is waiting for files (ZMODEM receive).\n\n"
                                                  "Send files from this computer? You pick the files next; nothing else is read."),
                        QMessageBox::NoButton, parent());
        QPushButton* yes = box.addButton(remoteSends ? QObject::tr("Receive files...") : QObject::tr("Choose files..."), QMessageBox::AcceptRole);
        QPushButton* no = box.addButton(QObject::tr("Decline"), QMessageBox::RejectRole);
        box.setDefaultButton(no);
        box.setEscapeButton(no);
        return askUnlessLocked(box, parent) && box.clickedButton() == yes;
    };
    d.pickFolder = [parent] {
        QFileDialog dialog(parent(), QObject::tr("Receive files into"), Preferences::instance().downloadFolder());
        dialog.setFileMode(QFileDialog::Directory);
        dialog.setOption(QFileDialog::ShowDirsOnly);
        return askUnlessLocked(dialog, parent) && dialog.result() == QDialog::Accepted ? dialog.selectedFiles().value(0) : QString();
    };
    d.pickFiles = [parent](bool single) {
        QFileDialog dialog(parent(), single ? QObject::tr("Send a file (XMODEM)") : QObject::tr("Send files"));
        dialog.setFileMode(single ? QFileDialog::ExistingFile : QFileDialog::ExistingFiles);
        return askUnlessLocked(dialog, parent) && dialog.result() == QDialog::Accepted ? dialog.selectedFiles() : QStringList();
    };
    d.pickSaveFile = [parent] {
        return QFileDialog::getSaveFileName(parent(), QObject::tr("Receive into file (XMODEM)"), Preferences::instance().downloadFolder());
    };
    d.confirmFile = [parent](const QString& name, qint64 size, bool exists, const QString& folder) {
        const QString what = size >= 0 ? QObject::tr("\"%1\" (%2)").arg(name, formatBytes(static_cast<std::uint64_t>(size)))
                                       : QObject::tr("\"%1\"").arg(name);
        QMessageBox box(exists ? QMessageBox::Warning : QMessageBox::Question, QObject::tr("Receive file"),
                        exists ? QObject::tr("The remote side sends %1.\n\nA file with this name already exists in\n%2").arg(what, QDir::toNativeSeparators(folder))
                               : QObject::tr("The remote side sends %1.\n\nSave it in\n%2 ?").arg(what, QDir::toNativeSeparators(folder)),
                        QMessageBox::NoButton, parent());
        TerminalTransferDialogs::FileAnswer answer;
        QPushButton* receive = nullptr;
        QPushButton* all = nullptr;
        QPushButton* overwrite = nullptr;
        QPushButton* both = nullptr;
        if (exists) {
            overwrite = box.addButton(QObject::tr("Overwrite"), QMessageBox::DestructiveRole);
            both = box.addButton(QObject::tr("Keep both"), QMessageBox::ActionRole);
        } else {
            receive = box.addButton(QObject::tr("Receive"), QMessageBox::AcceptRole);
            all = box.addButton(QObject::tr("Receive all new files"), QMessageBox::AcceptRole);
        }
        QPushButton* skip = box.addButton(QObject::tr("Skip"), QMessageBox::ActionRole);
        QPushButton* cancel = box.addButton(QObject::tr("Cancel transfer"), QMessageBox::RejectRole);
        box.setDefaultButton(exists ? skip : receive);
        box.setEscapeButton(cancel);
        if (!askUnlessLocked(box, parent)) return answer;
        QAbstractButton* c = box.clickedButton();
        if (c == receive) answer.disposition = Disposition::Write;
        else if (c == all) answer = {Disposition::Write, true};
        else if (c == overwrite) answer.disposition = Disposition::Overwrite;
        else if (c == both) answer.disposition = Disposition::KeepBoth;
        else if (c == skip) answer.disposition = Disposition::Skip;
        else answer.disposition = Disposition::Cancel;
        return answer;
    };
    return d;
}

QString TerminalTransfer::kindName(Kind kind) {
    switch (kind) {
        case Kind::Xmodem: return QStringLiteral("XMODEM");
        case Kind::Ymodem: return QStringLiteral("YMODEM");
        case Kind::Zmodem: return QStringLiteral("ZMODEM");
    }
    return {};
}

TerminalTransfer::TerminalTransfer(st::terminal::TerminalSession* session, QObject* parent) : QObject(parent), m_session(session) {
    m_pump.setInterval(10);
    connect(&m_pump, &QTimer::timeout, this, &TerminalTransfer::pump);
    m_drainQuiet.setSingleShot(true);
    m_drainQuiet.setInterval(300);
    m_drainLimit.setSingleShot(true);
    m_drainLimit.setInterval(5000);
    const auto endDrain = [this] {
        if (m_phase != Phase::Draining) return;
        m_drainQuiet.stop();
        m_drainLimit.stop();
        setPhase(Phase::Idle);
    };
    connect(&m_drainQuiet, &QTimer::timeout, this, endDrain);
    connect(&m_drainLimit, &QTimer::timeout, this, endDrain);
    m_session->setReceiveFilter([this](const QByteArray& data) { return filter(data); });
    connect(&LockWatch::instance(), &LockWatch::changed, this, &TerminalTransfer::lockChanged);
}

TerminalTransfer::~TerminalTransfer() {
    if (m_session != nullptr) {
        m_session->setReceiveFilter({});
        m_session->setInputBlocked(false);
        m_session->setFlowHold(false);
    }
    m_worker.reset();  // bounded: the worker's waits end within 100 ms
}

void TerminalTransfer::setTransport(st::terminal::TerminalTransport* transport, bool escapeControl) {
    if (m_transport == transport) return;
    if (m_stateConnection) disconnect(m_stateConnection);
    if (m_phase == Phase::Running && m_worker) m_worker->cancel();  // the connection it ran over is gone
    if (m_phase == Phase::Offered || m_phase == Phase::Draining) {
        m_held.clear();
        setPhase(Phase::Idle);
    }
    if (m_transport) m_transport->setBinaryMode(false);
    m_transport = transport;
    m_escapeControl = escapeControl;
    m_detector.reset();
    if (transport != nullptr) {
        m_stateConnection = connect(transport, &st::terminal::TerminalTransport::stateChanged, this, [this](st::terminal::TransportState s) {
            if (s == st::terminal::TransportState::Open) return;
            if (m_phase == Phase::Running && m_worker) m_worker->cancel();
            if (m_phase == Phase::Offered) {
                m_held.clear();
                setPhase(Phase::Idle);
            }
        });
    }
}

bool TerminalTransfer::available() const {
    return m_phase == Phase::Idle && m_transport && m_transport->state() == st::terminal::TransportState::Open;
}

void TerminalTransfer::setPhase(Phase phase) {
    if (m_phase == phase) return;
    if (phase != Phase::Offered) m_offerWaits = false;
    const bool wasActive = active();
    m_phase = phase;
    m_session->setInputBlocked(phase != Phase::Idle);
    if (m_transport) m_transport->setBinaryMode(phase != Phase::Idle);  // received bytes exactly as sent
    if (wasActive != active()) emit activeChanged(active());
}

void TerminalTransfer::note(const QString& text, int sgrColor) {
    m_session->enqueue(QStringLiteral("\r\n\x1b[%1m%2\x1b[0m\r\n").arg(sgrColor).arg(text).toUtf8());
}

void TerminalTransfer::keepRecentTail(const QByteArray& data) {
    constexpr qsizetype kTail = 16;
    if (data.size() >= kTail) {
        m_recentTail = QByteArray(data.constData() + data.size() - kTail, kTail);  // a fresh 16-byte buffer
        return;
    }
    const qsizetype keep = std::min(m_recentTail.size(), kTail - data.size());
    QByteArray tail(m_recentTail.constData() + m_recentTail.size() - keep, keep);
    tail.append(data);
    m_recentTail = std::move(tail);
}

QByteArray TerminalTransfer::filter(const QByteArray& data) {
    switch (m_phase) {
        case Phase::Running:
            if (m_worker) m_worker->feed(data);
            emit traffic(false, data);
            return {};
        case Phase::Offered:
            if (m_held.size() < kHoldLimit) m_held.append(data.left(kHoldLimit - m_held.size()));
            return {};
        case Phase::Draining:
            m_drainQuiet.start();  // restart: wait for a quiet line
            return {};
        case Phase::Idle:
            break;
    }
    // The last 16 bytes of output in a buffer of their own. (Phase 12: `(m_recentTail + data).right(16)` kept the whole
    // temporary's allocation - right() on an rvalue only moves the start in Qt 6 - so every chunk of output made this
    // member's buffer larger: about 10 KB a minute per busy pane in the soak test.)
    keepRecentTail(data);
    m_recentTime.start();
    if (!m_autoDetect || !m_transport) return data;
    const auto r = m_detector.feed(std::string_view(data.constData(), static_cast<std::size_t>(data.size())));
    if (r.kind == st::xfer::Detected::None) return data;
    // Bytes from the header on belong to the transfer, not to the screen. Nothing starts until the user agreed.
    m_offerRemoteSends = r.kind == st::xfer::Detected::RemoteSends;
    m_held = data.mid(static_cast<qsizetype>(r.offset));
    setPhase(Phase::Offered);
    ST_INFO(kLog, "ZMODEM detected ({}), asking the user", m_offerRemoteSends ? "remote sends" : "remote receives");
    QTimer::singleShot(0, this, &TerminalTransfer::askDetected);  // never a modal dialog inside the receive path
    return data.left(static_cast<qsizetype>(r.offset));
}

bool TerminalTransfer::ask(const std::function<void()>& question) {
    if (m_place.locked()) return false;
    const quint64 before = LockWatch::instance().held();
    const QPointer<TerminalTransfer> self(this);
    question();
    return self && LockWatch::instance().held() == before && !m_place.locked();
}

void TerminalTransfer::lockChanged() {
    if (m_place.locked() || (!m_offerWaits && !m_fileWaits)) return;
    QTimer::singleShot(0, this, [this] {
        if (m_place.locked()) return;
        if (std::exchange(m_offerWaits, false)) askDetected();
        if (const auto file = std::exchange(m_fileWaits, std::nullopt)) answerOffer(file->name, file->size, file->exists);
    });
}

void TerminalTransfer::askDetected() {
    if (m_phase != Phase::Offered) return;
    const bool sends = m_offerRemoteSends;
    const QPointer<TerminalTransfer> self(this);  // the pane can go while a question is open
    // Copies: the members go with the object. Held by a lock at any of the two questions: the offer stays and is asked again.
    const TerminalTransferDialogs dialogs = m_dialogs;
    bool go = false;
    const auto later = [&] {
        if (!self) return;
        m_offerWaits = m_phase == Phase::Offered;
        if (m_offerWaits) ST_INFO(kLog, "the offer waits until the session is unlocked");
    };
    if (!ask([&] { go = dialogs.confirmDetected && dialogs.confirmDetected(sends); })) {
        later();
        return;
    }
    if (m_phase != Phase::Offered) return;  // the connection ended while the question was open
    if (go && sends && dialogs.pickFolder) {
        QString folder;
        if (!ask([&] { folder = dialogs.pickFolder(); })) {
            later();
            return;
        }
        if (m_phase == Phase::Offered && !folder.isEmpty() && startReceive(Kind::Zmodem, folder)) return;
    } else if (go && !sends && dialogs.pickFiles) {
        QStringList files;
        if (!ask([&] { files = dialogs.pickFiles(false); })) {
            later();
            return;
        }
        if (m_phase == Phase::Offered && !files.isEmpty() && startSend(Kind::Zmodem, files)) return;
    }
    if (m_phase == Phase::Offered) declineOffer();
}

void TerminalTransfer::declineOffer() {
    // Tell the remote program to stop (10 x CAN, then backspaces that remove them from a shell's input line).
    if (m_transport) m_transport->writeBinary(QByteArray(st::xfer::Engine::kCancelSend, '\x18') + QByteArray(st::xfer::Engine::kCancelSend, '\b'));
    m_held.clear();
    m_detector.reset();
    setPhase(Phase::Idle);
    note(tr("[ZMODEM transfer declined]"), 33);
}

void TerminalTransfer::receive(Kind kind) {
    if (!available()) return;
    QString destination;
    if (kind == Kind::Xmodem) {
        destination = m_dialogs.pickSaveFile ? m_dialogs.pickSaveFile() : QString();
    } else {
        destination = m_dialogs.pickFolder ? m_dialogs.pickFolder() : QString();
    }
    if (!destination.isEmpty()) startReceive(kind, destination);
}

void TerminalTransfer::send(Kind kind) {
    if (!available()) return;
    const QStringList files = m_dialogs.pickFiles ? m_dialogs.pickFiles(kind == Kind::Xmodem) : QStringList();
    if (!files.isEmpty()) startSend(kind, files);
}

bool TerminalTransfer::startReceive(Kind kind, const QString& destination) {
    TransferWorker::Request r;
    r.kind = kind;
    r.direction = TransferWorker::Direction::Receive;
    if (kind == Kind::Xmodem) {
        const QFileInfo target(destination);
        r.folder = toPath(target.absolutePath());
        r.xmodemTarget = toPath(target.absoluteFilePath());
        m_destination = QDir::toNativeSeparators(target.absoluteFilePath());
    } else {
        r.folder = toPath(destination);
        m_destination = QDir::toNativeSeparators(destination);
    }
    m_acceptAll = false;
    return start(std::move(r), tr("%1: receiving into %2").arg(kindName(kind), m_destination));
}

bool TerminalTransfer::startSend(Kind kind, const QStringList& files) {
    if (files.isEmpty() || (kind == Kind::Xmodem && files.size() != 1)) return false;
    TransferWorker::Request r;
    r.kind = kind;
    r.direction = TransferWorker::Direction::Send;
    r.xmodem.block1k = true;  // XMODEM-1K when the receiver asks for CRC; 128-byte blocks when it asks with NAK
    for (const QString& f : files) r.files.push_back(toPath(f));
    m_destination.clear();
    return start(std::move(r), tr("%1: sending %2").arg(kindName(kind), st::ui::files(static_cast<int>(files.size()))));
}

bool TerminalTransfer::start(TransferWorker::Request request, const QString& description) {
    const bool fromOffer = m_phase == Phase::Offered;
    if (!m_transport || m_transport->state() != st::terminal::TransportState::Open || m_phase == Phase::Running || m_worker) return false;
    request.timing = m_timing;
    request.escapeControl = m_escapeControl;
    const bool receiving = request.direction == TransferWorker::Direction::Receive;
    const Kind kind = request.kind;
    m_worker = std::make_unique<TransferWorker>(std::move(request));
    connect(m_worker.get(), &TransferWorker::output, this, [this](const QByteArray& bytes) {
        if (m_cancelling) return;  // cancelled here: the cancel sequence was already sent, nothing else follows
        if (m_transport) m_transport->writeBinary(bytes);
        emit traffic(true, bytes);
    });
    connect(m_worker.get(), &TransferWorker::offerPending, this, [this](const QString& name, qint64 size, bool exists) {
        // Queued: a modal question never runs inside the signal delivery that the worker is waiting on.
        QTimer::singleShot(0, this, [this, name, size, exists] { answerOffer(name, size, exists); });
    });
    connect(m_worker.get(), &TransferWorker::progressChanged, this, &TerminalTransfer::updateProgress);
    connect(m_worker.get(), &TransferWorker::ended, this, &TerminalTransfer::onEnded);

    m_cancelling = false;
    m_progress = {};
    m_progress.id = g_nextId++;
    m_progress.state = st::sftp::TransferState::Running;
    m_progress.direction = receiving ? st::sftp::TransferDirection::Download : st::sftp::TransferDirection::Upload;
    m_progress.name = (kindName(kind) + (receiving ? tr(" receive") : tr(" send"))).toStdString();
    setPhase(Phase::Running);
    note(QStringLiteral("[%1]").arg(description), 36);
    ST_INFO(kLog, "{} {} started", kindName(kind).toStdString(), receiving ? "receive" : "send");
    m_worker->start();
    if (fromOffer && !m_held.isEmpty()) {
        m_worker->feed(m_held);  // the header that started it all
        emit traffic(false, m_held);
    }
    m_held.clear();
    if (!fromOffer && !receiving && kind != Kind::Zmodem && !m_recentTail.isEmpty() && m_recentTime.isValid() &&
        m_recentTime.elapsed() < 60000) {
        // The remote receiver may have asked already (once) before the user chose this send: use that request.
        const char last = m_recentTail.back();
        if (last == 'C' || last == '\x15') {
            m_worker->feed(QByteArray(1, last));
            emit traffic(false, QByteArray(1, last));
        }
    }
    m_recentTail.clear();
    pump();
    m_pump.start();
    emit progressChanged(m_progress);
    return true;
}

void TerminalTransfer::answerOffer(const QString& name, qint64 size, bool exists) {
    if (!m_worker || m_worker->finished()) return;
    if (m_acceptAll && !exists) {
        m_worker->answer(Disposition::Write);
        return;
    }
    TerminalTransferDialogs::FileAnswer a;  // without a question to ask, nothing is received
    const QPointer<TerminalTransfer> self(this);
    const QPointer<TransferWorker> worker(m_worker.get());
    const auto confirm = m_dialogs.confirmFile;
    if (confirm && !ask([&] { a = confirm(name, size, exists, m_destination); })) {
        if (!self || !m_worker || worker != m_worker.get() || m_worker->finished()) return;
        ST_INFO(kLog, "a received file waits until the session is unlocked");
        m_fileWaits = WaitingFile{name, size, exists};  // the engine keeps waiting; the remote side decides how long
        return;
    }
    if (!self || worker != m_worker.get()) return;  // the transfer this was about has ended
    if (a.forAll) m_acceptAll = true;
    if (m_worker) m_worker->answer(a.disposition);
}

void TerminalTransfer::pump() {
    if (!m_worker) return;
    // Output: keep at most kSendWindow unsent in the transport; a slow connection throttles the sender.
    const std::size_t pending = m_transport ? m_transport->pendingWrite() : kSendWindow;
    if (pending < kSendLowWater) m_worker->grant(kSendWindow - pending);
    // Input: when the disk side is behind, stop reading from the connection until it caught up.
    const std::size_t backlog = m_worker->backlog();
    if (!m_flowHold && backlog > kBacklogHigh) {
        m_flowHold = true;
        m_session->setFlowHold(true);
    } else if (m_flowHold && backlog < kBacklogLow) {
        m_flowHold = false;
        m_session->setFlowHold(false);
    }
}

void TerminalTransfer::updateProgress() {
    if (!m_worker) return;
    const TransferWorker::Status s = m_worker->status();
    if (!s.progress.file.empty()) m_progress.currentFile = s.progress.file;
    m_progress.bytesDone = s.progress.done;
    m_progress.bytesTotal = s.progress.total.value_or(0);
    m_progress.filesDone = static_cast<std::uint32_t>(std::max(0, s.progress.filesDone));
    m_progress.filesSkipped = static_cast<std::uint32_t>(std::max(0, s.progress.filesSkipped));
    m_progress.bytesPerSecond = s.bytesPerSecond;
    m_progress.elapsed = std::chrono::milliseconds(s.elapsedMs);
    m_progress.resumedFrom = s.progress.resumedFrom;
    emit progressChanged(m_progress);
}

void TerminalTransfer::onEnded(bool ok, const QString& message) {
    m_pump.stop();
    if (m_flowHold) {
        m_flowHold = false;
        m_session->setFlowHold(false);
    }
    updateProgress();
    const TransferWorker::Status s = m_worker ? m_worker->status() : TransferWorker::Status{};
    const bool cancelled = s.state == st::xfer::Engine::State::Cancelled;
    const bool remoteCancelled = cancelled && !m_cancelling;
    if (!ok && !m_cancelling) {
        // Failed, refused or hostile input: unsent data is dropped and the remote program told to stop (again, if the
        // engine's own cancel sequence was among what was dropped). Not needed when the remote side cancelled.
        if (remoteCancelled) {
            if (m_transport) m_transport->discardPendingWrite();
        } else {
            stopRemote();
        }
    }
    // Every byte arrived, but a file could not be put in place: not a success, and the user has to know where the data is.
    const bool placed = s.notMoved.isEmpty();
    m_progress.state = ok && placed ? st::sftp::TransferState::Completed : !ok && cancelled ? st::sftp::TransferState::Cancelled : st::sftp::TransferState::Failed;
    if (!ok) {
        m_progress.error.kind = cancelled ? st::sftp::SftpErrorKind::Cancelled : st::sftp::SftpErrorKind::Protocol;
        m_progress.error.message = message.toStdString();
    }
    QString kept;
    if (!placed) {
        QStringList files;
        for (const QString& path : s.notMoved) files << QDir::toNativeSeparators(path);
        kept = tr("could not be put in place because another program uses it or a file of that name appeared; the data is in %1").arg(files.join(QStringLiteral(", ")));
        if (ok) {
            m_progress.error.kind = st::sftp::SftpErrorKind::LocalIo;
            m_progress.error.message = kept.toStdString();
        }
    }
    const bool receiving = m_progress.direction == st::sftp::TransferDirection::Download;
    QString summary;
    // Batch totals: every completed file, plus the unfinished one when it did not complete. The rate counts only the
    // bytes that travelled (a resumed file's kept part did not).
    const std::uint64_t bytes = s.progress.bytesCompleted + (ok ? 0 : s.progress.done);
    const std::uint64_t resumed = s.progress.resumedCompleted + (ok ? 0 : s.progress.resumedFrom);
    const double seconds = static_cast<double>(s.elapsedMs) / 1000.0;
    const QString rate = seconds > 0 && bytes > resumed ? formatRate(static_cast<double>(bytes - resumed) / seconds) : QString();
    if (ok) {
        summary = receiving ? tr("%1 received into %2").arg(files(s.progress.filesDone), m_destination)
                            : tr("%1 sent").arg(files(s.progress.filesDone));
        summary += tr(" (%1 in %2 s%3)")
                       .arg(formatBytes(bytes))
                       .arg(QString::number(static_cast<double>(s.elapsedMs) / 1000.0, 'f', 1))
                       .arg(rate.isEmpty() ? QString() : QStringLiteral(", ") + rate);
        if (s.progress.filesSkipped > 0) summary += tr(", %1 skipped").arg(s.progress.filesSkipped);
    } else {
        summary = cancelled ? tr("Transfer cancelled: %1").arg(message) : tr("Transfer failed: %1").arg(message);
        if (receiving && s.progress.done > 0) summary += tr(" (the partial file is kept for a later resume)");
        if (bytes > 0) summary += tr(" after %1").arg(formatBytes(bytes));
    }
    if (!placed) summary += (s.notMoved.size() == 1 ? tr("; the file ") : tr("; %n file(s) ", nullptr, static_cast<int>(s.notMoved.size()))) + kept;
    note(QStringLiteral("[%1]").arg(summary), ok && placed ? 32 : 31);
    if (ok && m_worker) {
        // The remote side's output after the protocol ended (its shell prompt) is shown, after the summary.
        const QByteArray rest = m_worker->takeTrailing();
        if (!rest.isEmpty()) m_session->enqueue(rest);
    }
    m_fileWaits.reset();
    if (m_worker) {
        m_worker->waitForStopped(1000);
        TransferWorker* w = m_worker.release();
        w->setParent(this);  // deleted with this object if the event loop never runs again
        w->deleteLater();
    }
    m_detector.reset();
    if (ok) {
        setPhase(Phase::Idle);
    } else {
        // The remote program may still have data in flight (megabytes when it streamed): drop it instead of printing
        // it, until the line is quiet for a moment (bounded).
        setPhase(Phase::Draining);
        m_drainQuiet.start();
        m_drainLimit.start();
    }
    emit progressChanged(m_progress);
    emit finished(ok && placed, summary);
}

void TerminalTransfer::stopRemote() {
    if (!m_transport) return;
    // What the transfer queued but the connection has not sent yet is dropped (it would land in the remote shell), then
    // the remote program is told to stop.
    const std::size_t dropped = m_transport->discardPendingWrite();
    if (dropped > 0) ST_INFO(kLog, "dropped {} unsent transfer bytes", dropped);
    const QByteArray stop = QByteArray(st::xfer::Engine::kCancelSend, '\x18') + QByteArray(st::xfer::Engine::kCancelSend, '\b');
    m_transport->writeBinary(stop);
    emit traffic(true, stop);
}

void TerminalTransfer::cancel() {
    if (m_phase == Phase::Running && m_worker) {
        m_cancelling = true;
        stopRemote();
        m_worker->cancel();
    } else if (m_phase == Phase::Offered) {
        declineOffer();
    }
}

}  // namespace st::ui

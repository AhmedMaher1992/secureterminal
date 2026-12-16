#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QElapsedTimer>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

#include "sftp/SftpTypes.h"
#include "ui/DialogParent.h"
#include "xfer/TransferWorker.h"
#include "xfer/Zmodem.h"

class QWidget;

namespace st::terminal {
class TerminalSession;
class TerminalTransport;
}  // namespace st::terminal

namespace st::ui {

/// The questions a terminal file transfer asks the user. The defaults are modal dialogs; tests replace them.
struct TerminalTransferDialogs {
    /// The remote side started ZMODEM on its own: `remoteSends` (sz: it wants to send files here) or not (rz: it waits
    /// for files from here). True = go on (the next question asks for the folder or the files).
    std::function<bool(bool remoteSends)> confirmDetected;
    /// Destination folder for received files; empty = cancel.
    std::function<QString()> pickFolder;
    /// The files to send; empty = cancel. `single`: XMODEM sends exactly one file.
    std::function<QStringList(bool single)> pickFiles;
    /// XMODEM carries no file name: the file to write; empty = cancel.
    std::function<QString()> pickSaveFile;
    /// Receive `name` (`size` bytes, -1 = unknown) into `folder`? `exists`: a file of that name is already there.
    struct FileAnswer {
        st::xfer::Disposition disposition = st::xfer::Disposition::Skip;
        bool forAll = false;  // apply to the following files of this transfer that do not exist yet
    };
    std::function<FileAnswer(const QString& name, qint64 size, bool exists, const QString& folder)> confirmFile;

    [[nodiscard]] static TerminalTransferDialogs defaults(DialogParent parent);
    [[nodiscard]] static TerminalTransferDialogs defaults(QWidget* parent);
};

/// X/Y/ZMODEM for one terminal (Phase 10). It sits between the transport and the terminal engine: while a transfer runs,
/// received bytes go to the transfer and never to the screen, keyboard and paste input is not sent, and broadcast input
/// skips the pane. ZMODEM auto-detection only *offers* a transfer: nothing is received or sent before the user agreed and
/// chose the destination or the files, every received file is confirmed by name and destination, and a remote request
/// to receive never reads a file the user did not pick. Works over every transport except a local shell (ConPTY
/// re-renders the byte stream).
class TerminalTransfer final : public QObject {
    Q_OBJECT
public:
    /// Draining: a failed or cancelled transfer ended; data still in flight is dropped until the line is quiet.
    enum class Phase { Idle, Offered, Running, Draining };

    explicit TerminalTransfer(st::terminal::TerminalSession* session, QObject* parent = nullptr);
    ~TerminalTransfer() override;

    void setDialogs(TerminalTransferDialogs dialogs) { m_dialogs = std::move(dialogs); }
    [[nodiscard]] const TerminalTransferDialogs& dialogs() const noexcept { return m_dialogs; }
    /// The transport of the current connection (nullptr: transfers are unavailable, e.g. a local shell).
    /// `escapeControl`: ZMODEM escapes every control character (a path that may translate CR/LF, such as Telnet).
    /// A running transfer is cancelled when the transport changes or its connection ends.
    void setTransport(st::terminal::TerminalTransport* transport, bool escapeControl);
    /// Where the questions belong (docs/security/locking.md): while that is locked, none is asked. An offer stays an offer and
    /// a file waits; both are asked when the lock is gone, unless the remote side gave up.
    void setQuestionPlace(DialogParent place) { m_place = std::move(place); }
    void setAutoDetect(bool on) { m_autoDetect = on; }
    [[nodiscard]] bool autoDetect() const noexcept { return m_autoDetect; }
    void setTimingForTesting(st::xfer::Timing timing) { m_timing = timing; }

    /// A connection that can carry a transfer is open and nothing else is running.
    [[nodiscard]] bool available() const;
    [[nodiscard]] Phase phase() const noexcept { return m_phase; }
    [[nodiscard]] bool active() const noexcept { return m_phase != Phase::Idle; }

    /// User-initiated (menu, command palette): asks for the destination or the files, then starts.
    void receive(st::xfer::Kind kind);
    void send(st::xfer::Kind kind);
    /// Starts directly with a destination (folder, or the target file for XMODEM) or the picked files.
    bool startReceive(st::xfer::Kind kind, const QString& destination);
    bool startSend(st::xfer::Kind kind, const QStringList& files);
    /// Cancels the running transfer (5 x CAN to the remote side) or declines an offer.
    void cancel();

    [[nodiscard]] const st::sftp::TransferProgress& progress() const noexcept { return m_progress; }
    [[nodiscard]] static QString kindName(st::xfer::Kind kind);

signals:
    void activeChanged(bool active);
    void progressChanged(const st::sftp::TransferProgress& progress);
    /// A transfer ended; `summary` is also written into the terminal.
    void finished(bool ok, const QString& summary);
    /// Every byte the transfer exchanged with the connection (tests and diagnostics; outgoing = sent to the remote).
    void traffic(bool outgoing, const QByteArray& bytes);

public:
    /// Allocated size of the remembered output tail (Phase 12 regression check: stays small however much output passes).
    [[nodiscard]] qsizetype recentTailCapacity() const noexcept { return m_recentTail.capacity(); }

private:
    QByteArray filter(const QByteArray& data);
    void askDetected();
    void declineOffer();
    bool start(st::xfer::TransferWorker::Request request, const QString& description);
    void answerOffer(const QString& name, qint64 size, bool exists);
    /// Asks; false: a lock kept the question back (before it, or while it was open), so there is no answer.
    bool ask(const std::function<void()>& question);
    void lockChanged();
    DialogParent m_place;
    bool m_offerWaits = false;  // Phase::Offered, and not asked yet because of a lock
    struct WaitingFile {
        QString name;
        qint64 size = 0;
        bool exists = false;
    };
    std::optional<WaitingFile> m_fileWaits;
    void pump();
    void updateProgress();
    void onEnded(bool ok, const QString& message);
    void setPhase(Phase phase);
    void note(const QString& text, int sgrColor);
    void stopRemote();

    st::terminal::TerminalSession* m_session;
    QPointer<st::terminal::TerminalTransport> m_transport;
    bool m_escapeControl = false;
    bool m_autoDetect = true;
    TerminalTransferDialogs m_dialogs;
    st::xfer::Timing m_timing;
    Phase m_phase = Phase::Idle;
    st::xfer::ZmodemDetector m_detector;
    bool m_offerRemoteSends = false;
    QByteArray m_held;  // received while an offer waits for the user (bounded)
    // The last bytes shown while idle: an X/YMODEM receiver started before the user chose "Send" already asked with
    // 'C' or NAK (lrzsz's rb/rx ask once and wait); that request starts a menu-started send.
    QByteArray m_recentTail;
    QElapsedTimer m_recentTime;
    void keepRecentTail(const QByteArray& data);
    std::unique_ptr<st::xfer::TransferWorker> m_worker;
    QString m_destination;  // receive: the folder (or XMODEM file) shown in questions and the summary
    bool m_acceptAll = false;
    bool m_flowHold = false;
    bool m_cancelling = false;  // the user cancelled: the worker's remaining output is not sent
    QTimer m_pump;
    QTimer m_drainQuiet;
    QTimer m_drainLimit;
    st::sftp::TransferProgress m_progress;
    QMetaObject::Connection m_stateConnection;
};

}  // namespace st::ui

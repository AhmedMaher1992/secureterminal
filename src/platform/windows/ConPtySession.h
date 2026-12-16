#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "platform/windows/WinError.h"

namespace st::platform::win {

struct ConPtyOptions {
    std::wstring applicationName;    // absolute path of the executable; used verbatim (no PATH search)
    std::wstring commandLine;        // complete command line, argv[0] first (built by shell::buildCommandLine)
    std::wstring workingDirectory;   // empty: inherit the application's
    std::vector<wchar_t> environment;  // complete UTF-16 block, double-NUL terminated; empty: inherit
    short columns = 80;
    short rows = 24;
    // Ask conhost to pass the application's VT stream through unmodified
    // (PSEUDOCONSOLE_PASSTHROUGH_MODE). Off by default: on build 22631 the flag is
    // accepted but has no observable effect (conhost still hides ?1049). Falls
    // back to the default mode when unsupported; check passthroughActive().
    bool preferPassthrough = false;
};

// All callbacks run on the session's I/O thread and must not block for long.
struct ConPtyCallbacks {
    std::function<void(unsigned long processId)> onStarted;
    std::function<void(const WinError&)> onStartFailed;       // terminal: no further callbacks
    std::function<void(const char* data, std::size_t size)> onOutput;  // raw bytes, never decoded here
    std::function<void(const WinError&)> onIoError;           // the session then winds down
    std::function<void(unsigned long exitCode)> onFinished;   // last callback; all output has been delivered
};

// The console host never gets fewer rows than this, whatever size is asked for (Phase 14): the one of Windows Server 2022
// and the Windows 10 generation discards typed input after the console was one row high. See docs/windows/conpty.md.
inline constexpr short kMinConsoleRows = 2;

// One Windows pseudoconsole with a child process attached.
//
// Threading: start() returns immediately; a single I/O thread then creates the
// pipes, pseudoconsole and process, and services both pipe directions with
// overlapped I/O, so a child that stops reading its input can never block
// output delivery (and vice versa). Every other method is thread-safe and
// non-blocking, except waitForFinished(). See docs/windows/conpty.md.
//
// Lifetime: the destructor kills the child tree and joins the I/O thread.
class ConPtySession {
public:
    enum class State { Idle, Starting, Running, Stopping, Finished, Failed };

    ConPtySession();
    ~ConPtySession();
    ConPtySession(const ConPtySession&) = delete;
    ConPtySession& operator=(const ConPtySession&) = delete;

    // True when the Pseudoconsole API exists (Windows 10 1809+).
    [[nodiscard]] static bool isSupported() noexcept;

    // May be called once.
    void start(ConPtyOptions options, ConPtyCallbacks callbacks);

    // Queues input bytes for the child. Returns false when the session is not
    // accepting input or the queue limit (16 MB) would be exceeded.
    bool write(const char* data, std::size_t size);
    /// Accepted by write() and not yet taken by the pseudoconsole.
    [[nodiscard]] std::size_t pendingInput() const;
    /// Drops it (returns the bytes dropped; they are wiped).
    std::size_t discardPendingInput();

    // Resizes the pseudoconsole. Before it exists the size is remembered and
    // used at creation. Invalid sizes (< 1) are rejected; one row becomes kMinConsoleRows.
    [[nodiscard]] std::optional<WinError> resize(short columns, short rows);

    // Backpressure: while paused no further reads are issued, so a fast child
    // eventually blocks on a full pipe instead of exhausting memory.
    void setReadPaused(bool paused);

    // Asks the shell to end (closes the pseudoconsole, which signals the child)
    // and force-terminates the process tree if it has not exited after a grace period.
    void requestStop();
    // Immediately terminates the whole process tree.
    void kill();

    bool waitForFinished(unsigned milliseconds);
    [[nodiscard]] State state() const noexcept;
    [[nodiscard]] unsigned long processId() const noexcept;
    [[nodiscard]] unsigned long exitCode() const noexcept;
    [[nodiscard]] bool isRunning() const noexcept;
    // True when the pseudoconsole was created in passthrough mode.
    [[nodiscard]] bool passthroughActive() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace st::platform::win

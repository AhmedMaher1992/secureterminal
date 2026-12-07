#pragma once

// Virtual-file drag source for Windows (Phase 10). Remote files are offered to Explorer as CFSTR_FILEDESCRIPTORW plus one
// CFSTR_FILECONTENTS stream per file, with IDataObjectAsyncCapability, so the drop completes at once and Explorer copies
// in the background with its own progress dialog. The file data arrives later (the caller downloads it when Explorer
// first asks for a file's contents) and is read from a local copy.
//
// Threading: the data object lives in the GUI thread's STA and only does quick work there (descriptors, starting a
// download). The streams are created in the process's MTA (a helper thread) and handed out as proxies, so Explorer's
// IStream::Read calls - which wait for the download - are served on COM's RPC threads, never on the GUI thread.
// No Qt here; the SFTP browser supplies the callbacks.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct IDataObject;

namespace st::platform::win {

/// Availability of one virtual file's data. Shared by the GUI side (which completes it) and the stream (which waits).
class VirtualFileData {
public:
    enum class Status { Waiting, Ready, Failed };

    /// The local copy is complete: `path` holds the file's bytes.
    void setReady(std::wstring path);
    void setFailed(std::wstring reason);
    /// Waits up to `timeout` for Ready/Failed; returns the status at the end.
    Status wait(std::chrono::milliseconds timeout, std::wstring& pathOrReason);
    [[nodiscard]] Status status() const;

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_changed;
    Status m_status = Status::Waiting;
    std::wstring m_value;
};

struct VirtualFile {
    std::wstring name;       // plain file name (already sanitised by the caller)
    std::uint64_t size = 0;  // shown by Explorer before any byte arrives
    std::int64_t modifiedUnix = 0;  // 0 = unknown
    std::shared_ptr<VirtualFileData> data = std::make_shared<VirtualFileData>();
};

struct VirtualFileCallbacks {
    /// GUI thread, first time Explorer asks for file `index`: start producing its data (must not block).
    std::function<void(std::size_t index)> requestFile;
    /// GUI thread: Explorer finished the asynchronous copy (or the drop never used the data).
    std::function<void(bool succeeded)> operationEnded;
};

/// How long a stream read waits for a download before it reports a read fault to Explorer.
inline constexpr std::chrono::minutes kVirtualFileReadTimeout{120};

/// Creates the data object (reference count 1; the caller releases it). GUI (STA) thread.
[[nodiscard]] IDataObject* createVirtualFileDataObject(std::vector<VirtualFile> files, VirtualFileCallbacks callbacks);

/// Runs the OLE drag loop with the data object (GUI thread, like QDrag::exec). Returns true when it was dropped.
bool runVirtualFileDrag(IDataObject* data);

/// Test hook: the apartment the last stream handed out by a data object was created in ("MTA" expected).
[[nodiscard]] std::string lastStreamApartmentForTesting();

}  // namespace st::platform::win

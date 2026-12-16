#pragma once

// Disk side of terminal file transfers (Phase 10): the ReceiverSink and SenderSource the engines use. Standard C++ and
// std::filesystem only; they run on the transfer worker thread.

#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "xfer/Engine.h"

namespace st::xfer {

/// A remote file name made safe for this machine, or nullopt when it cannot be. The rules are the SFTP download rules:
/// only the last path component is used (a sender's directories never become ours), and the result must be one plain
/// Windows file name (no "..", drive letters, alternate streams, device names such as CON or COM1, control or wildcard
/// characters, trailing dots or spaces). Unsafe names are refused, never altered.
[[nodiscard]] std::optional<std::string> safeLocalName(const std::string& remoteName);

/// Stream buffer of the disk side: engines read and write about 1 KiB at a time.
inline constexpr std::size_t kStreamBuffer = 1024 * 1024;

/// What the user decided about one offered file.
enum class Disposition { Write, Overwrite, KeepBoth, Skip, Cancel };

/// Receives into one destination folder the user chose. Every file goes to "<folder>/.<name>.stpart" first and is moved
/// into place when complete. A partial left by an interrupted ZMODEM transfer is offered for crash recovery (the engine
/// resumes only after the sender's CRC of the same range matched). An existing file is never replaced unless the
/// decision says so.
class FolderSink final : public ReceiverSink {
public:
    /// `ask`: the decision for one offered file (sanitised name, size, whether it already exists). Returning nullopt
    /// defers it: the owner calls Engine::decide() later with the result of resolve().
    using Ask = std::function<std::optional<Disposition>(const std::string& name, std::optional<std::uint64_t> size, bool exists)>;

    /// Whether a partial left by an interrupted transfer of the same name may be continued. Only a ZMODEM receive can
    /// verify one (the sender's CRC of the kept range); every other receive starts from an empty file.
    enum class Resume { Never, VerifiedOnly };

    FolderSink(std::filesystem::path folder, Ask ask, Resume resume = Resume::Never);
    ~FolderSink() override;

    std::optional<Decision> offer(const FileInfo& info) override;
    std::uint64_t partialSize() override;
    std::uint32_t partialCrc32(std::uint64_t length) override;
    void discardPartial() override;
    bool write(std::string_view data) override;
    void fileDone(bool complete) override;

    /// Applies a deferred disposition to the file offered last and returns the decision for the engine.
    [[nodiscard]] Decision resolve(Disposition d);
    /// Puts the finished file in place; false: it could not, and the data stays in `replacement`. Called on the thread that
    /// runs the transfer, so it may wait. Default: one rename.
    using Mover = std::function<bool(const std::filesystem::path& target, const std::filesystem::path& replacement)>;
    void setMover(Mover mover) { m_move = std::move(mover); }
    /// Complete files that could not be put in place: where their data is.
    [[nodiscard]] const std::vector<std::filesystem::path>& notMoved() const noexcept { return m_notMoved; }
    /// XMODEM carries no name: the file the user chose before starting.
    void setXmodemTarget(std::filesystem::path target) { m_xmodemTarget = std::move(target); }

    struct Done {
        std::filesystem::path path;
        bool complete = false;
    };
    [[nodiscard]] const std::vector<Done>& results() const noexcept { return m_results; }
    [[nodiscard]] const std::vector<std::string>& refused() const noexcept { return m_refused; }  // unsafe remote names
    /// Files skipped because "Keep both" found no free numbered name (the existing file was kept).
    [[nodiscard]] const std::vector<std::string>& noFreeName() const noexcept { return m_noFreeName; }
    [[nodiscard]] const std::filesystem::path& folder() const noexcept { return m_folder; }

private:
    bool open(bool resume);
    void close(bool complete);

    std::filesystem::path m_folder;
    Ask m_ask;
    Resume m_resume = Resume::Never;
    std::optional<std::filesystem::path> m_xmodemTarget;
    std::filesystem::path m_target;  // final name of the current file
    std::filesystem::path m_partial; // its .stpart
    std::optional<std::uint64_t> m_size;
    std::vector<char> m_outBuffer = std::vector<char>(kStreamBuffer);  // fewer, larger writes; outlives m_out
    std::ofstream m_out;
    bool m_open = false;
    std::vector<Done> m_results;
    Mover m_move;
    std::vector<std::filesystem::path> m_notMoved;
    std::vector<std::string> m_refused;
    std::vector<std::string> m_noFreeName;
    bool m_replace = false;  // the current file may replace an existing one (Overwrite, or the XMODEM target)
};

/// Sends exactly the files the user picked, in order; nothing else is ever read.
class PickedFilesSource final : public SenderSource {
public:
    explicit PickedFilesSource(std::vector<std::filesystem::path> files);
    std::optional<FileInfo> nextFile() override;
    std::size_t read(char* buffer, std::size_t capacity, bool& error) override;
    bool seek(std::uint64_t offset) override;
    std::uint32_t crc32(std::uint64_t length) override;
    void fileDone(bool complete) override;
    [[nodiscard]] int completed() const noexcept { return m_completed; }

private:
    std::vector<std::filesystem::path> m_files;
    std::size_t m_next = 0;
    std::vector<char> m_inBuffer = std::vector<char>(kStreamBuffer);  // outlives m_in
    std::ifstream m_in;
    std::filesystem::path m_current;
    int m_completed = 0;
};

}  // namespace st::xfer

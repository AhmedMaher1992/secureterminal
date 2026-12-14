#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace st::sftp {

/// What a download needs from the local file system beyond the C++ standard library: access rights (Phase 15). st_sftp
/// owns this interface and knows no platform; the Windows implementation is platform/windows/SftpLocalFiles.cpp. Errors
/// are short descriptions for the log and the transfer's message. Called from the transfer worker thread.
class LocalFiles {
public:
    virtual ~LocalFiles() = default;

    /// Creates `path` (it must not exist), empty and open to the current user only from its creation on.
    [[nodiscard]] virtual std::optional<std::string> createPrivate(const std::filesystem::path& path) = 0;
    /// Narrows an existing file to the current user. nullopt also where the file system has no access rights.
    [[nodiscard]] virtual std::optional<std::string> restrictToUser(const std::filesystem::path& path) = 0;

    struct Replaced {
        std::optional<std::string> error;  // set: nothing was replaced and `replacement` still exists
        bool accessKept = true;            // false: replaced, but the old access rights could not be restored
    };
    /// Moves `replacement` over `target` (same folder); the file keeps the old one's access rights, and the old content
    /// stays in place until this moment. A target that does not exist is a plain rename.
    [[nodiscard]] virtual Replaced replaceKeepingAccess(const std::filesystem::path& target, const std::filesystem::path& replacement) = 0;
};

/// The implementation for the system the program was built for (stateless, shared).
[[nodiscard]] std::shared_ptr<LocalFiles> systemLocalFiles();

}  // namespace st::sftp

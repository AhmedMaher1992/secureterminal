// The Windows implementation of sftp/LocalFiles.h on top of PrivateFile (Phase 15).
#include "platform/windows/PrivateFile.h"
#include "sftp/LocalFiles.h"

namespace st::sftp {

namespace {

namespace win = st::platform::win;

std::optional<std::string> text(const std::optional<win::WinError>& e) {
    return e ? std::optional(e->describe()) : std::nullopt;
}

class WindowsLocalFiles final : public LocalFiles {
public:
    std::optional<std::string> createPrivate(const std::filesystem::path& path) override {
        return text(win::writeNewFile(path.wstring(), {}, win::NewFileAccess::UserOnly));
    }
    std::optional<std::string> restrictToUser(const std::filesystem::path& path) override { return text(win::restrictToUser(path.wstring())); }
    Replaced replaceKeepingAccess(const std::filesystem::path& target, const std::filesystem::path& replacement) override {
        const auto r = win::replaceFileKeepingAccess(target.wstring(), replacement.wstring());
        return {text(r.error), r.accessKept};
    }
};

}  // namespace

std::shared_ptr<LocalFiles> systemLocalFiles() {
    static const auto files = std::make_shared<WindowsLocalFiles>();
    return files;
}

}  // namespace st::sftp

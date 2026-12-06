#pragma once

#include <compare>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace st::sftp {

/// An absolute remote (SFTP server) path, always normalised and UTF-8: "/" or "/a/b/c".
///
/// Remote paths are not Windows paths: they use "/" only, may contain spaces, Unicode and backslashes in names, and are
/// never parsed by QDir/QFileInfo/std::filesystem. Normalisation resolves "." and ".." lexically (".." above the root
/// stays at the root, as on a real file system) and collapses repeated slashes. Symlinks are NOT resolved here; that is
/// the server's business (see SftpSession::canonicalize). Instances are immutable values.
class SftpPath {
public:
    static constexpr std::size_t kMaxLength = 4096;
    static constexpr std::size_t kMaxNameLength = 255;

    SftpPath() = default;  // the root
    static SftpPath root() { return SftpPath(); }

    /// Parses an absolute path, or a relative one resolved against `base` (default: the root).
    /// Fails (nullopt) for empty input, embedded NUL, or results longer than kMaxLength.
    [[nodiscard]] static std::optional<SftpPath> parse(std::string_view text, const SftpPath& base = SftpPath());

    /// True for a single path component that may be created: non-empty, no '/', no NUL, not "." / "..", ≤ 255 bytes.
    [[nodiscard]] static bool isValidName(std::string_view name) noexcept;

    [[nodiscard]] const std::string& str() const noexcept { return m_text; }
    [[nodiscard]] bool isRoot() const noexcept { return m_text == "/"; }
    [[nodiscard]] std::string_view name() const noexcept;     // last component; empty for the root
    [[nodiscard]] SftpPath parent() const;                     // the root's parent is the root
    [[nodiscard]] std::vector<std::string> components() const;
    /// Appends one component. Fails for an invalid name (use parse() for multi-component relative paths).
    [[nodiscard]] std::optional<SftpPath> child(std::string_view name) const;
    /// True when `other` is this path or lies below it (component-wise, so "/ab" is not below "/a").
    [[nodiscard]] bool contains(const SftpPath& other) const noexcept;

    friend bool operator==(const SftpPath&, const SftpPath&) = default;
    friend auto operator<=>(const SftpPath&, const SftpPath&) = default;

private:
    explicit SftpPath(std::string normalised) : m_text(std::move(normalised)) {}
    std::string m_text = "/";
};

}  // namespace st::sftp

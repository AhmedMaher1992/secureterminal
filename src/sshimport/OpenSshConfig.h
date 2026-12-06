#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "forwarding/ForwardTypes.h"
#include "ssh/SshConfig.h"

/// OpenSSH client configuration (ssh_config) parser, Host/Match evaluation with first-value-wins semantics, Include
/// expansion and conversion into import candidates for the application's own session model.
///
/// Security: this code only READS configuration text. It never executes anything: ProxyCommand, LocalCommand,
/// KnownHostsCommand and `Match exec` are parsed, reported as unsupported and ignored. Environment variables are not
/// expanded. Nothing here touches the network or writes files.
namespace st::sshimport {

struct Directive {
    std::string keyword;     // lower-case canonical form ("hostname")
    std::string rawKeyword;  // as written ("HostName")
    std::vector<std::string> args;
    std::string file;
    int line = 0;
};

struct ConfigBlock {
    enum class Kind { Global, Host, Match };
    Kind kind = Kind::Global;
    std::vector<std::string> patterns;  // Host: patterns as written, negations kept ("!prod")
    std::vector<std::string> matchArgs;  // Match: criteria tokens as written
    std::vector<Directive> directives;
    std::string file;
    int line = 0;
};

struct Diagnostic {
    enum class Severity { Info, Warning, Error };
    Severity severity = Severity::Warning;
    std::string file;
    int line = 0;
    std::string message;
};

struct ParsedConfig {
    std::vector<ConfigBlock> blocks;  // in file order, Include contents inlined where the Include appeared
    std::vector<Diagnostic> diagnostics;
    std::vector<std::string> files;  // every file that was read, in reading order (the first is the root)
};

/// File access is injectable so tests (and a future sandbox) do not depend on the real file system.
struct FileAccess {
    /// Reads a file; nullopt when it cannot be read.
    std::function<std::optional<std::string>(const std::string& path, std::string& error)> read;
    /// Expands a glob pattern (wildcards `*`, `?`, `[...]` in the last path component) into existing regular files.
    std::function<std::vector<std::string>(const std::string& pattern)> glob;
    /// Directory of `path` (used for relative Include resolution).
    static FileAccess real();
};

struct ParseOptions {
    std::string homeDirectory;   // "~" expansion; empty = "~" is left untouched and reported
    std::string includeBase;     // relative Include paths resolve against this (OpenSSH: ~/.ssh)
    std::size_t maxIncludeDepth = 8;
    std::size_t maxFiles = 200;
    std::size_t maxFileBytes = 1 << 20;
    std::size_t maxDirectivesPerFile = 20000;
    FileAccess files = FileAccess::real();
};

/// Parses configuration text. `fileName` is only used for diagnostics and Include resolution.
[[nodiscard]] ParsedConfig parseText(std::string_view text, const std::string& fileName, const ParseOptions& options);
/// Reads and parses a file (and everything it includes). A missing/unreadable root file is reported as an Error.
[[nodiscard]] ParsedConfig parseFile(const std::string& path, const ParseOptions& options);

/// OpenSSH pattern matching: `*` and `?` wildcards, case-insensitive, a pattern list with `!negation`
/// (a negated match excludes the host even when another pattern matches).
[[nodiscard]] bool wildcardMatch(std::string_view pattern, std::string_view text) noexcept;
[[nodiscard]] bool matchPatternList(const std::vector<std::string>& patterns, std::string_view host) noexcept;

// ----------------------------------------------------------------------------------------------- directives

enum class DirectiveSupport {
    Imported,     // read and converted into the session model
    Unsupported,  // understood but deliberately not imported (security or out of scope); the user is told
    Unknown       // not a keyword this importer knows
};

[[nodiscard]] DirectiveSupport supportOf(std::string_view lowerKeyword) noexcept;
/// Keywords whose values accumulate over all matching blocks (all others: first value wins).
[[nodiscard]] bool isCumulative(std::string_view lowerKeyword) noexcept;

// ----------------------------------------------------------------------------------------------- resolution

struct SourceValue {
    std::vector<std::string> args;
    std::string file;
    int line = 0;
};

/// The effective settings of one host alias after evaluating every block in order.
struct ResolvedHost {
    std::string alias;
    /// first value wins for ordinary keywords; every occurrence is kept for cumulative ones.
    std::map<std::string, std::vector<SourceValue>> values;
    std::vector<Diagnostic> diagnostics;
    [[nodiscard]] const SourceValue* first(const std::string& keyword) const;
};

[[nodiscard]] ResolvedHost resolve(const ParsedConfig& config, const std::string& alias);

// ----------------------------------------------------------------------------------------------- import model

struct ForwardSpec {
    st::forwarding::ForwardRule rule;  // id/session id empty; name filled from the alias
    std::string raw;                   // the directive text, for display
    std::vector<std::string> warnings;
};

struct ImportedJump {
    st::ssh::JumpHop hop;
    std::string alias;  // the name used in ProxyJump, when it resolved through a Host block of this configuration
    std::vector<std::string> identityFiles;
};

struct ImportCandidate {
    std::string alias;     // the Host pattern; becomes the session name
    std::string hostName;  // HostName, or the alias when absent
    std::uint16_t port = 22;
    std::string user;
    std::vector<std::string> identityFiles;  // expanded; never read by the importer
    bool identitiesOnly = false;
    std::optional<bool> passwordAuthentication;
    std::optional<bool> keyboardInteractiveAuthentication;
    std::optional<bool> pubkeyAuthentication;
    std::vector<std::string> preferredAuthentications;
    std::vector<ImportedJump> jumpChain;  // structural ProxyJump
    std::string proxyJumpText;            // as written, for display
    std::vector<ForwardSpec> forwards;
    bool forwardAgent = false;
    std::string requestTty;  // yes / no / force / auto, as written
    int serverAliveIntervalSeconds = 0;
    int serverAliveCountMax = 0;
    std::string sourceFile;
    int sourceLine = 0;
    std::vector<std::string> unsupported;  // keywords that applied to this host but were not imported (ProxyCommand ...)
    std::vector<std::string> warnings;
    bool importable = true;  // false when something essential is unusable (e.g. invalid host name)

    /// Authentication methods implied by the OpenSSH settings, in the application's representation.
    [[nodiscard]] std::vector<st::ssh::AuthMethod> authMethods() const;
};

struct ImportResult {
    std::vector<ImportCandidate> hosts;
    std::vector<std::string> skippedPatterns;  // wildcard Host patterns: they only supply defaults
    std::vector<Diagnostic> diagnostics;
    std::vector<std::string> files;
};

/// Resolves every concrete (wildcard-free, non-negated) Host alias of `config` into a candidate.
[[nodiscard]] ImportResult buildImport(const ParsedConfig& config, const ParseOptions& options);

/// Convenience: `%USERPROFILE%\.ssh\config` (or ~/.ssh/config); empty when no home directory is known.
[[nodiscard]] std::string defaultConfigPath();
[[nodiscard]] std::string defaultHomeDirectory();

/// Parses "[bind_address:]port host:hostport" style forwards. Exposed for tests.
[[nodiscard]] std::optional<ForwardSpec> parseForward(st::forwarding::ForwardKind kind, const std::vector<std::string>& args,
                                                      const std::string& alias, std::string& error);

}  // namespace st::sshimport

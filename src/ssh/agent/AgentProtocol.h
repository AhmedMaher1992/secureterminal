#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace st::ssh::agent {

// OpenSSH agent protocol (draft-miller-ssh-agent): every message is uint32 length (big endian) + type byte + body.
inline constexpr std::uint8_t kFailure = 5;
inline constexpr std::uint8_t kSuccess = 6;
inline constexpr std::uint8_t kRequestIdentities = 11;
inline constexpr std::uint8_t kIdentitiesAnswer = 12;
inline constexpr std::uint8_t kSignRequest = 13;
inline constexpr std::uint8_t kSignResponse = 14;
inline constexpr std::uint8_t kExtension = 27;

/// Largest message accepted in either direction (OpenSSH's own agent limit is 256 KiB).
inline constexpr std::size_t kMaxMessage = 256 * 1024;

/// The only requests SecureTerminal passes on to the user's agent: listing keys and signing with them. Adding, removing,
/// locking, smart-card and extension requests are answered with FAILURE locally, for authentication and for a forwarded
/// agent alike, so a remote host can use the keys while the session lasts but can never change the agent.
[[nodiscard]] bool isAllowedRequest(std::uint8_t type) noexcept;

/// Where the user's keys live. Auto = the Windows OpenSSH agent's pipe, else Pageant.
enum class AgentKind { Auto, OpenSsh, Pageant, Pipe };

struct AgentSource {
    AgentKind kind = AgentKind::Auto;
    std::string pipePath;  // AgentKind::Pipe only: \\.\pipe\<name> (tests, other agents)
};

inline constexpr const char* kOpenSshAgentPipe = R"(\\.\pipe\openssh-ssh-agent)";

/// Validation for a configured pipe path: the local pipe prefix (two backslashes, dot, backslash, "pipe", backslash)
/// followed by a plain name without separators or control characters.
[[nodiscard]] bool isValidAgentPipePath(std::string_view path) noexcept;

/// A whole frame (length prefix included) holding just SSH_AGENT_FAILURE.
[[nodiscard]] std::string failureFrame();
/// Prefixes `body` with its length.
[[nodiscard]] std::string frame(std::string_view body);

/// Overwrites and clears a buffer that held agent traffic.
void wipe(std::string& buffer) noexcept;

/// Accumulates bytes from a stream and cuts complete frames out of it.
class FrameReader {
public:
    enum class Status { NeedMore, Frame, TooLarge, Empty };
    /// Appends bytes; call next() until it returns NeedMore.
    void append(const char* data, std::size_t size) { m_buffer.append(data, size); }
    /// Extracts the next complete message body (without the length prefix).
    [[nodiscard]] Status next(std::string& body);
    [[nodiscard]] std::size_t buffered() const noexcept { return m_buffer.size(); }

private:
    std::string m_buffer;
};

struct Identity {
    std::string keyBlob;  // public key in SSH wire format
    std::string comment;
    [[nodiscard]] std::string keyType() const;  // "ssh-ed25519", ... (empty when malformed)
};

/// Parses an IDENTITIES_ANSWER body (type byte included). nullopt when malformed.
[[nodiscard]] std::optional<std::vector<Identity>> parseIdentities(std::string_view body);

}  // namespace st::ssh::agent

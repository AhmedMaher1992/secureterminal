#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace st::security {

// A server host key as presented during key exchange. `keyBase64` is the base64
// of the public-key blob (the second field of an OpenSSH known_hosts line).
struct HostKeyRecord {
    std::string host;
    std::uint16_t port = 22;
    std::string keyType;  // "ssh-ed25519", "ecdsa-sha2-nistp256", "ssh-rsa", ...
    std::string keyBase64;
};

enum class HostKeyMatch {
    Match,    // an identical key is stored for this host
    Unknown,  // nothing is stored for this host
    Changed,  // keys are stored for this host and none equals the presented key
    Revoked   // the presented key is marked @revoked
};

[[nodiscard]] const char* toString(HostKeyMatch match) noexcept;

struct HostKeyLookup {
    HostKeyMatch match = HostKeyMatch::Unknown;
    // Stored keys for the host (type + base64) when the result is Changed, so the
    // caller can show what was expected.
    std::vector<HostKeyRecord> stored;
};

/// Persistent trust database for SSH host keys.
///
/// Implementations must never overwrite or drop a stored key as a side effect
/// of add(): replacing a key (a changed-key situation) is only possible through
/// the explicit replace() call, which callers use after user authorization.
class HostKeyStore {
public:
    virtual ~HostKeyStore() = default;

    [[nodiscard]] virtual HostKeyLookup lookup(const HostKeyRecord& presented) = 0;
    // Key types already trusted for the host, so the client can prefer them during negotiation.
    [[nodiscard]] virtual std::vector<std::string> trustedKeyTypes(const std::string& host, std::uint16_t port) = 0;
    // Adds a key. Returns false if the host already has a different key of the same type
    // (use replace()) or when the store cannot be written.
    [[nodiscard]] virtual bool add(const HostKeyRecord& record) = 0;
    // Removes every key of the host. Returns the number of keys removed.
    virtual std::size_t remove(const std::string& host, std::uint16_t port) = 0;
    // Replaces all keys of the host with `record`. Only for explicitly authorized updates.
    [[nodiscard]] virtual bool replace(const HostKeyRecord& record) = 0;
};

// Volatile store for tests and one-off connections.
class InMemoryHostKeyStore final : public HostKeyStore {
public:
    HostKeyLookup lookup(const HostKeyRecord& presented) override;
    std::vector<std::string> trustedKeyTypes(const std::string& host, std::uint16_t port) override;
    bool add(const HostKeyRecord& record) override;
    std::size_t remove(const std::string& host, std::uint16_t port) override;
    bool replace(const HostKeyRecord& record) override;

private:
    std::mutex m_mutex;
    std::vector<HostKeyRecord> m_records;
};

/// OpenSSH-compatible known_hosts file ("host[,host...] keytype base64 [comment]",
/// "[host]:port" for non-default ports, "@revoked" markers). The application keeps
/// its own file (so it never rewrites ~/.ssh/known_hosts) but the format is
/// interchangeable with OpenSSH. Hashed host entries ("|1|...") and "@cert-authority"
/// lines are preserved untouched when the file is rewritten but are not matched.
/// Writes are atomic (temp file + rename) and serialized by a mutex.
class KnownHostsFile final : public HostKeyStore {
public:
    explicit KnownHostsFile(std::string path);

    HostKeyLookup lookup(const HostKeyRecord& presented) override;
    std::vector<std::string> trustedKeyTypes(const std::string& host, std::uint16_t port) override;
    bool add(const HostKeyRecord& record) override;
    std::size_t remove(const std::string& host, std::uint16_t port) override;
    bool replace(const HostKeyRecord& record) override;

    [[nodiscard]] const std::string& path() const noexcept { return m_path; }

    // "host" for port 22, "[host]:port" otherwise (host lowercased).
    [[nodiscard]] static std::string hostPattern(const std::string& host, std::uint16_t port);

private:
    struct Line;
    [[nodiscard]] static bool lineMatchesHost(const Line& line, const std::string& pattern);
    std::vector<Line> load() const;
    bool save(const std::vector<Line>& lines) const;

    std::string m_path;
    std::mutex m_mutex;
};

}  // namespace st::security

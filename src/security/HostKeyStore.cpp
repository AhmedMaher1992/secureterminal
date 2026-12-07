#include "security/HostKeyStore.h"

#include "security/Sha1.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace st::security {

namespace {

std::filesystem::path pathFromUtf8(const std::string& s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

std::string pattern(const std::string& host, std::uint16_t port) {
    const std::string h = lower(host);
    if (port == 22) {
        return h;
    }
    return "[" + h + "]:" + std::to_string(port);
}

bool sameKey(const HostKeyRecord& a, const HostKeyRecord& b) { return a.keyType == b.keyType && a.keyBase64 == b.keyBase64; }

// Shared matching logic over a list of (possibly marked) records for one host.
HostKeyLookup evaluate(const HostKeyRecord& presented, const std::vector<HostKeyRecord>& hostKeys,
                       const std::vector<HostKeyRecord>& revoked) {
    HostKeyLookup result;
    for (const auto& r : revoked) {
        if (sameKey(r, presented)) {
            result.match = HostKeyMatch::Revoked;
            return result;
        }
    }
    if (hostKeys.empty()) {
        result.match = HostKeyMatch::Unknown;
        return result;
    }
    for (const auto& r : hostKeys) {
        if (sameKey(r, presented)) {
            result.match = HostKeyMatch::Match;
            return result;
        }
    }
    result.match = HostKeyMatch::Changed;
    result.stored = hostKeys;
    return result;
}

bool validRecord(const HostKeyRecord& r) {
    auto clean = [](const std::string& s) {
        return !s.empty() && std::none_of(s.begin(), s.end(), [](unsigned char c) { return c <= ' ' || c == 0x7f || c == ','; });
    };
    return clean(r.host) && clean(r.keyType) && clean(r.keyBase64);
}

}  // namespace

const char* toString(HostKeyMatch match) noexcept {
    switch (match) {
        case HostKeyMatch::Match: return "match";
        case HostKeyMatch::Unknown: return "unknown";
        case HostKeyMatch::Changed: return "changed";
        case HostKeyMatch::Revoked: return "revoked";
    }
    return "?";
}

// ---------------------------------------------------------------- in-memory

HostKeyLookup InMemoryHostKeyStore::lookup(const HostKeyRecord& presented) {
    std::lock_guard lock(m_mutex);
    std::vector<HostKeyRecord> keys;
    for (const auto& r : m_records) {
        if (lower(r.host) == lower(presented.host) && r.port == presented.port) {
            keys.push_back(r);
        }
    }
    return evaluate(presented, keys, {});
}

std::vector<std::string> InMemoryHostKeyStore::trustedKeyTypes(const std::string& host, std::uint16_t port) {
    std::lock_guard lock(m_mutex);
    std::vector<std::string> out;
    for (const auto& r : m_records) {
        if (lower(r.host) == lower(host) && r.port == port && std::find(out.begin(), out.end(), r.keyType) == out.end()) {
            out.push_back(r.keyType);
        }
    }
    return out;
}

bool InMemoryHostKeyStore::add(const HostKeyRecord& record) {
    if (!validRecord(record)) {
        return false;
    }
    std::lock_guard lock(m_mutex);
    for (const auto& r : m_records) {
        if (lower(r.host) == lower(record.host) && r.port == record.port && r.keyType == record.keyType) {
            return sameKey(r, record);
        }
    }
    m_records.push_back(record);
    return true;
}

std::size_t InMemoryHostKeyStore::remove(const std::string& host, std::uint16_t port) {
    std::lock_guard lock(m_mutex);
    const auto before = m_records.size();
    std::erase_if(m_records, [&](const HostKeyRecord& r) { return lower(r.host) == lower(host) && r.port == port; });
    return before - m_records.size();
}

bool InMemoryHostKeyStore::replace(const HostKeyRecord& record) {
    if (!validRecord(record)) {
        return false;
    }
    remove(record.host, record.port);
    return add(record);
}

// ------------------------------------------------------------- known_hosts

struct KnownHostsFile::Line {
    std::string raw;
    bool parsed = false;  // a plain-text host entry we understand
    std::string marker;   // "", "@revoked", "@cert-authority"
    std::vector<std::string> hosts;
    std::string hashSalt;    // hashed entry (|1|salt|hash): decoded salt and HMAC-SHA1 digest
    std::string hashDigest;
    std::string keyType;
    std::string keyBase64;
    std::string rest;     // trailing comment, kept verbatim
};

std::string KnownHostsFile::hostPattern(const std::string& host, std::uint16_t port) { return pattern(host, port); }

KnownHostsFile::KnownHostsFile(std::string path) : m_path(std::move(path)) {}

std::vector<KnownHostsFile::Line> KnownHostsFile::load() const {
    std::vector<Line> lines;
    std::ifstream in(pathFromUtf8(m_path), std::ios::binary);
    std::string text;
    while (std::getline(in, text)) {
        if (!text.empty() && text.back() == '\r') {
            text.pop_back();
        }
        Line line;
        line.raw = text;
        std::istringstream tokens(text);
        std::vector<std::string> t;
        std::string tok;
        while (tokens >> tok) {
            t.push_back(tok);
            if (t.size() == 4) {
                break;
            }
        }
        std::size_t i = 0;
        if (!t.empty() && t[0].rfind("#", 0) != 0) {
            if (t[0][0] == '@') {
                line.marker = t[0];
                i = 1;
            }
            const bool hashed = t.size() > i && t[i].rfind("|", 0) == 0;
            const bool wildcard = t.size() > i && t[i].find_first_of("*?!") != std::string::npos;
            if (t.size() >= i + 3 && hashed && (line.marker.empty() || line.marker == "@revoked")) {
                // OpenSSH HashKnownHosts: |1|base64(salt)|base64(HMAC-SHA1(salt, "host" or "[host]:port")).
                const auto parts = split(t[i], '|');
                if (parts.size() == 4 && parts[0].empty() && parts[1] == "1") {
                    const auto salt = base64Decode(parts[2]);
                    const auto digest = base64Decode(parts[3]);
                    if (salt && digest && digest->size() == 20) {
                        line.hashSalt = *salt;
                        line.hashDigest = *digest;
                        line.keyType = t[i + 1];
                        line.keyBase64 = t[i + 2];
                        line.parsed = true;
                    }
                }
            } else if (t.size() >= i + 3 && !hashed && !wildcard && (line.marker.empty() || line.marker == "@revoked")) {
                line.hosts = split(t[i], ',');
                for (auto& h : line.hosts) {
                    h = lower(h);
                }
                line.keyType = t[i + 1];
                line.keyBase64 = t[i + 2];
                line.parsed = true;
            }
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

bool KnownHostsFile::save(const std::vector<Line>& lines) const {
    const std::filesystem::path target = pathFromUtf8(m_path);
    std::error_code ec;
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
    }
    std::filesystem::path tmp = target;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
        for (const auto& l : lines) {
            out << l.raw << '\n';
        }
        out.flush();
        if (!out) {
            return false;
        }
    }
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

namespace {
}  // namespace

bool KnownHostsFile::lineMatchesHost(const Line& line, const std::string& pat) {
    if (!line.hashDigest.empty()) {
        const Sha1Digest mac = hmacSha1(line.hashSalt, pat);
        return std::equal(mac.begin(), mac.end(), line.hashDigest.begin(), line.hashDigest.end(),
                          [](std::uint8_t a, char b) { return a == static_cast<std::uint8_t>(b); });
    }
    return std::find(line.hosts.begin(), line.hosts.end(), pat) != line.hosts.end();
}

namespace {
}  // namespace

HostKeyLookup KnownHostsFile::lookup(const HostKeyRecord& presented) {
    std::lock_guard lock(m_mutex);
    const std::string pat = pattern(presented.host, presented.port);
    std::vector<HostKeyRecord> keys;
    std::vector<HostKeyRecord> revoked;
    for (const auto& l : load()) {
        if (!l.parsed || !lineMatchesHost(l, pat)) {
            continue;
        }
        HostKeyRecord r{presented.host, presented.port, l.keyType, l.keyBase64};
        (l.marker == "@revoked" ? revoked : keys).push_back(std::move(r));
    }
    return evaluate(presented, keys, revoked);
}

std::vector<std::string> KnownHostsFile::trustedKeyTypes(const std::string& host, std::uint16_t port) {
    std::lock_guard lock(m_mutex);
    const std::string pat = pattern(host, port);
    std::vector<std::string> out;
    for (const auto& l : load()) {
        if (l.parsed && l.marker.empty() && lineMatchesHost(l, pat) &&
            std::find(out.begin(), out.end(), l.keyType) == out.end()) {
            out.push_back(l.keyType);
        }
    }
    return out;
}

bool KnownHostsFile::add(const HostKeyRecord& record) {
    if (!validRecord(record)) {
        return false;
    }
    std::lock_guard lock(m_mutex);
    const std::string pat = pattern(record.host, record.port);
    auto lines = load();
    for (const auto& l : lines) {
        if (l.parsed && l.marker.empty() && lineMatchesHost(l, pat) && l.keyType == record.keyType) {
            return l.keyBase64 == record.keyBase64;  // never overwrite a different key of the same type
        }
    }
    Line line;
    line.raw = pat + " " + record.keyType + " " + record.keyBase64;
    lines.push_back(std::move(line));
    return save(lines);
}

std::size_t KnownHostsFile::remove(const std::string& host, std::uint16_t port) {
    std::lock_guard lock(m_mutex);
    const std::string pat = pattern(host, port);
    auto lines = load();
    std::size_t removed = 0;
    std::vector<Line> kept;
    for (auto& l : lines) {
        if (!l.parsed || l.marker == "@revoked" || !lineMatchesHost(l, pat)) {
            kept.push_back(std::move(l));
            continue;
        }
        ++removed;
        if (l.hosts.size() > 1) {  // keep the key for the other names on the line
            std::erase(l.hosts, pat);
            std::string joined;
            for (const auto& h : l.hosts) {
                joined += (joined.empty() ? "" : ",") + h;
            }
            l.raw = joined + " " + l.keyType + " " + l.keyBase64;
            kept.push_back(std::move(l));
        }
    }
    if (removed > 0 && !save(kept)) {
        return 0;
    }
    return removed;
}

bool KnownHostsFile::replace(const HostKeyRecord& record) {
    if (!validRecord(record)) {
        return false;
    }
    remove(record.host, record.port);
    return add(record);
}

}  // namespace st::security

#include "ssh/agent/AgentProtocol.h"

namespace st::ssh::agent {

namespace {

std::uint32_t readU32(const char* p) noexcept {
    const auto* u = reinterpret_cast<const unsigned char*>(p);
    return (std::uint32_t{u[0]} << 24) | (std::uint32_t{u[1]} << 16) | (std::uint32_t{u[2]} << 8) | std::uint32_t{u[3]};
}

void putU32(std::string& out, std::uint32_t v) {
    out.push_back(static_cast<char>((v >> 24) & 0xff));
    out.push_back(static_cast<char>((v >> 16) & 0xff));
    out.push_back(static_cast<char>((v >> 8) & 0xff));
    out.push_back(static_cast<char>(v & 0xff));
}

// Reads an SSH "string" at `pos`; false when it does not fit.
bool readString(std::string_view in, std::size_t& pos, std::string& out) {
    if (in.size() - pos < 4) return false;
    const std::uint32_t n = readU32(in.data() + pos);
    pos += 4;
    if (in.size() - pos < n) return false;
    out.assign(in.data() + pos, n);
    pos += n;
    return true;
}

}  // namespace

void wipe(std::string& buffer) noexcept {
    volatile char* p = buffer.data();
    for (std::size_t i = 0; i < buffer.size(); ++i) p[i] = 0;
    buffer.clear();
}

bool isValidAgentPipePath(std::string_view path) noexcept {
    constexpr std::string_view prefix = R"(\\.\pipe\)";
    if (path.size() <= prefix.size() || path.size() > 256 || path.substr(0, prefix.size()) != prefix) return false;
    for (const char c : path.substr(prefix.size())) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || c == '\\' || c == '/' || c == ':' || u == 0x7f) return false;
    }
    return true;
}

bool isAllowedRequest(std::uint8_t type) noexcept { return type == kRequestIdentities || type == kSignRequest; }

std::string frame(std::string_view body) {
    std::string out;
    out.reserve(body.size() + 4);
    putU32(out, static_cast<std::uint32_t>(body.size()));
    out.append(body);
    return out;
}

std::string failureFrame() { return frame(std::string_view("\x05", 1)); }

FrameReader::Status FrameReader::next(std::string& body) {
    if (m_buffer.size() < 4) {
        return Status::NeedMore;
    }
    const std::uint32_t n = readU32(m_buffer.data());
    if (n > kMaxMessage) {
        return Status::TooLarge;
    }
    if (n == 0) {
        m_buffer.erase(0, 4);
        return Status::Empty;
    }
    if (m_buffer.size() - 4 < n) {
        return Status::NeedMore;
    }
    body.assign(m_buffer.data() + 4, n);
    m_buffer.erase(0, 4 + static_cast<std::size_t>(n));
    return Status::Frame;
}

std::string Identity::keyType() const {
    std::size_t pos = 0;
    std::string type;
    return readString(keyBlob, pos, type) ? type : std::string();
}

std::optional<std::vector<Identity>> parseIdentities(std::string_view body) {
    if (body.size() < 5 || static_cast<std::uint8_t>(body[0]) != kIdentitiesAnswer) {
        return std::nullopt;
    }
    const std::uint32_t count = readU32(body.data() + 1);
    if (count > 10000) {
        return std::nullopt;
    }
    std::size_t pos = 5;
    std::vector<Identity> out;
    for (std::uint32_t i = 0; i < count; ++i) {
        Identity id;
        if (!readString(body, pos, id.keyBlob) || !readString(body, pos, id.comment)) {
            return std::nullopt;
        }
        out.push_back(std::move(id));
    }
    return out;
}

}  // namespace st::ssh::agent

#include "sftp/SftpPath.h"

namespace st::sftp {

namespace {

// Splits on '/', dropping empty components.
std::vector<std::string_view> split(std::string_view text) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('/', start);
        const std::size_t stop = end == std::string_view::npos ? text.size() : end;
        if (stop > start) {
            out.push_back(text.substr(start, stop - start));
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return out;
}

}  // namespace

std::optional<SftpPath> SftpPath::parse(std::string_view text, const SftpPath& base) {
    if (text.empty() || text.find('\0') != std::string_view::npos || text.size() > kMaxLength * 2) {
        return std::nullopt;
    }
    std::vector<std::string> stack;
    if (text.front() != '/') {
        stack = base.components();
    }
    for (std::string_view part : split(text)) {
        if (part == ".") {
            continue;
        }
        if (part == "..") {
            if (!stack.empty()) {
                stack.pop_back();
            }
            continue;
        }
        stack.emplace_back(part);
    }
    std::string normalised;
    for (const std::string& c : stack) {
        normalised += '/';
        normalised += c;
    }
    if (normalised.empty()) {
        normalised = "/";
    }
    if (normalised.size() > kMaxLength) {
        return std::nullopt;
    }
    return SftpPath(std::move(normalised));
}

bool SftpPath::isValidName(std::string_view name) noexcept {
    return !name.empty() && name.size() <= kMaxNameLength && name != "." && name != ".." &&
           name.find('/') == std::string_view::npos && name.find('\0') == std::string_view::npos;
}

std::string_view SftpPath::name() const noexcept {
    if (isRoot()) {
        return {};
    }
    return std::string_view(m_text).substr(m_text.rfind('/') + 1);
}

SftpPath SftpPath::parent() const {
    if (isRoot()) {
        return *this;
    }
    const std::size_t slash = m_text.rfind('/');
    return slash == 0 ? SftpPath() : SftpPath(m_text.substr(0, slash));
}

std::vector<std::string> SftpPath::components() const {
    std::vector<std::string> out;
    for (std::string_view part : split(m_text)) {
        out.emplace_back(part);
    }
    return out;
}

std::optional<SftpPath> SftpPath::child(std::string_view name) const {
    if (!isValidName(name) || m_text.size() + name.size() + 1 > kMaxLength) {
        return std::nullopt;
    }
    return SftpPath(isRoot() ? "/" + std::string(name) : m_text + "/" + std::string(name));
}

bool SftpPath::contains(const SftpPath& other) const noexcept {
    if (isRoot()) {
        return true;
    }
    if (other.m_text.size() < m_text.size() || other.m_text.compare(0, m_text.size(), m_text) != 0) {
        return false;
    }
    return other.m_text.size() == m_text.size() || other.m_text[m_text.size()] == '/';
}

}  // namespace st::sftp

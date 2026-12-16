#include "xfer/TransferFiles.h"

#include <chrono>
#include <vector>

#include "sftp/SftpTypes.h"
#include "xfer/Crc.h"

namespace st::xfer {

namespace fs = std::filesystem;

namespace {
fs::path fromUtf8(const std::string& s) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())); }
std::string toUtf8(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}
fs::path partialOf(const fs::path& target) { return target.parent_path() / fromUtf8("." + toUtf8(target.filename()) + ".stpart"); }
}  // namespace

std::optional<std::string> safeLocalName(const std::string& remoteName) {
    std::string name = remoteName;
    const auto slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name = name.substr(slash + 1);  // only the last component, never a path
    if (name.empty() || name == "." || name == ".." || name.size() > 255) return std::nullopt;
    if (!st::sftp::isSafeLocalFileName(name)) return std::nullopt;
    return name;
}

FolderSink::FolderSink(fs::path folder, Ask ask, Resume resume) : m_folder(std::move(folder)), m_ask(std::move(ask)), m_resume(resume) {}

FolderSink::~FolderSink() { close(false); }

std::optional<Decision> FolderSink::offer(const FileInfo& info) {
    m_size = info.size;
    if (m_xmodemTarget) {  // XMODEM: the user picked the target before the transfer started
        m_target = *m_xmodemTarget;
        m_partial = partialOf(m_target);
        m_replace = true;  // the user picked this file as the target in the save dialog
        if (!open(false)) return Decision{Decision::Action::Cancel, 0};
        return Decision{};
    }
    const auto name = safeLocalName(info.name);
    if (!name) {
        m_refused.push_back(info.name);
        return Decision{Decision::Action::Skip, 0};  // never altered into something else, never written
    }
    m_target = m_folder / fromUtf8(*name);
    m_partial = partialOf(m_target);
    std::error_code ec;
    const bool exists = fs::exists(m_target, ec);
    const auto d = m_ask ? m_ask(*name, info.size, exists) : std::optional<Disposition>(exists ? Disposition::Skip : Disposition::Write);
    if (!d) return std::nullopt;
    return resolve(*d);
}

Decision FolderSink::resolve(Disposition d) {
    switch (d) {
        case Disposition::Cancel: return Decision{Decision::Action::Cancel, 0};
        case Disposition::Skip: return Decision{Decision::Action::Skip, 0};
        case Disposition::KeepBoth: {
            const std::string base = toUtf8(m_target.filename());
            bool found = false;
            for (int n = 1; n < 1000 && !found; ++n) {
                const fs::path candidate = m_folder / fromUtf8(st::sftp::numberedName(base, n));
                std::error_code ec;
                const bool taken = fs::exists(candidate, ec) || ec;  // a name that cannot be checked counts as taken
                if (!taken && !fs::exists(partialOf(candidate), ec)) {
                    m_target = candidate;
                    m_partial = partialOf(candidate);
                    found = true;
                }
            }
            if (!found) {
                // Never falls back to the original name: that would replace the file the user chose to keep.
                m_noFreeName.push_back(base);
                return Decision{Decision::Action::Skip, 0};
            }
            break;
        }
        case Disposition::Write:
        case Disposition::Overwrite: break;
    }
    m_replace = d == Disposition::Overwrite;
    // A partial of this name from an interrupted transfer is kept only for a ZMODEM crash recovery, which the engine
    // verifies against the sender's CRC first (and discards on a mismatch). Every other receive starts empty.
    if (!open(m_resume == Resume::VerifiedOnly)) return Decision{Decision::Action::Cancel, 0};
    return Decision{};
}

bool FolderSink::open(bool resume) {
    close(false);
    std::error_code ec;
    fs::create_directories(m_target.parent_path(), ec);
    const bool keep = resume && fs::exists(m_partial, ec) && fs::file_size(m_partial, ec) > 0;
    m_out.rdbuf()->pubsetbuf(m_outBuffer.data(), static_cast<std::streamsize>(m_outBuffer.size()));  // before open
    m_out.open(m_partial, std::ios::binary | (keep ? std::ios::app : std::ios::trunc));
    m_open = static_cast<bool>(m_out);
    return m_open;
}

std::uint64_t FolderSink::partialSize() {
    std::error_code ec;
    if (!m_open) return 0;
    m_out.flush();
    const auto n = fs::file_size(m_partial, ec);
    return ec ? 0 : n;
}

std::uint32_t FolderSink::partialCrc32(std::uint64_t length) {
    m_out.flush();
    std::ifstream in(m_partial, std::ios::binary);
    std::uint32_t reg = 0xFFFFFFFFu;
    std::vector<char> buffer(1 << 16);
    while (length > 0 && in) {
        in.read(buffer.data(), static_cast<std::streamsize>(std::min<std::uint64_t>(length, buffer.size())));
        const auto n = static_cast<std::size_t>(in.gcount());
        if (n == 0) break;
        reg = crc32Update(std::string_view(buffer.data(), n), reg);
        length -= n;
    }
    return ~reg;
}

void FolderSink::discardPartial() {
    m_out.close();
    m_out.rdbuf()->pubsetbuf(m_outBuffer.data(), static_cast<std::streamsize>(m_outBuffer.size()));
    m_out.open(m_partial, std::ios::binary | std::ios::trunc);
    m_open = static_cast<bool>(m_out);
}

bool FolderSink::write(std::string_view data) {
    if (!m_open) return false;
    m_out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(m_out);
}

void FolderSink::fileDone(bool complete) { close(complete); }

void FolderSink::close(bool complete) {
    if (!m_open) return;
    m_open = false;
    m_out.flush();
    m_out.close();
    std::error_code ec;
    if (complete) {
        // Replaces only after the user chose Overwrite. A file of this name that appeared meanwhile (Write, Keep both)
        // is kept, and the received data stays in the partial.
        if (!m_replace && (fs::exists(m_target, ec) || ec)) {
            m_results.push_back({m_partial, false});
            m_notMoved.push_back(m_partial);
            return;
        }
        bool moved = false;
        if (m_move) {
            moved = m_move(m_target, m_partial);
        } else {
            fs::rename(m_partial, m_target, ec);
            moved = !ec;
        }
        m_results.push_back({moved ? m_target : m_partial, moved});
        if (!moved) m_notMoved.push_back(m_partial);
    } else {
        m_results.push_back({m_partial, false});  // kept for a later crash recovery
    }
}

PickedFilesSource::PickedFilesSource(std::vector<fs::path> files) : m_files(std::move(files)) {}

std::optional<FileInfo> PickedFilesSource::nextFile() {
    while (m_next < m_files.size()) {
        m_current = m_files[m_next++];
        m_in.close();
        m_in.clear();
        m_in.rdbuf()->pubsetbuf(m_inBuffer.data(), static_cast<std::streamsize>(m_inBuffer.size()));  // before open
        m_in.open(m_current, std::ios::binary);
        if (!m_in) continue;  // vanished since it was picked: skipped
        std::error_code ec;
        FileInfo info;
        info.name = toUtf8(m_current.filename());  // the name only, never the local path
        info.size = fs::file_size(m_current, ec);
        const auto t = fs::last_write_time(m_current, ec);
        if (!ec) {
            info.modified = std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::clock_cast<std::chrono::system_clock>(t).time_since_epoch())
                                .count();
        }
        info.mode = 0100644;
        return info;
    }
    return std::nullopt;
}

std::size_t PickedFilesSource::read(char* buffer, std::size_t capacity, bool& error) {
    error = false;
    m_in.read(buffer, static_cast<std::streamsize>(capacity));
    if (m_in.bad()) {
        error = true;
        return 0;
    }
    return static_cast<std::size_t>(m_in.gcount());
}

bool PickedFilesSource::seek(std::uint64_t offset) {
    m_in.clear();
    m_in.seekg(static_cast<std::streamoff>(offset));
    return static_cast<bool>(m_in);
}

std::uint32_t PickedFilesSource::crc32(std::uint64_t length) {
    std::ifstream in(m_current, std::ios::binary);
    std::uint32_t reg = 0xFFFFFFFFu;
    std::vector<char> buffer(1 << 16);
    while (length > 0 && in) {
        in.read(buffer.data(), static_cast<std::streamsize>(std::min<std::uint64_t>(length, buffer.size())));
        const auto n = static_cast<std::size_t>(in.gcount());
        if (n == 0) break;
        reg = crc32Update(std::string_view(buffer.data(), n), reg);
        length -= n;
    }
    return ~reg;
}

void PickedFilesSource::fileDone(bool complete) {
    if (complete) ++m_completed;
    m_in.close();
}

}  // namespace st::xfer

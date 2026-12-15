#include "sessions/OtherImports.h"

#include <algorithm>
#include <charconv>
#include <set>

#include "sessions/Validation.h"

namespace st::sessions {

using st::textimport::Field;

namespace {

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

std::string trimmedText(const std::string& s) {
    const auto first = s.find_first_not_of(" \t");
    return first == std::string::npos ? std::string() : s.substr(first, s.find_last_not_of(" \t") - first + 1);
}

std::optional<int> number(const std::string& text, int from, int to) {
    const std::string t = trimmedText(text);
    int value = 0;
    const auto [end, ec] = std::from_chars(t.data(), t.data() + t.size(), value);
    if (ec != std::errc() || end != t.data() + t.size() || value < from || value > to) return std::nullopt;
    return value;
}

/// Splits "user@host:port" / "[ipv6]:port"; nothing is checked here (validation does that).
struct Address {
    std::string user, host;
    std::optional<int> port;
    bool portBad = false;
};
Address splitAddress(std::string text) {
    Address a;
    text = trimmedText(text);
    if (const auto scheme = text.find("://"); scheme != std::string::npos) text = text.substr(scheme + 3);
    while (!text.empty() && text.back() == '/') text.pop_back();
    if (const auto at = text.rfind('@'); at != std::string::npos) {
        a.user = text.substr(0, at);
        text = text.substr(at + 1);
    }
    std::string port;
    if (!text.empty() && text.front() == '[') {
        const auto close = text.find(']');
        if (close != std::string::npos) {
            a.host = text.substr(1, close - 1);
            if (close + 1 < text.size() && text[close + 1] == ':') port = text.substr(close + 2);
        } else {
            a.host = text;
        }
    } else if (std::count(text.begin(), text.end(), ':') == 1) {
        const auto colon = text.find(':');
        a.host = text.substr(0, colon);
        port = text.substr(colon + 1);
    } else {
        a.host = text;  // also an IPv6 address without brackets
    }
    if (!port.empty()) {
        a.port = number(port, 1, 65535);
        a.portBad = !a.port;
    }
    return a;
}

/// Finds or makes the folders of "A/B/C" (also with backslashes); "" = no folder.
class FolderTree {
public:
    explicit FolderTree(ImportBundle& bundle) : m_bundle(bundle) {}
    std::optional<std::string> keyFor(const std::string& path) {
        std::optional<std::string> parent;
        std::string full;
        std::size_t start = 0;
        int depth = 0;
        while (start <= path.size() && depth < 32) {
            auto end = path.find_first_of("/\\", start);
            if (end == std::string::npos) end = path.size();
            const std::string name = trimmedText(path.substr(start, end - start));
            start = end + 1;
            if (name.empty()) continue;
            full += "/" + lower(name);
            ++depth;
            auto it = m_keys.find(full);
            if (it == m_keys.end()) {
                const std::string key = "f" + std::to_string(m_keys.size() + 1);
                m_bundle.folders.push_back({key, name, parent});
                it = m_keys.emplace(full, key).first;
            }
            parent = it->second;
        }
        return parent;
    }

private:
    ImportBundle& m_bundle;
    std::map<std::string, std::string> m_keys;
};

SavedSession fresh(const ImportDefaults& defaults, Protocol protocol) {
    SavedSession s = defaults.base;
    s.id.clear();
    s.name.clear();
    s.folderId.reset();
    s.credentialRef.reset();
    s.protocol = protocol;
    if (protocol != Protocol::Ssh) s.credentialSetId.reset();  // an SSH password must not become a clear-text logon secret
    return s;
}

/// Names must be unique per folder: "web", "web (2)", ...
std::string uniqueName(std::set<std::pair<std::string, std::string>>& taken, const std::string& folder, const std::string& name) {
    std::string candidate = name;
    for (int n = 2; !taken.emplace(folder, lower(candidate)).second && n < 100000; ++n) candidate = name + " (" + std::to_string(n) + ")";
    return candidate;
}

}  // namespace

std::optional<Protocol> protocolFromWord(const std::string& raw) {
    const std::string w = lower(trimmedText(raw));
    if (w == "ssh" || w == "ssh2" || w == "sftp") return Protocol::Ssh;
    if (w == "telnet") return Protocol::Telnet;
    if (w == "raw" || w == "tcp" || w == "raw tcp" || w == "rawtcp") return Protocol::RawTcp;
    if (w == "serial" || w == "com") return Protocol::Serial;
    return std::nullopt;
}

ImportBundle bundleFromTable(const st::textimport::Table& table, const std::vector<Field>& columns, const ImportDefaults& defaults) {
    ImportBundle bundle;
    FolderTree folders(bundle);
    std::set<std::pair<std::string, std::string>> taken;
    const auto cell = [&](const std::vector<std::string>& row, Field field) -> std::string {
        for (std::size_t c = 0; c < columns.size() && c < row.size(); ++c) {
            if (columns[c] == field && !(c < table.secret.size() && table.secret[c])) return trimmedText(row[c]);
        }
        return {};
    };
    int withPassword = 0, unknownProtocol = 0, badPort = 0, noHost = 0;
    std::string firstPasswordRow;
    for (std::size_t r = 0; r < table.rows.size(); ++r) {
        const auto& row = table.rows[r];
        const std::string address = cell(row, Field::Host);
        const std::string rowName = "row " + std::to_string(r + 1 + (table.hasHeader ? 1 : 0));
        if (st::textimport::addressHasPassword(address)) {
            if (withPassword++ == 0) firstPasswordRow = rowName;
            continue;
        }
        std::string name = cell(row, Field::Name);
        if (address.empty() && name.empty()) continue;
        Protocol protocol = Protocol::Ssh;
        if (const std::string word = cell(row, Field::Protocol); !word.empty()) {
            const auto known = protocolFromWord(word);
            if (!known) {
                ++unknownProtocol;
                continue;
            }
            protocol = *known;
        } else if (const auto scheme = address.find("://"); scheme != std::string::npos) {
            const auto known = protocolFromWord(address.substr(0, scheme));
            if (!known) {
                ++unknownProtocol;
                continue;
            }
            protocol = *known;
        }
        SavedSession s = fresh(defaults, protocol);
        const Address a = splitAddress(address);
        std::optional<int> port = a.port;
        bool portBad = a.portBad;
        if (const std::string text = cell(row, Field::Port); !text.empty()) {
            // For a serial line this column holds the speed.
            port = protocol == Protocol::Serial ? number(text, 50, 4000000) : number(text, 1, 65535);
            portBad = !port;
        }
        if (portBad) {
            ++badPort;
            continue;
        }
        if (name.empty() && a.host.empty()) {  // "user@": nothing to name the session after, and nothing to connect to
            ++noHost;
            continue;
        }
        std::string user = cell(row, Field::Username);
        if (user.empty()) user = a.user;
        if (user.empty()) user = defaults.username;
        s.description = cell(row, Field::Description);
        if (protocol == Protocol::Ssh) {
            s.ssh.host = a.host;
            s.ssh.port = port.value_or(22);
            s.ssh.username = user;
        } else if (protocol == Protocol::Telnet) {
            s.telnet.host = a.host;
            s.telnet.port = port.value_or(23);
        } else if (protocol == Protocol::RawTcp) {
            s.raw.host = a.host;
            s.raw.port = port.value_or(0);
        } else {
            s.serial.port = a.host;  // "COM3"
            if (port) s.serial.baudRate = *port;
        }
        if (name.empty()) name = a.host;
        const std::string folder = cell(row, Field::Folder);
        ImportBundle::SessionEntry e;
        e.folderKey = folders.keyFor(folder);
        s.name = uniqueName(taken, e.folderKey.value_or(std::string()), name);
        e.session = std::move(s);
        bundle.sessions.push_back(std::move(e));
    }
    if (withPassword > 0) bundle.notes.push_back(std::to_string(withPassword) + " row(s) have a password in the address and are not imported (the first is " + firstPasswordRow + ").");
    if (unknownProtocol > 0) bundle.notes.push_back(std::to_string(unknownProtocol) + " row(s) have an unknown protocol and are not imported.");
    if (badPort > 0) bundle.notes.push_back(std::to_string(badPort) + " row(s) have an invalid port and are not imported.");
    if (noHost > 0) bundle.notes.push_back(std::to_string(noHost) + " row(s) have an address without a host and are not imported.");
    if (std::any_of(table.secret.begin(), table.secret.end(), [](bool b) { return b; })) bundle.notes.push_back("Columns with passwords or keys were not read.");
    return bundle;
}

// ------------------------------------------------------------------------------------------------- PuTTY

const std::vector<std::string>& puttyValueNames() {
    static const std::vector<std::string> names = {"HostName", "PortNumber", "Protocol", "UserName", "TerminalType", "PublicKeyFile", "PingIntervalSecs", "PingInterval",
                                                   "SerialLine", "SerialSpeed", "SerialDataBits", "SerialStopHalfbits", "SerialParity", "SerialFlowControl"};
    return names;
}

std::string unescapePuttyName(const std::string& key) {
    const auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    std::string out;
    for (std::size_t i = 0; i < key.size(); ++i) {
        if (key[i] == '%' && i + 2 < key.size() && hex(key[i + 1]) >= 0 && hex(key[i + 2]) >= 0) {
            out += static_cast<char>(hex(key[i + 1]) * 16 + hex(key[i + 2]));
            i += 2;
        } else {
            out += key[i];
        }
    }
    return out;
}

ImportBundle bundleFromPutty(const std::vector<PuttySession>& sessions, const ImportDefaults& defaults) {
    ImportBundle bundle;
    std::set<std::pair<std::string, std::string>> taken;
    int keys = 0, skipped = 0;
    for (const auto& p : sessions) {
        const auto text = [&p](const char* name) {
            const auto it = p.values.find(name);
            return it != p.values.end() ? trimmedText(it->second) : std::string();
        };
        const std::string word = text("Protocol");
        const auto protocol = protocolFromWord(word.empty() ? "ssh" : word);
        std::string host = text("HostName");
        if (p.name == "Default Settings" && host.empty()) continue;  // PuTTY's own defaults, not a session
        if (!protocol || (*protocol != Protocol::Serial && host.empty()) || st::textimport::addressHasPassword(host)) {
            ++skipped;
            continue;
        }
        SavedSession s = fresh(defaults, *protocol);
        s.name = uniqueName(taken, {}, p.name.empty() ? host : p.name);
        std::string user = text("UserName");
        if (const auto at = host.rfind('@'); at != std::string::npos) {  // PuTTY accepts user@host here
            if (user.empty()) user = host.substr(0, at);
            host = host.substr(at + 1);
        }
        if (host.size() > 1 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
        const auto port = number(text("PortNumber"), 1, 65535);
        const std::string terminal = text("TerminalType");
        const bool terminalOk = isSupportedTerminalType(terminal);
        if (*protocol == Protocol::Ssh) {
            s.ssh.host = host;
            s.ssh.port = port.value_or(22);
            s.ssh.username = user.empty() ? defaults.username : user;
            if (terminalOk) s.ssh.terminalType = terminal;
            const int minutes = number(text("PingInterval"), 0, 1440).value_or(0);
            const int seconds = minutes * 60 + number(text("PingIntervalSecs"), 0, 3600).value_or(0);
            if (seconds > 0) {
                s.ssh.keepaliveEnabled = true;
                s.ssh.keepaliveIntervalSeconds = std::min(seconds, 86400);
            }
            if (!text("PublicKeyFile").empty()) {
                ++keys;
                s.description = "PuTTY used the key file " + text("PublicKeyFile") + " (convert it to the OpenSSH format to use it here).";
            }
        } else if (*protocol == Protocol::Telnet) {
            s.telnet.host = host;
            s.telnet.port = port.value_or(23);
            if (terminalOk) s.telnet.terminalType = terminal;
        } else if (*protocol == Protocol::RawTcp) {
            s.raw.host = host;
            s.raw.port = port.value_or(0);
        } else {
            s.serial.port = text("SerialLine");
            s.serial.baudRate = number(text("SerialSpeed"), 50, 4000000).value_or(9600);
            s.serial.dataBits = number(text("SerialDataBits"), 5, 8).value_or(8);
            const int stop = number(text("SerialStopHalfbits"), 2, 4).value_or(2);
            s.serial.stopBits = stop == 4 ? SerialStopBits::Two : stop == 3 ? SerialStopBits::OnePointFive : SerialStopBits::One;
            switch (number(text("SerialParity"), 0, 4).value_or(0)) {
                case 1: s.serial.parity = SerialParity::Odd; break;
                case 2: s.serial.parity = SerialParity::Even; break;
                case 3: s.serial.parity = SerialParity::Mark; break;
                case 4: s.serial.parity = SerialParity::Space; break;
                default: s.serial.parity = SerialParity::None; break;
            }
            const int flow = number(text("SerialFlowControl"), 0, 3).value_or(1);
            s.serial.flowControl = flow == 2 ? SerialFlowControl::RtsCts : flow == 1 ? SerialFlowControl::XonXoff : SerialFlowControl::None;
        }
        ImportBundle::SessionEntry e;
        e.session = std::move(s);
        bundle.sessions.push_back(std::move(e));
    }
    if (keys > 0) bundle.notes.push_back(std::to_string(keys) + " session(s) used a PuTTY key file (.ppk), which cannot be used here yet; its path is in the notes of the session.");
    if (skipped > 0) bundle.notes.push_back(std::to_string(skipped) + " PuTTY session(s) have no host, an unknown connection type or a password in the address and are not imported.");
    return bundle;
}

}  // namespace st::sessions

#include "sessions/SecureCrtImport.h"

#include <QXmlStreamReader>
#include <algorithm>
#include <map>
#include <optional>
#include <set>

#include "sessions/Validation.h"
#include "textimport/DelimitedText.h"

namespace st::sessions {

namespace {

constexpr int kMaxDepth = 32;
constexpr std::size_t kMaxSessions = 20000;
constexpr qsizetype kMaxValueChars = 4096;

struct Found {
    std::map<std::string, std::string> values;  // only listed names
    std::string notes;                          // the lines of "Description"
};

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

std::optional<int> number(const std::string& text, int low, int high) {
    if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    const int n = std::stoi(text);
    return n >= low && n <= high ? std::optional(n) : std::nullopt;
}

class Reader {
public:
    Reader(const QByteArray& xml, const ImportDefaults& defaults) : m_xml(xml), m_defaults(defaults) {
        for (const auto& name : secureCrtValueNames()) m_names.insert(QString::fromStdString(name));
    }

    ParseResult run() {
        bool sessions = false;
        const bool root = next();
        if (!m_problem.empty()) return fail(m_problem);
        if (!root || m_xml.name() != QLatin1String("VanDyke")) return fail("this is not a settings export of SecureCRT (its first element is not \"VanDyke\")");
        while (next()) {
            if (m_xml.name() == QLatin1String("key") && name() == QLatin1String("Sessions") && !sessions) {
                sessions = true;
                readFolder(std::nullopt, 0);
            } else {
                m_xml.skipCurrentElement();
            }
            if (!m_problem.empty()) return fail(m_problem);
        }
        if (m_xml.hasError()) return fail("line " + std::to_string(m_xml.lineNumber()) + " is not valid XML");
        if (!sessions) return fail("the export contains no sessions");
        note(m_other, " session(s) use a connection type that is not supported here (for example SSH1, RLogin or RDP) and are not imported.");
        note(m_noHost, " session(s) have no host and are not imported.");
        note(m_withPassword, " session(s) have a password in the address and are not imported.");
        note(m_badPort, " session(s) have an invalid port and are not imported.");
        note(m_firewall, " session(s) connected through a firewall or another session; set the jump host yourself.");
        note(m_serial, " serial session(s) use a parity or stop bits that this import does not know; check them.");
        ParseResult out;
        out.bundle = std::move(m_bundle);
        return out;
    }

private:
    static ParseResult fail(std::string why) {
        ParseResult out;
        out.error = std::move(why);
        return out;
    }
    // The next start element at this level; false at the level's end, at an error and at a document type.
    bool next() {
        while (!m_xml.atEnd()) {
            const auto token = m_xml.readNext();
            if (token == QXmlStreamReader::DTD || token == QXmlStreamReader::EntityReference) {
                m_problem = "it contains a document type or entities, which no export has";
                return false;
            }
            if (token == QXmlStreamReader::StartElement) return true;
            if (token == QXmlStreamReader::EndElement) return false;
        }
        return false;
    }
    [[nodiscard]] QStringView name() const { return m_xml.attributes().value(QLatin1String("name")); }
    void note(int count, const char* text) {
        if (count > 0) m_bundle.notes.push_back(std::to_string(count) + text);
    }

    // The content of a <key> that is a folder (or the root). Its keys are folders or sessions: a session says so itself.
    void readFolder(const std::optional<std::string>& folder, int depth) {
        if (depth > kMaxDepth) {
            m_problem = "its folders are nested too deeply";
            return;
        }
        while (m_problem.empty() && next()) {
            if (m_xml.name() != QLatin1String("key")) {
                m_xml.skipCurrentElement();
                continue;
            }
            readKey(name().toString().left(255).trimmed().toStdString(), folder, depth);
        }
    }

    void readKey(const std::string& keyName, const std::optional<std::string>& folder, int depth) {
        Found found;
        std::optional<std::string> own;  // made when the first key inside shows that this is a folder
        const auto asFolder = [&]() -> const std::optional<std::string>& {
            if (!own) {
                own = "f" + std::to_string(m_bundle.folders.size() + 1);
                m_bundle.folders.push_back({*own, keyName, folder});
            }
            return own;
        };
        while (m_problem.empty() && next()) {
            if (m_xml.name() == QLatin1String("key")) {
                if (depth + 1 > kMaxDepth) {
                    m_problem = "its folders are nested too deeply";
                    return;
                }
                const std::string inner = name().toString().left(255).trimmed().toStdString();
                readKey(inner, asFolder(), depth + 1);
            } else if (m_names.contains(name().toString())) {
                const std::string valueName = name().toString().toStdString();
                if (m_xml.name() == QLatin1String("array")) {
                    if (valueName == "Description") readNotes(found.notes);
                    else m_xml.skipCurrentElement();
                } else {
                    found.values[valueName] = m_xml.readElementText(QXmlStreamReader::SkipChildElements).left(kMaxValueChars).trimmed().toStdString();
                }
            } else {
                m_xml.skipCurrentElement();  // everything not listed, passwords among it, is never looked at
            }
        }
        const auto marked = found.values.find("Is Session");
        if (m_problem.empty() && marked != found.values.end() && marked->second == "1") add(keyName, found, folder);
    }

    void readNotes(std::string& notes) {
        while (next()) {
            const QString line = m_xml.readElementText(QXmlStreamReader::SkipChildElements);
            if (notes.size() + static_cast<std::size_t>(line.size()) > static_cast<std::size_t>(kMaxValueChars)) continue;
            if (!notes.empty()) notes += '\n';
            notes += line.toStdString();
        }
    }

    void add(const std::string& sessionName, const Found& found, const std::optional<std::string>& folder) {
        const auto text = [&found](const char* name) {
            const auto it = found.values.find(name);
            return it != found.values.end() ? it->second : std::string();
        };
        if (sessionName == "Default" && !folder) return;  // the program's own defaults, not a session
        if (m_bundle.sessions.size() >= kMaxSessions) {
            m_problem = "it has more than " + std::to_string(kMaxSessions) + " sessions";
            return;
        }
        static const std::map<std::string, Protocol> known = {{"SSH2", Protocol::Ssh}, {"Telnet", Protocol::Telnet}, {"Raw", Protocol::RawTcp}, {"Serial", Protocol::Serial}};
        const auto protocol = known.find(text("Protocol Name"));
        if (protocol == known.end()) {
            ++m_other;
            return;
        }
        std::string host = text("Hostname");
        std::string user = text("Username");
        if (protocol->second != Protocol::Serial) {
            if (host.empty()) {
                ++m_noHost;
                return;
            }
            if (st::textimport::addressHasPassword(host)) {
                ++m_withPassword;
                return;
            }
            if (const auto at = host.rfind('@'); at != std::string::npos) {
                if (user.empty()) user = host.substr(0, at);
                host = host.substr(at + 1);
            }
        }
        const char* portName = protocol->second == Protocol::Ssh ? "[SSH2] Port" : "Port";
        const auto port = number(text(portName), 1, 65535);
        if (!port && !text(portName).empty()) {
            ++m_badPort;
            return;
        }
        SavedSession s = m_defaults.base;
        s.id.clear();
        s.folderId.reset();
        s.credentialRef.reset();
        s.protocol = protocol->second;
        if (s.protocol != Protocol::Ssh) s.credentialSetId.reset();  // an SSH password must not become a clear-text logon secret
        s.description = found.notes;
        const std::string terminal = lower(text("Terminal Type"));
        switch (s.protocol) {
            case Protocol::Ssh:
                s.ssh.host = host;
                s.ssh.port = port.value_or(22);
                s.ssh.username = user.empty() ? m_defaults.username : user;
                if (isSupportedTerminalType(terminal)) s.ssh.terminalType = terminal;
                break;
            case Protocol::Telnet:
                s.telnet.host = host;
                s.telnet.port = port.value_or(23);
                if (isSupportedTerminalType(terminal)) s.telnet.terminalType = terminal;
                break;
            case Protocol::RawTcp:
                s.raw.host = host;
                s.raw.port = port.value_or(0);
                break;
            default: {
                s.serial.port = text("Com Port");
                s.serial.baudRate = number(text("Baud Rate"), 50, 4000000).value_or(9600);
                s.serial.dataBits = number(text("Data Bits"), 5, 8).value_or(8);
                // The exports this was written from have 0 for both. What other numbers mean is not known for certain.
                const auto unknown = [&text](const char* name) { return !text(name).empty() && text(name) != "0"; };
                if (unknown("Parity") || unknown("Stop Bits")) ++m_serial;
                s.serial.parity = SerialParity::None;
                s.serial.stopBits = SerialStopBits::One;
                s.serial.flowControl = text("CTS Flow") == "1"   ? SerialFlowControl::RtsCts
                                       : text("XON Flow") == "1" ? SerialFlowControl::XonXoff
                                                                 : SerialFlowControl::None;
                break;
            }
        }
        if (const std::string firewall = text("Firewall Name"); !firewall.empty() && firewall != "None") ++m_firewall;
        const std::string base = sessionName.empty() ? host : sessionName;
        s.name = base;
        for (int n = 2; !m_taken.emplace(folder.value_or(std::string()), lower(s.name)).second && n < 100000; ++n) s.name = base + " (" + std::to_string(n) + ")";
        ImportBundle::SessionEntry e;
        e.folderKey = folder;
        e.session = std::move(s);
        m_bundle.sessions.push_back(std::move(e));
    }

    QXmlStreamReader m_xml;
    const ImportDefaults& m_defaults;
    std::set<QString> m_names;
    ImportBundle m_bundle;
    std::set<std::pair<std::string, std::string>> m_taken;
    std::string m_problem;
    int m_other = 0, m_noHost = 0, m_withPassword = 0, m_badPort = 0, m_firewall = 0, m_serial = 0;
};

}  // namespace

const std::vector<std::string>& secureCrtValueNames() {
    static const std::vector<std::string> names = {"Is Session", "Protocol Name", "Hostname", "Username", "[SSH2] Port", "Port", "Terminal Type", "Firewall Name", "Description",
                                                   "Com Port", "Baud Rate", "Data Bits", "Parity", "Stop Bits", "CTS Flow", "XON Flow"};
    return names;
}

ParseResult bundleFromSecureCrt(const QByteArray& xml, const ImportDefaults& defaults) {
    if (xml.size() > kMaxSecureCrtBytes) {
        ParseResult out;
        out.error = "the file is larger than 64 MB";
        return out;
    }
    return Reader(xml, defaults).run();
}

}  // namespace st::sessions

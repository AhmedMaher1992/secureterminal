#include "sessions/Portability.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>

#include "sessions/SessionManager.h"
#include "sessions/Validation.h"

namespace st::sessions {

namespace {

constexpr std::size_t kMaxFolders = 5000;
constexpr std::size_t kMaxSessions = 20000;
constexpr std::size_t kMaxProfiles = 500;
constexpr std::size_t kMaxMacros = 1000;

QString q(const std::string& s) { return QString::fromStdString(s); }
std::string u8(const QString& s) { return s.toStdString(); }
bool hasControl(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

// ------------------------------------------------------------------------------------------------- export

QJsonArray authArray(const std::vector<st::ssh::AuthMethod>& methods) {
    QJsonArray a;
    for (const auto& m : methods) {
        QJsonObject o{{"kind", q(std::string(st::ssh::toString(m.kind)))}};
        if (m.kind == st::ssh::AuthMethodKind::PublicKey) o["key"] = q(m.privateKeyPath);
        a.append(o);
    }
    return a;
}

QJsonObject profileJson(const TerminalProfile& p) {
    QJsonArray rules;
    for (const auto& r : p.highlights) {
        rules.append(QJsonObject{{"pattern", q(r.pattern)}, {"regex", r.regex}, {"caseSensitive", r.caseSensitive},
                                 {"color", static_cast<qint64>(r.color)}, {"bold", r.bold}, {"underline", r.underline},
                                 {"enabled", r.enabled}});
    }
    return QJsonObject{{"name", q(p.name)},
                       {"fontFamily", q(p.fontFamily)},
                       {"fontPointSize", p.fontPointSize},
                       {"scrollbackLines", static_cast<qint64>(p.scrollbackLines)},
                       {"copyOnSelect", p.copyOnSelect},
                       {"colorScheme", toDb(p.colorScheme)},
                       {"customPalette", q(p.customPalette)},
                       {"cursorShape", toDb(p.cursorShape)},
                       {"cursorBlink", p.cursorBlink},
                       {"bell", toDb(p.bell)},
                       {"terminalType", q(p.terminalType)},
                       {"logAutoStart", p.logAutoStart},
                       {"logFormat", toDb(p.logFormat)},
                       {"logTimestamps", p.logTimestamps},
                       {"logDirectory", q(p.logDirectory)},
                       {"logFileTemplate", q(p.logFileTemplate)},
                       {"linksEnabled", p.linksEnabled},
                       {"highlights", rules}};
}

// A saved-secret step is exported as a reference kind only; the secret itself never leaves the machine.
QJsonArray logonJson(const std::vector<LogonAction>& list) {
    QJsonArray actions;
    for (const auto& a : list) {
        actions.append(QJsonObject{{"expect", q(a.expect)}, {"regex", a.regex}, {"timeoutMs", a.timeoutMs},
                                   {"send", toDb(a.sendKind)}, {"text", a.sendKind == LogonSendKind::Text ? q(a.sendText) : QString()},
                                   {"enter", a.appendEnter}});
    }
    return actions;
}

QJsonObject sessionJson(const SavedSession& s) {
    QJsonObject o{{"name", q(s.name)}, {"protocol", toDb(s.protocol)}, {"description", q(s.description)}, {"favorite", s.favorite},
                  {"enabled", s.enabled}, {"tabColor", toDb(s.tabColor)}};
    if (s.antiIdle != AntiIdle{}) {  // format 5
        o["antiIdle"] = QJsonObject{{"enabled", s.antiIdle.enabled}, {"seconds", s.antiIdle.seconds}, {"text", q(s.antiIdle.text)}};
    }
    if (const SendPacing& p = s.sendPacing; p != SendPacing{}) {  // format 5
        o["sending"] = QJsonObject{{"charDelayMs", p.charDelayMs}, {"lineDelayMs", p.lineDelayMs}, {"prompt", q(p.prompt)},
                                   {"promptRegex", p.promptRegex}, {"promptTimeoutMs", p.promptTimeoutMs}};
    }
    if (s.protocol == Protocol::Ssh) {
        const SshSettings& c = s.ssh;
        QJsonArray env;
        for (const auto& [n, v] : c.environment) env.append(QJsonObject{{"name", q(n)}, {"value", q(v)}});
        const QJsonArray actions = logonJson(c.logonActions);
        QJsonArray forwards;
        for (const auto& r : c.forwards) {
            forwards.append(QJsonObject{{"name", q(r.name)}, {"kind", st::forwarding::toString(r.kind)}, {"bindAddress", q(r.bindAddress)},
                                        {"bindPort", r.bindPort}, {"destHost", q(r.destHost)}, {"destPort", r.destPort},
                                        {"enabled", r.enabled}, {"allowExternalBind", r.allowExternalBind}});
        }
        QJsonArray hops;
        for (const auto& h : c.jumpChain) {
            // savedSessionId and credentialRef are local references and are never exported.
            hops.append(QJsonObject{{"host", q(h.host)}, {"port", h.port}, {"username", q(h.username)}, {"auth", authArray(h.authMethods)}});
        }
        o["ssh"] = QJsonObject{{"host", q(c.host)},
                               {"port", c.port},
                               {"username", q(c.username)},
                               {"auth", toDb(c.auth)},
                               {"privateKeyPath", q(c.privateKeyPath)},
                               {"hostKeyPolicy", toDb(c.hostKeyPolicy)},
                               {"terminalType", q(c.terminalType)},
                               {"connectTimeoutSeconds", c.connectTimeoutSeconds},
                               {"keepaliveEnabled", c.keepaliveEnabled},
                               {"keepaliveIntervalSeconds", c.keepaliveIntervalSeconds},
                               {"keepaliveCountMax", c.keepaliveCountMax},
                               {"sftpStartPath", q(c.sftpStartPath)},
                               {"forwardingAutostart", c.forwardingAutostart},
                               {"reconnectMode", st::ssh::toString(c.reconnectMode)},
                               {"reconnectMaxAttempts", c.reconnectMaxAttempts},
                               {"forwardAgent", c.forwardAgent},
                               {"startupCommand", q(c.startupCommand)},
                               {"environment", env},
                               {"logonActions", actions},
                               {"forwards", forwards},
                               {"jumpChain", hops}};
    } else if (s.protocol == Protocol::Telnet) {
        const TelnetSettings& c = s.telnet;
        o["telnet"] = QJsonObject{{"host", q(c.host)}, {"port", c.port}, {"terminalType", q(c.terminalType)},
                                  {"connectTimeoutSeconds", c.connectTimeoutSeconds}, {"reconnectMode", st::ssh::toString(c.reconnectMode)},
                                  {"reconnectMaxAttempts", c.reconnectMaxAttempts}, {"logonActions", logonJson(c.logonActions)}};
    } else if (s.protocol == Protocol::RawTcp) {
        const RawTcpSettings& c = s.raw;
        o["raw"] = QJsonObject{{"host", q(c.host)}, {"port", c.port}, {"connectTimeoutSeconds", c.connectTimeoutSeconds},
                               {"localEcho", c.localEcho}, {"sendNewline", toDb(c.sendNewline)}, {"receiveLfAsCrLf", c.receiveLfAsCrLf},
                               {"reconnectMode", st::ssh::toString(c.reconnectMode)}, {"reconnectMaxAttempts", c.reconnectMaxAttempts},
                               {"logonActions", logonJson(c.logonActions)}};
    } else if (s.protocol == Protocol::Serial) {
        const SerialSettings& c = s.serial;
        o["serial"] = QJsonObject{{"port", q(c.port)}, {"baudRate", c.baudRate}, {"dataBits", c.dataBits}, {"parity", toDb(c.parity)},
                                  {"stopBits", toDb(c.stopBits)}, {"flowControl", toDb(c.flowControl)}, {"dtr", c.dtr}, {"rts", c.rts},
                                  {"localEcho", c.localEcho}, {"sendNewline", toDb(c.sendNewline)}, {"receiveLfAsCrLf", c.receiveLfAsCrLf},
                                  {"reconnectMode", st::ssh::toString(c.reconnectMode)}, {"reconnectMaxAttempts", c.reconnectMaxAttempts},
                                  {"logonActions", logonJson(c.logonActions)}};
    } else {
        QJsonArray env;
        for (const auto& e : s.local.environment) {
            QJsonObject eo{{"name", q(e.name)}};
            eo["value"] = e.value ? QJsonValue(q(*e.value)) : QJsonValue(QJsonValue::Null);
            env.append(eo);
        }
        o["local"] = QJsonObject{{"shell", toDb(s.local.shell)}, {"executable", q(s.local.executable)},
                                 {"workingDirMode", toDb(s.local.workingDirMode)}, {"workingDirectory", q(s.local.workingDirectory)},
                                 {"environment", env}};
    }
    return o;
}

QJsonObject macroJson(const Macro& m) {
    QJsonArray steps;
    for (const MacroStep& step : m.steps) {
        QJsonObject o{{"kind", toDb(step.kind)}};
        if (!step.text.empty()) o["text"] = q(step.text);
        if (step.kind == MacroStepKind::WaitFor) o["regex"] = step.regex;
        if (step.kind == MacroStepKind::WaitFor || step.kind == MacroStepKind::Pause) o["timeoutMs"] = step.timeoutMs;
        if (step.kind == MacroStepKind::SendText || step.kind == MacroStepKind::SendCredential) o["appendEnter"] = step.appendEnter;
        steps.append(o);
    }
    return QJsonObject{{"name", q(m.name)}, {"description", q(m.description)}, {"steps", steps}};
}

// ------------------------------------------------------------------------------------------------- parsing

struct Bad : std::runtime_error {
    using std::runtime_error::runtime_error;
};

const QJsonObject& object(const QJsonValue& v, const char* what, QJsonObject& storage) {
    if (!v.isObject()) throw Bad(std::string(what) + " must be an object");
    storage = v.toObject();
    return storage;
}
QJsonArray array(const QJsonObject& o, const char* key, std::size_t max) {
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isUndefined() || v.isNull()) return {};
    if (!v.isArray()) throw Bad(std::string(key) + " must be a list");
    QJsonArray a = v.toArray();
    if (static_cast<std::size_t>(a.size()) > max) throw Bad(std::string("too many entries in ") + key);
    return a;
}
std::string str(const QJsonObject& o, const char* key, std::size_t maxLen, bool required = false) {
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isUndefined() || v.isNull()) {
        if (required) throw Bad(std::string("missing ") + key);
        return {};
    }
    if (!v.isString()) throw Bad(std::string(key) + " must be text");
    std::string s = u8(v.toString());
    if (s.size() > maxLen) throw Bad(std::string(key) + " is too long");
    if (s.find('\0') != std::string::npos) throw Bad(std::string(key) + " contains a NUL character");
    return s;
}
bool flag(const QJsonObject& o, const char* key, bool fallback) {
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isUndefined() || v.isNull()) return fallback;
    if (!v.isBool()) throw Bad(std::string(key) + " must be true or false");
    return v.toBool();
}
long long integer(const QJsonObject& o, const char* key, long long lo, long long hi, long long fallback) {
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isUndefined() || v.isNull()) return fallback;
    if (!v.isDouble()) throw Bad(std::string(key) + " must be a number");
    const double d = v.toDouble();
    if (d != static_cast<double>(static_cast<long long>(d)) || d < static_cast<double>(lo) || d > static_cast<double>(hi)) {
        throw Bad(std::string(key) + " is out of range");
    }
    return static_cast<long long>(d);
}
template <class E>
E enumValue(const QJsonObject& o, const char* key, std::optional<E> (*parse)(const std::string&), E fallback) {
    const std::string s = str(o, key, 64);
    if (s.empty()) return fallback;
    const auto v = parse(s);
    if (!v) throw Bad(std::string("unknown value for ") + key + ": " + s);
    return *v;
}

std::vector<st::ssh::AuthMethod> parseAuth(const QJsonArray& a) {
    std::vector<st::ssh::AuthMethod> out;
    for (const QJsonValue& v : a) {
        QJsonObject storage;
        const QJsonObject& o = object(v, "an authentication method", storage);
        const std::string kind = str(o, "kind", 32, true);
        if (kind == "password") out.push_back({st::ssh::AuthMethodKind::Password, {}});
        else if (kind == "keyboard-interactive") out.push_back({st::ssh::AuthMethodKind::KeyboardInteractive, {}});
        else if (kind == "agent") out.push_back({st::ssh::AuthMethodKind::Agent, {}});
        else if (kind == "publickey") out.push_back({st::ssh::AuthMethodKind::PublicKey, str(o, "key", 1024)});
        else throw Bad("unknown authentication method: " + kind);
    }
    return out;
}

TerminalProfile parseProfile(const QJsonObject& o) {
    TerminalProfile p;
    p.name = str(o, "name", 255, true);
    p.fontFamily = str(o, "fontFamily", 128);
    {
        const QJsonValue v = o.value(QLatin1String("fontPointSize"));
        if (v.isDouble()) p.fontPointSize = v.toDouble();
        else if (!v.isUndefined()) throw Bad("fontPointSize must be a number");
    }
    p.scrollbackLines = integer(o, "scrollbackLines", 0, 10000000, p.scrollbackLines);
    p.copyOnSelect = flag(o, "copyOnSelect", p.copyOnSelect);
    p.colorScheme = enumValue<ColorScheme>(o, "colorScheme", &schemeFromDb, p.colorScheme);
    p.customPalette = str(o, "customPalette", 4096);
    p.cursorShape = enumValue<CursorShape>(o, "cursorShape", &cursorShapeFromDb, p.cursorShape);
    p.cursorBlink = flag(o, "cursorBlink", p.cursorBlink);
    p.bell = enumValue<BellMode>(o, "bell", &bellFromDb, p.bell);
    if (const auto t = str(o, "terminalType", 64); !t.empty()) p.terminalType = t;
    p.logAutoStart = flag(o, "logAutoStart", p.logAutoStart);
    p.logFormat = enumValue<LogFormat>(o, "logFormat", &logFormatFromDb, p.logFormat);
    p.logTimestamps = flag(o, "logTimestamps", p.logTimestamps);
    p.logDirectory = str(o, "logDirectory", 1024);
    if (const auto t = str(o, "logFileTemplate", 255); !t.empty()) p.logFileTemplate = t;
    p.linksEnabled = flag(o, "linksEnabled", true);
    for (const QJsonValue& v : array(o, "highlights", kMaxHighlightRules)) {
        QJsonObject storage;
        const QJsonObject& r = object(v, "a highlighting rule", storage);
        HighlightRule rule;
        rule.pattern = str(r, "pattern", 512, true);
        rule.regex = flag(r, "regex", false);
        rule.caseSensitive = flag(r, "caseSensitive", false);
        rule.color = static_cast<std::uint32_t>(integer(r, "color", 0, 0xFFFFFF, 0xFFD700));
        rule.bold = flag(r, "bold", false);
        rule.underline = flag(r, "underline", false);
        rule.enabled = flag(r, "enabled", true);
        p.highlights.push_back(std::move(rule));
    }
    return p;
}

std::vector<LogonAction> parseLogon(const QJsonObject& c) {
    std::vector<LogonAction> out;
    for (const QJsonValue& v : array(c, "logonActions", kMaxLogonActions)) {
        QJsonObject as;
        const QJsonObject& a = object(v, "a logon action", as);
        LogonAction action;
        action.expect = str(a, "expect", 512);
        action.regex = flag(a, "regex", false);
        action.timeoutMs = static_cast<int>(integer(a, "timeoutMs", 100, 600000, 10000));
        action.sendKind = enumValue<LogonSendKind>(a, "send", &logonSendFromDb, LogonSendKind::Text);
        action.sendText = action.sendKind == LogonSendKind::Text ? str(a, "text", 1024) : std::string();
        action.appendEnter = flag(a, "enter", true);
        out.push_back(std::move(action));
    }
    return out;
}

st::ssh::ReconnectMode parseReconnectMode(const QJsonObject& c, st::ssh::ReconnectMode fallback) {
    const std::string m = str(c, "reconnectMode", 16);
    if (m.empty()) return fallback;
    const auto mode = st::ssh::reconnectModeFromString(m);
    if (!mode) throw Bad("unknown reconnect mode: " + m);
    return *mode;
}

SavedSession parseSession(const QJsonObject& o, std::vector<std::string>& notes) {
    SavedSession s;
    s.name = str(o, "name", 255, true);
    s.protocol = enumValue<Protocol>(o, "protocol", &protocolFromDb, Protocol::Ssh);
    s.description = str(o, "description", 4096);
    s.favorite = flag(o, "favorite", false);
    s.tabColor = enumValue<TabColor>(o, "tabColor", &tabColorFromDb, TabColor::None);  // format 4
    s.enabled = flag(o, "enabled", true);
    if (o.contains(QLatin1String("antiIdle"))) {  // format 5
        QJsonObject storage;
        const QJsonObject& c = object(o.value(QLatin1String("antiIdle")), "antiIdle", storage);
        s.antiIdle.seconds = static_cast<int>(integer(c, "seconds", AntiIdle::kMinSeconds, AntiIdle::kMaxSeconds, 120));
        s.antiIdle.text = str(c, "text", AntiIdle::kMaxTextBytes);
        // A file from elsewhere does not make a session type by itself.
        if (flag(c, "enabled", false)) {
            notes.push_back("\"" + s.name + "\": sending \"" + s.antiIdle.text + "\" against being logged out was switched off (enable it again in the session editor)");
        }
    }
    if (o.contains(QLatin1String("sending"))) {  // format 5
        QJsonObject storage;
        const QJsonObject& c = object(o.value(QLatin1String("sending")), "sending", storage);
        SendPacing& p = s.sendPacing;
        p.charDelayMs = static_cast<int>(integer(c, "charDelayMs", 0, SendPacing::kMaxCharDelayMs, 0));
        p.lineDelayMs = static_cast<int>(integer(c, "lineDelayMs", 0, SendPacing::kMaxLineDelayMs, 0));
        p.prompt = str(c, "prompt", SendPacing::kMaxPromptBytes);
        p.promptRegex = flag(c, "promptRegex", false);
        p.promptTimeoutMs = static_cast<int>(integer(c, "promptTimeoutMs", SendPacing::kMinPromptTimeoutMs, SendPacing::kMaxPromptTimeoutMs, 10000));
    }
    if (s.protocol == Protocol::Ssh) {
        QJsonObject storage;
        const QJsonObject& c = object(o.value(QLatin1String("ssh")), "ssh", storage);
        SshSettings& x = s.ssh;
        x.host = str(c, "host", 255, true);
        x.port = static_cast<int>(integer(c, "port", 1, 65535, 22));
        x.username = str(c, "username", 255);
        x.auth = enumValue<SshAuthMethod>(c, "auth", &authFromDb, x.auth);
        x.privateKeyPath = str(c, "privateKeyPath", 1024);
        x.hostKeyPolicy = enumValue<KnownHostPolicy>(c, "hostKeyPolicy", &policyFromDb, x.hostKeyPolicy);
        if (const auto t = str(c, "terminalType", 64); !t.empty()) x.terminalType = t;
        x.connectTimeoutSeconds = static_cast<int>(integer(c, "connectTimeoutSeconds", 1, 3600, x.connectTimeoutSeconds));
        x.keepaliveEnabled = flag(c, "keepaliveEnabled", x.keepaliveEnabled);
        x.keepaliveIntervalSeconds = static_cast<int>(integer(c, "keepaliveIntervalSeconds", 1, 86400, x.keepaliveIntervalSeconds));
        x.keepaliveCountMax = static_cast<int>(integer(c, "keepaliveCountMax", 1, 100, x.keepaliveCountMax));
        x.sftpStartPath = str(c, "sftpStartPath", 4096);
        x.forwardingAutostart = flag(c, "forwardingAutostart", false);
        x.reconnectMode = parseReconnectMode(c, x.reconnectMode);
        x.reconnectMaxAttempts = static_cast<int>(integer(c, "reconnectMaxAttempts", 1, 100, x.reconnectMaxAttempts));
        if (flag(c, "forwardAgent", false)) {
            notes.push_back("\"" + s.name + "\": agent forwarding was switched off (enable it again in the session editor)");
        }
        x.forwardAgent = false;  // never enabled by an import
        x.startupCommand = str(c, "startupCommand", 4096);
        for (const QJsonValue& v : array(c, "environment", 64)) {
            QJsonObject es;
            const QJsonObject& e = object(v, "an environment variable", es);
            x.environment.emplace_back(str(e, "name", 255, true), str(e, "value", 4096));
        }
        x.logonActions = parseLogon(c);
        bool disabledRules = false;
        for (const QJsonValue& v : array(c, "forwards", 64)) {
            QJsonObject rs;
            const QJsonObject& r = object(v, "a forwarding rule", rs);
            st::forwarding::ForwardRule rule;
            rule.name = str(r, "name", 255);
            const std::string kind = str(r, "kind", 16, true);
            const auto k = st::forwarding::forwardKindFromString(kind);
            if (!k) throw Bad("unknown forwarding kind: " + kind);
            rule.kind = *k;
            if (const auto b = str(r, "bindAddress", 255); !b.empty()) rule.bindAddress = b;
            rule.bindPort = static_cast<std::uint16_t>(integer(r, "bindPort", 0, 65535, 0));
            rule.destHost = str(r, "destHost", 255);
            rule.destPort = static_cast<std::uint16_t>(integer(r, "destPort", 0, 65535, 0));
            rule.allowExternalBind = flag(r, "allowExternalBind", false);
            disabledRules = disabledRules || flag(r, "enabled", true);
            rule.enabled = false;  // imported rules start disabled
            x.forwards.push_back(std::move(rule));
        }
        if (disabledRules || x.forwardingAutostart) {
            notes.push_back("\"" + s.name + "\": forwarding rules were imported disabled");
        }
        x.forwardingAutostart = false;
        for (const QJsonValue& v : array(c, "jumpChain", st::ssh::kMaxJumpHops)) {
            QJsonObject hs;
            const QJsonObject& h = object(v, "a jump host", hs);
            st::ssh::JumpHop hop;
            hop.host = str(h, "host", 255, true);
            hop.port = static_cast<std::uint16_t>(integer(h, "port", 1, 65535, 22));
            hop.username = str(h, "username", 255);
            hop.authMethods = parseAuth(array(h, "auth", 8));
            x.jumpChain.push_back(std::move(hop));
        }
    } else if (s.protocol == Protocol::Telnet) {
        QJsonObject storage;
        const QJsonObject& c = object(o.value(QLatin1String("telnet")), "telnet", storage);
        TelnetSettings& x = s.telnet;
        x.host = str(c, "host", 255, true);
        x.port = static_cast<int>(integer(c, "port", 1, 65535, 23));
        if (const auto t = str(c, "terminalType", 64); !t.empty()) x.terminalType = t;
        x.connectTimeoutSeconds = static_cast<int>(integer(c, "connectTimeoutSeconds", 1, 600, x.connectTimeoutSeconds));
        x.reconnectMode = parseReconnectMode(c, x.reconnectMode);
        x.reconnectMaxAttempts = static_cast<int>(integer(c, "reconnectMaxAttempts", 1, 100, x.reconnectMaxAttempts));
        x.logonActions = parseLogon(c);
    } else if (s.protocol == Protocol::RawTcp) {
        QJsonObject storage;
        const QJsonObject& c = object(o.value(QLatin1String("raw")), "raw", storage);
        RawTcpSettings& x = s.raw;
        x.host = str(c, "host", 255, true);
        x.port = static_cast<int>(integer(c, "port", 1, 65535, 0));
        x.connectTimeoutSeconds = static_cast<int>(integer(c, "connectTimeoutSeconds", 1, 600, x.connectTimeoutSeconds));
        x.localEcho = flag(c, "localEcho", x.localEcho);
        x.sendNewline = enumValue<NewlineMode>(c, "sendNewline", &newlineFromDb, x.sendNewline);
        x.receiveLfAsCrLf = flag(c, "receiveLfAsCrLf", x.receiveLfAsCrLf);
        x.reconnectMode = parseReconnectMode(c, x.reconnectMode);
        x.reconnectMaxAttempts = static_cast<int>(integer(c, "reconnectMaxAttempts", 1, 100, x.reconnectMaxAttempts));
        x.logonActions = parseLogon(c);
    } else if (s.protocol == Protocol::Serial) {
        QJsonObject storage;
        const QJsonObject& c = object(o.value(QLatin1String("serial")), "serial", storage);
        SerialSettings& x = s.serial;
        x.port = str(c, "port", 64, true);
        x.baudRate = static_cast<int>(integer(c, "baudRate", 50, 4000000, x.baudRate));
        x.dataBits = static_cast<int>(integer(c, "dataBits", 5, 8, x.dataBits));
        x.parity = enumValue<SerialParity>(c, "parity", &parityFromDb, x.parity);
        x.stopBits = enumValue<SerialStopBits>(c, "stopBits", &stopBitsFromDb, x.stopBits);
        x.flowControl = enumValue<SerialFlowControl>(c, "flowControl", &flowControlFromDb, x.flowControl);
        x.dtr = flag(c, "dtr", x.dtr);
        x.rts = flag(c, "rts", x.rts);
        x.localEcho = flag(c, "localEcho", x.localEcho);
        x.sendNewline = enumValue<NewlineMode>(c, "sendNewline", &newlineFromDb, x.sendNewline);
        x.receiveLfAsCrLf = flag(c, "receiveLfAsCrLf", x.receiveLfAsCrLf);
        x.reconnectMode = parseReconnectMode(c, x.reconnectMode);
        x.reconnectMaxAttempts = static_cast<int>(integer(c, "reconnectMaxAttempts", 1, 100, x.reconnectMaxAttempts));
        x.logonActions = parseLogon(c);
    } else {
        QJsonObject storage;
        const QJsonObject& l = object(o.value(QLatin1String("local")), "local", storage);
        s.local.shell = enumValue<LocalShellKind>(l, "shell", &shellKindFromDb, s.local.shell);
        s.local.executable = str(l, "executable", 1024);
        s.local.workingDirMode = enumValue<WorkingDirMode>(l, "workingDirMode", &workingDirFromDb, s.local.workingDirMode);
        s.local.workingDirectory = str(l, "workingDirectory", 1024);
        for (const QJsonValue& v : array(l, "environment", 256)) {
            QJsonObject es;
            const QJsonObject& e = object(v, "an environment variable", es);
            EnvironmentEntry entry;
            entry.name = str(e, "name", 255, true);
            const QJsonValue value = e.value(QLatin1String("value"));
            if (value.isString()) entry.value = str(e, "value", 32767);
            else if (!value.isNull() && !value.isUndefined()) throw Bad("an environment value must be text or null");
            s.local.environment.push_back(std::move(entry));
        }
    }
    return s;
}

}  // namespace

// ----------------------------------------------------------------------------------------------- export

Macro parseMacro(const QJsonObject& o) {
    Macro m;
    m.name = str(o, "name", 255, true);
    m.description = str(o, "description", 1024);
    for (const QJsonValue& v : array(o, "steps", kMaxMacroSteps)) {
        QJsonObject storage;
        const QJsonObject& so = object(v, "a macro step", storage);
        MacroStep step;
        step.kind = enumValue<MacroStepKind>(so, "kind", macroStepFromDb, MacroStepKind::SendText);
        if (so.contains(QLatin1String("kind")) == false) throw Bad("a macro step has no kind");
        step.text = str(so, "text", kMaxMacroText);
        step.regex = flag(so, "regex", false);
        step.timeoutMs = static_cast<int>(integer(so, "timeoutMs", 0, 600000, step.kind == MacroStepKind::Pause ? 1000 : 10000));
        step.appendEnter = flag(so, "appendEnter", false);
        // A credential step is a reference to the importing machine's saved secret: text in it is refused, not kept.
        if (step.kind == MacroStepKind::SendCredential && !step.text.empty()) throw Bad("macro \"" + m.name + "\": a credential step carries text");
        m.steps.push_back(std::move(step));
    }
    return m;
}

// What a macro sends, step by step, for the preview of an import.
std::string describeMacro(const Macro& m) {
    std::string out;
    for (const MacroStep& s : m.steps) {
        switch (s.kind) {
            case MacroStepKind::SendText: out += "Send" + std::string(s.appendEnter ? " (and Enter): " : ": ") + s.text; break;
            case MacroStepKind::SendKey: out += "Key: " + s.text; break;
            case MacroStepKind::WaitFor: out += "Wait for" + std::string(s.regex ? " (regular expression): " : ": ") + s.text; break;
            case MacroStepKind::Pause: out += "Pause " + std::to_string(s.timeoutMs) + " ms"; break;
            case MacroStepKind::SendCredential: out += "Send the saved password of the session"; break;
            case MacroStepKind::Stop: out += "Stop"; break;
        }
        out += '\n';
    }
    return out;
}

QByteArray exportSessions(SessionManager& manager, const std::vector<Id>& sessionIds) {
    const auto sessions = manager.listSessions();
    const auto folders = manager.listFolders();
    const auto profiles = manager.listProfiles();
    if (!sessions.ok() || !folders.ok() || !profiles.ok()) return {};
    std::set<Id> wanted(sessionIds.begin(), sessionIds.end());
    std::map<Id, const Folder*> folderById;
    for (const auto& f : folders.value()) folderById[f.id] = &f;
    std::map<Id, const TerminalProfile*> profileById;
    for (const auto& p : profiles.value()) profileById[p.id] = &p;

    std::set<Id> usedFolders;
    std::set<Id> usedProfiles;
    QJsonArray sessionArray;
    for (const auto& s : sessions.value()) {
        if (!wanted.empty() && !wanted.count(s.id)) continue;
        QJsonObject o = sessionJson(s);
        o["key"] = q(s.id);  // file-local identity for the session's buttons (an id, nothing secret)
        if (s.folderId) {
            o["folder"] = q(*s.folderId);
            for (auto f = folderById.find(*s.folderId); f != folderById.end() && !usedFolders.count(f->first);
                 f = f->second->parentId ? folderById.find(*f->second->parentId) : folderById.end()) {
                usedFolders.insert(f->first);
            }
        }
        if (s.profileId && profileById.count(*s.profileId)) {
            o["profile"] = q(profileById[*s.profileId]->name);
            usedProfiles.insert(*s.profileId);
        }
        if (s.credentialSetId) {
            if (const auto set = manager.getCredentialSet(*s.credentialSetId); set.ok()) o["credentialSet"] = q(set.value().name);  // the name, nothing else
        }
        sessionArray.append(o);
    }
    QJsonArray folderArray;
    for (const auto& f : folders.value()) {
        if (!wanted.empty() && !usedFolders.count(f.id)) continue;
        QJsonObject o{{"key", q(f.id)}, {"name", q(f.name)}};
        if (f.parentId) o["parent"] = q(*f.parentId);
        folderArray.append(o);
    }
    QJsonArray profileArray;
    for (const auto& p : profiles.value()) {
        if (!wanted.empty() && !usedProfiles.count(p.id)) continue;
        profileArray.append(profileJson(p));
    }
    // Buttons: global ones in a full export; per-session ones when their session is exported. Macros: all in a full
    // export, else those the exported buttons run.
    std::set<Id> exportedSessions;
    for (const auto& s : sessions.value()) {
        if (wanted.empty() || wanted.count(s.id)) exportedSessions.insert(s.id);
    }
    const auto macros = manager.listMacros();
    const auto buttons = manager.listButtons();
    std::map<Id, const Macro*> macroById;
    if (macros.ok()) {
        for (const auto& m : macros.value()) macroById[m.id] = &m;
    }
    std::set<Id> usedMacros;
    QJsonArray commandFolderArray;
    std::map<Id, std::string> commandFolderById;
    if (const auto list = manager.listCommandFolders(); list.ok()) {
        for (const auto& f : list.value()) commandFolderById[f.id] = f.name;
    }
    std::set<Id> usedCommandFolders;
    QJsonArray buttonArray;
    if (buttons.ok()) {
        for (const auto& b : buttons.value()) {
            if (b.sessionId ? !exportedSessions.count(*b.sessionId) : !wanted.empty()) continue;
            QJsonObject o{{"label", q(b.label)}, {"action", toDb(b.action)}};
            if (b.sessionId) o["session"] = q(*b.sessionId);
            if (b.action == ButtonAction::RunMacro) {
                if (!b.macroId || !macroById.count(*b.macroId)) continue;
                o["macro"] = q(macroById[*b.macroId]->name);
                usedMacros.insert(*b.macroId);
            } else {
                o["text"] = q(b.sendText);
                o["appendEnter"] = b.appendEnter;
            }
            o["target"] = toDb(b.target);  // format 5
            o["folder"] = q(commandFolderById[b.folderId]);
            usedCommandFolders.insert(b.folderId);
            buttonArray.append(o);
        }
    }
    if (const auto list = manager.listCommandFolders(); list.ok()) {
        for (const auto& f : list.value()) {
            if (wanted.empty() || usedCommandFolders.count(f.id)) commandFolderArray.append(q(f.name));
        }
    }
    QJsonArray macroArray;
    if (macros.ok()) {
        for (const auto& m : macros.value()) {
            if (!wanted.empty() && !usedMacros.count(m.id)) continue;
            macroArray.append(macroJson(m));
        }
    }
    const QJsonObject root{{"format", kExportFormat},
                           {"version", kExportVersion},
                           {"exported", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                           {"note", "No passwords, passphrases or credential references are included."},
                           {"folders", folderArray},
                           {"profiles", profileArray},
                           {"sessions", sessionArray},
                           {"macros", macroArray},
                           {"commandFolders", commandFolderArray},
                           {"buttons", buttonArray}};
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

// --------------------------------------------------------------------------------------- default session

namespace {
// parseSession() insists on a host, a template usually has none: this stands for "empty" in the stored text.
constexpr const char* kNoHost = "template.invalid";
}  // namespace

std::string sessionTemplateJson(const SavedSession& values) {
    QJsonObject root{{"format", "securet-session-template"}, {"version", kExportVersion}};
    for (const Protocol p : {Protocol::Ssh, Protocol::Telnet, Protocol::RawTcp, Protocol::Serial, Protocol::LocalShell}) {
        SavedSession s = values;
        s.protocol = p;
        s.name = "template";
        s.ssh.forwards.clear();  // rules and hops belong to one connection
        s.ssh.jumpChain.clear();
        for (std::string* host : {&s.ssh.host, &s.telnet.host, &s.raw.host}) {
            if (host->empty()) *host = kNoHost;
        }
        if (s.raw.port == 0) s.raw.port = 1;
        if (s.serial.port.empty()) s.serial.port = "COM1";
        root[toDb(p)] = sessionJson(s);
    }
    if (values.profileId) root["profileId"] = q(*values.profileId);
    if (values.credentialSetId) root["credentialSetId"] = q(*values.credentialSetId);
    root["noRawPort"] = values.raw.port == 0;
    root["noSerialPort"] = values.serial.port.empty();
    return QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();
}

std::optional<SavedSession> parseSessionTemplate(const std::string& json, std::string* error) {
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(json.data(), static_cast<qsizetype>(json.size())));
    try {
        const QJsonObject root = doc.object();
        if (str(root, "format", 64) != "securet-session-template") throw Bad("not a session template");
        std::vector<std::string> notes;
        SavedSession out;
        for (const Protocol p : {Protocol::Ssh, Protocol::Telnet, Protocol::RawTcp, Protocol::Serial, Protocol::LocalShell}) {
            QJsonObject storage;
            SavedSession s = parseSession(object(root.value(QLatin1String(toDb(p))), toDb(p), storage), notes);
            if (p == Protocol::Ssh) {
                const bool agent = flag(storage.value(QLatin1String("ssh")).toObject(), "forwardAgent", false);
                out = s;  // with the settings all protocols share
                out.ssh.forwardAgent = agent;  // an import switches it off; these are the user's own values
            } else if (p == Protocol::Telnet) {
                out.telnet = s.telnet;
            } else if (p == Protocol::RawTcp) {
                out.raw = s.raw;
            } else if (p == Protocol::Serial) {
                out.serial = s.serial;
            } else {
                out.local = s.local;
            }
        }
        for (std::string* host : {&out.ssh.host, &out.telnet.host, &out.raw.host}) {
            if (*host == kNoHost) host->clear();
        }
        if (flag(root, "noRawPort", false)) out.raw.port = 0;
        if (flag(root, "noSerialPort", false)) out.serial.port.clear();
        out.name.clear();
        if (const auto id = str(root, "profileId", 64); isValidId(id)) out.profileId = id;
        if (const auto id = str(root, "credentialSetId", 64); isValidId(id)) out.credentialSetId = id;
        return out;
    } catch (const Bad& e) {
        if (error != nullptr) *error = e.what();
        return std::nullopt;
    }
}

// ------------------------------------------------------------------------------------------------ parse

ParseResult parseExport(const QByteArray& json) {
    ParseResult out;
    if (static_cast<std::size_t>(json.size()) > kMaxImportBytes) {
        out.error = "the file is larger than 16 MB";
        return out;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        out.error = "not a SecureTerminal export (invalid JSON: " + u8(err.errorString()) + ")";
        return out;
    }
    try {
        const QJsonObject root = doc.object();
        if (str(root, "format", 64) != kExportFormat) throw Bad("not a SecureTerminal session export");
        const long long version = integer(root, "version", 0, 1000000, 0);
        if (version < kOldestImportVersion || version > kExportVersion) {
            throw Bad(version > kExportVersion ? "the file was written by a newer version (format " + std::to_string(version) + ")"
                                               : "unsupported format version " + std::to_string(version));
        }
        ImportBundle b;
        std::set<std::string> keys;
        for (const QJsonValue& v : array(root, "folders", kMaxFolders)) {
            QJsonObject storage;
            const QJsonObject& f = object(v, "a folder", storage);
            ImportBundle::FolderEntry e;
            e.key = str(f, "key", 64, true);
            e.name = str(f, "name", 255, true);
            if (const auto p = str(f, "parent", 64); !p.empty()) e.parent = p;
            if (!keys.insert(e.key).second) throw Bad("duplicate folder key");
            b.folders.push_back(std::move(e));
        }
        for (const auto& f : b.folders) {
            if (f.parent && !keys.count(*f.parent)) throw Bad("a folder refers to a missing parent");
            // Cycle check: walking up must end within the folder count.
            std::optional<std::string> cur = f.parent;
            for (std::size_t steps = 0; cur; ++steps) {
                if (steps > b.folders.size()) throw Bad("the folder tree has a cycle");
                const auto it = std::find_if(b.folders.begin(), b.folders.end(), [&](const auto& x) { return x.key == *cur; });
                cur = it->parent;
            }
        }
        std::set<std::string> profileNames;
        std::set<std::string> sessionKeys;
        for (const QJsonValue& v : array(root, "profiles", kMaxProfiles)) {
            QJsonObject storage;
            TerminalProfile p = parseProfile(object(v, "a profile", storage));
            if (!profileNames.insert(lowerAscii(p.name)).second) throw Bad("duplicate profile name: " + p.name);
            b.profiles.push_back(std::move(p));
        }
        for (const QJsonValue& v : array(root, "sessions", kMaxSessions)) {
            QJsonObject storage;
            const QJsonObject& o = object(v, "a session", storage);
            ImportBundle::SessionEntry e;
            e.session = parseSession(o, b.notes);
            if (const auto f = str(o, "folder", 64); !f.empty()) {
                if (!keys.count(f)) throw Bad("session \"" + e.session.name + "\" refers to a missing folder");
                e.folderKey = f;
            }
            if (const auto p = str(o, "profile", 255); !p.empty()) e.profileName = p;
            if (const auto c = str(o, "credentialSet", 255); !c.empty()) e.credentialSetName = c;
            if (const auto k = str(o, "key", 64); !k.empty()) {
                if (!sessionKeys.insert(k).second) throw Bad("duplicate session key");
                e.key = k;
            }
            b.sessions.push_back(std::move(e));
        }
        std::set<std::string> macroNames;
        for (const QJsonValue& v : array(root, "macros", kMaxMacros)) {
            QJsonObject storage;
            Macro m = parseMacro(object(v, "a macro", storage));
            if (!macroNames.insert(lowerAscii(m.name)).second) throw Bad("duplicate macro name: " + m.name);
            b.macros.push_back(std::move(m));
        }
        for (const QJsonValue& v : array(root, "commandFolders", kMaxCommandFolders)) {
            if (!v.isString()) throw Bad("a command folder is not a text");
            const std::string name = trimmed(u8(v.toString()));
            if (name.empty() || name.size() > kMaxCommandName || hasControl(name)) throw Bad("a command folder has no usable name");
            b.commandFolders.push_back(name);
        }
        int reduced = 0;
        for (const QJsonValue& v : array(root, "buttons", kMaxButtons)) {
            QJsonObject storage;
            const QJsonObject& o = object(v, "a button", storage);
            ImportBundle::ButtonEntry e;
            e.button.label = str(o, "label", kMaxCommandName, true);
            e.folderName = trimmed(str(o, "folder", kMaxCommandName));
            if (hasControl(e.folderName)) throw Bad("button \"" + e.button.label + "\": its folder has no usable name");
            // An imported command never reaches several panes with one click: the user picks them the first time.
            e.button.target = enumValue<CommandTarget>(o, "target", commandTargetFromDb, CommandTarget::Active);
            if (e.button.target == CommandTarget::Window || e.button.target == CommandTarget::AllWindows) {
                e.button.target = CommandTarget::Choose;
                ++reduced;
            }
            e.button.action = enumValue<ButtonAction>(o, "action", buttonActionFromDb, ButtonAction::SendText);
            if (const auto k = str(o, "session", 64); !k.empty()) {
                if (!sessionKeys.count(k)) throw Bad("button \"" + e.button.label + "\" refers to a missing session");
                e.sessionKey = k;
            }
            if (e.button.action == ButtonAction::RunMacro) {
                e.macroName = str(o, "macro", 255, true);
            } else {
                e.button.sendText = str(o, "text", kMaxMacroText, true);
                e.button.appendEnter = flag(o, "appendEnter", false);
            }
            b.buttons.push_back(std::move(e));
        }
        if (!b.macros.empty() || !b.buttons.empty()) {
            b.notes.push_back("Macros and commands send text to a terminal when you run them. Nothing runs now; select one below to see what it sends.");
        }
        if (reduced > 0) b.notes.push_back(std::to_string(reduced) + " command(s) went to a whole window or to all windows. Here they ask for the panes.");
        out.bundle = std::move(b);
    } catch (const Bad& e) {
        out.error = e.what();
    }
    return out;
}

// ------------------------------------------------------------------------------------------------- plan

int ImportPlan::count(Status s) const {
    return static_cast<int>(std::count_if(items.begin(), items.end(), [s](const Item& i) { return i.status == s; }));
}

namespace {

// "A/B/C" paths of the existing folders and of the bundle's folders.
std::map<Id, std::string> existingFolderPaths(const std::vector<Folder>& folders) {
    std::map<Id, const Folder*> byId;
    for (const auto& f : folders) byId[f.id] = &f;
    std::map<Id, std::string> out;
    for (const auto& f : folders) {
        std::string path = lowerAscii(f.name);
        int guard = 0;
        for (auto p = f.parentId; p && byId.count(*p) && guard < 1000; p = byId[*p]->parentId, ++guard) {
            path = lowerAscii(byId[*p]->name) + "/" + path;
        }
        out[f.id] = path;
    }
    return out;
}

std::string bundleFolderPath(const ImportBundle& b, const std::string& key, bool lower = true) {
    std::string path;
    std::optional<std::string> cur = key;
    while (cur) {
        const auto it = std::find_if(b.folders.begin(), b.folders.end(), [&](const auto& f) { return f.key == *cur; });
        if (it == b.folders.end()) break;
        path = (lower ? lowerAscii(it->name) : it->name) + (path.empty() ? "" : "/" + path);
        cur = it->parent;
    }
    return path;
}

}  // namespace

ImportPlan planImport(SessionManager& manager, const ImportBundle& bundle) {
    ImportPlan plan;
    const auto folders = manager.listFolders();
    const auto profiles = manager.listProfiles();
    const auto sessions = manager.listSessions();
    std::set<std::string> folderPaths;
    std::map<std::string, Id> folderIdByPath;
    if (folders.ok()) {
        for (const auto& [id, path] : existingFolderPaths(folders.value())) {
            folderPaths.insert(path);
            folderIdByPath[path] = id;
        }
    }
    for (std::size_t i = 0; i < bundle.folders.size(); ++i) {
        ImportPlan::Item item;
        item.kind = ImportPlan::Kind::Folder;
        item.index = i;
        item.displayName = bundleFolderPath(bundle, bundle.folders[i].key, false);
        if (const auto issues = validateFolderName(bundle.folders[i].name); !issues.empty()) {
            item.status = ImportPlan::Status::Invalid;
            item.action = ImportPlan::Action::Skip;
            item.problem = issues.front().message;
        } else if (folderPaths.count(bundleFolderPath(bundle, bundle.folders[i].key))) {
            item.status = ImportPlan::Status::Existing;  // merged into the existing folder, nothing is changed
            item.action = ImportPlan::Action::Skip;
        }
        plan.items.push_back(std::move(item));
    }
    std::map<std::string, const TerminalProfile*> profileByName;
    if (profiles.ok()) {
        for (const auto& p : profiles.value()) profileByName[lowerAscii(p.name)] = &p;
    }
    for (std::size_t i = 0; i < bundle.profiles.size(); ++i) {
        ImportPlan::Item item;
        item.kind = ImportPlan::Kind::Profile;
        item.index = i;
        item.displayName = bundle.profiles[i].name;
        if (const auto issues = validate(bundle.profiles[i]); std::any_of(issues.begin(), issues.end(), [](const Issue& x) { return x.severity == Issue::Severity::Error; })) {
            item.status = ImportPlan::Status::Invalid;
            item.action = ImportPlan::Action::Skip;
            item.problem = issues.front().message;
        } else if (const auto it = profileByName.find(lowerAscii(bundle.profiles[i].name));
                   it != profileByName.end() && profileJson(*it->second) == profileJson(bundle.profiles[i])) {
            item.status = ImportPlan::Status::Existing;  // the same settings are already there: nothing to do
            item.action = ImportPlan::Action::Skip;
        } else if (it != profileByName.end()) {
            item.status = ImportPlan::Status::Conflict;
            item.action = ImportPlan::Action::Skip;  // sessions then use the existing profile of that name
            item.problem = "a profile with this name exists";
        }
        plan.items.push_back(std::move(item));
    }
    // Existing session names per folder path ("" = root).
    std::set<std::pair<std::string, std::string>> taken;
    if (sessions.ok() && folders.ok()) {
        const auto paths = existingFolderPaths(folders.value());
        for (const auto& s : sessions.value()) {
            const std::string path = s.folderId && paths.count(*s.folderId) ? paths.at(*s.folderId) : std::string();
            taken.emplace(path, lowerAscii(s.name));
        }
    }
    std::map<std::string, Id> setByName;
    if (const auto sets = manager.listCredentialSets(); sets.ok()) {
        for (const auto& set : sets.value()) setByName[lowerAscii(set.name)] = set.id;
    }
    for (std::size_t i = 0; i < bundle.sessions.size(); ++i) {
        const auto& e = bundle.sessions[i];
        ImportPlan::Item item;
        item.kind = ImportPlan::Kind::Session;
        item.index = i;
        const std::string path = e.folderKey ? bundleFolderPath(bundle, *e.folderKey) : std::string();
        item.displayName = (e.folderKey ? bundleFolderPath(bundle, *e.folderKey, false) + "/" : std::string()) + e.session.name;
        SavedSession checked = e.session;
        bool setMissing = false;
        if (e.credentialSetName) {
            const auto it = setByName.find(lowerAscii(*e.credentialSetName));
            if (it != setByName.end()) checked.credentialSetId = it->second;
            else setMissing = true;
        }
        const auto issues = validate(checked);
        const auto error = std::find_if(issues.begin(), issues.end(), [](const Issue& x) { return x.severity == Issue::Severity::Error; });
        if (error != issues.end()) {
            item.status = ImportPlan::Status::Invalid;
            item.action = ImportPlan::Action::Skip;
            item.problem = error->message;
            if (setMissing) item.problem += " (its credential set \"" + *e.credentialSetName + "\" does not exist here)";
        } else if (taken.count({path, lowerAscii(e.session.name)})) {
            item.status = ImportPlan::Status::Conflict;
            item.action = ImportPlan::Action::Skip;
            item.problem = "a session with this name exists in this folder";
        }
        plan.items.push_back(std::move(item));
    }
    // Macros: by name. The same steps already there: Existing; another macro of that name: Conflict (skipped by default;
    // buttons then run the existing macro of that name).
    std::map<std::string, const Macro*> macroByName;
    const auto macros = manager.listMacros();
    if (macros.ok()) {
        for (const auto& m : macros.value()) macroByName[lowerAscii(m.name)] = &m;
    }
    for (std::size_t i = 0; i < bundle.macros.size(); ++i) {
        const Macro& m = bundle.macros[i];
        ImportPlan::Item item;
        item.kind = ImportPlan::Kind::Macro;
        item.index = i;
        item.displayName = m.name;
        item.detail = describeMacro(m);
        const auto issues = validate(m);
        const auto error = std::find_if(issues.begin(), issues.end(), [](const Issue& x) { return x.severity == Issue::Severity::Error; });
        if (error != issues.end()) {
            item.status = ImportPlan::Status::Invalid;
            item.action = ImportPlan::Action::Skip;
            item.problem = error->message;
        } else if (const auto it = macroByName.find(lowerAscii(m.name)); it != macroByName.end() && it->second->steps == m.steps) {
            item.status = ImportPlan::Status::Existing;
            item.action = ImportPlan::Action::Skip;
        } else if (it != macroByName.end()) {
            item.status = ImportPlan::Status::Conflict;
            item.action = ImportPlan::Action::Skip;
            item.problem = "a macro with this name exists";
        }
        plan.items.push_back(std::move(item));
    }
    std::set<std::string> fileMacros;
    for (const auto& m : bundle.macros) fileMacros.insert(lowerAscii(m.name));
    // An identical global button is already there (importing the same file twice adds nothing).
    std::map<Id, std::string> macroNameById;
    if (macros.ok()) {
        for (const auto& m : macros.value()) macroNameById[m.id] = lowerAscii(m.name);
    }
    const auto existingButtons = manager.listButtons();
    auto sameGlobalButton = [&](const ImportBundle::ButtonEntry& e) {
        if (e.sessionKey || !existingButtons.ok()) return false;
        return std::any_of(existingButtons.value().begin(), existingButtons.value().end(), [&](const MacroButton& b) {
            if (b.sessionId || b.label != e.button.label || b.action != e.button.action) return false;
            if (b.action == ButtonAction::SendText) return b.sendText == e.button.sendText && b.appendEnter == e.button.appendEnter;
            return b.macroId && e.macroName && macroNameById.count(*b.macroId) && macroNameById[*b.macroId] == lowerAscii(*e.macroName);
        });
    };
    for (std::size_t i = 0; i < bundle.buttons.size(); ++i) {
        const auto& e = bundle.buttons[i];
        ImportPlan::Item item;
        item.kind = ImportPlan::Kind::Button;
        item.index = i;
        item.displayName = (e.folderName.empty() ? std::string() : e.folderName + "/") + e.button.label + (e.sessionKey ? " (session button)" : " (global button)");
        if (e.macroName) {
            const auto it = std::find_if(bundle.macros.begin(), bundle.macros.end(), [&](const Macro& m) { return lowerAscii(m.name) == lowerAscii(*e.macroName); });
            item.detail = "Runs the macro \"" + *e.macroName + "\"" + (it != bundle.macros.end() ? ":\n" + describeMacro(*it) : " that is already here.");
        } else {
            item.detail = "Sends" + std::string(e.button.appendEnter ? " (and Enter)" : "") + ":\n" + e.button.sendText;
        }
        item.detail += e.button.target == CommandTarget::Active ? "\nTo the active pane." : "\nTo panes you choose each time.";
        MacroButton probe = e.button;
        if (e.macroName) probe.macroId = newId();  // a placeholder: the reference is resolved by name when applied
        const auto issues = validate(probe);
        const auto error = std::find_if(issues.begin(), issues.end(), [](const Issue& x) { return x.severity == Issue::Severity::Error; });
        if (error != issues.end()) {
            item.status = ImportPlan::Status::Invalid;
            item.action = ImportPlan::Action::Skip;
            item.problem = error->message;
        } else if (e.macroName && !fileMacros.count(lowerAscii(*e.macroName)) && !macroByName.count(lowerAscii(*e.macroName))) {
            item.status = ImportPlan::Status::Invalid;
            item.action = ImportPlan::Action::Skip;
            item.problem = "it runs a macro that is neither in the file nor here: " + *e.macroName;
        } else if (sameGlobalButton(e)) {
            item.status = ImportPlan::Status::Existing;
            item.action = ImportPlan::Action::Skip;
        }
        plan.items.push_back(std::move(item));
    }
    return plan;
}

// ------------------------------------------------------------------------------------------------ apply

ImportReport applyImport(SessionManager& manager, const ImportBundle& bundle, const ImportPlan& plan) {
    ImportReport report;
    auto actionFor = [&](ImportPlan::Kind kind, std::size_t index) -> const ImportPlan::Item* {
        for (const auto& i : plan.items) {
            if (i.kind == kind && i.index == index) return &i;
        }
        return nullptr;
    };
    // Folders: existing paths are reused; new ones are created parents first.
    std::map<std::string, Id> folderIdByPath;
    if (auto folders = manager.listFolders(); folders.ok()) {
        for (const auto& [id, path] : existingFolderPaths(folders.value())) folderIdByPath[path] = id;
    }
    std::map<std::string, Id> folderIdByKey;
    std::function<std::optional<Id>(const std::string&)> ensureFolder = [&](const std::string& key) -> std::optional<Id> {
        if (folderIdByKey.count(key)) return folderIdByKey[key];
        const auto it = std::find_if(bundle.folders.begin(), bundle.folders.end(), [&](const auto& f) { return f.key == key; });
        if (it == bundle.folders.end()) return std::nullopt;
        const std::string path = bundleFolderPath(bundle, key);
        if (folderIdByPath.count(path)) return folderIdByKey[key] = folderIdByPath[path];
        const auto* item = actionFor(ImportPlan::Kind::Folder, static_cast<std::size_t>(it - bundle.folders.begin()));
        if (item != nullptr && item->status == ImportPlan::Status::Invalid) return std::nullopt;
        std::optional<Id> parent;
        if (it->parent) {
            parent = ensureFolder(*it->parent);
            if (!parent) return std::nullopt;
        }
        auto created = manager.createFolder(it->name, parent);
        if (!created.ok()) {
            report.errors.push_back("folder \"" + it->name + "\": " + created.error().message);
            return std::nullopt;
        }
        ++report.folders;
        folderIdByPath[path] = created.value().id;
        return folderIdByKey[key] = created.value().id;
    };
    // Profiles: by name; a conflicting import either reuses the existing one (Skip) or becomes a copy.
    std::map<std::string, Id> profileIdByName;
    auto refreshProfiles = [&] {
        if (auto profiles = manager.listProfiles(); profiles.ok()) {
            for (const auto& p : profiles.value()) profileIdByName[lowerAscii(p.name)] = p.id;
        }
    };
    refreshProfiles();
    std::map<std::string, Id> importedProfile;  // name in the file -> id used
    for (std::size_t i = 0; i < bundle.profiles.size(); ++i) {
        const auto* item = actionFor(ImportPlan::Kind::Profile, i);
        TerminalProfile p = bundle.profiles[i];
        const std::string fileName = lowerAscii(p.name);
        if (item == nullptr || item->status == ImportPlan::Status::Invalid || item->action == ImportPlan::Action::Skip) {
            if (profileIdByName.count(fileName)) importedProfile[fileName] = profileIdByName[fileName];
            ++report.skipped;
            continue;
        }
        if (item->action == ImportPlan::Action::ImportAsCopy || profileIdByName.count(fileName)) {
            std::string name = p.name + " (imported)";
            for (int n = 2; profileIdByName.count(lowerAscii(name)) && n < 1000; ++n) name = p.name + " (imported " + std::to_string(n) + ")";
            p.name = name;
        }
        p.id.clear();
        auto created = manager.createProfile(p);
        if (!created.ok()) {
            report.errors.push_back("profile \"" + p.name + "\": " + created.error().message);
            continue;
        }
        ++report.profiles;
        profileIdByName[lowerAscii(p.name)] = created.value().id;
        importedProfile[fileName] = created.value().id;
    }
    // Sessions.
    std::map<std::string, Id> setIdByName;
    if (const auto sets = manager.listCredentialSets(); sets.ok()) {
        for (const auto& set : sets.value()) setIdByName[lowerAscii(set.name)] = set.id;
    }
    std::map<std::string, Id> sessionIdByKey;  // file-local key -> created session (for the session's buttons)
    std::set<std::pair<std::optional<Id>, std::string>> names;
    if (auto sessions = manager.listSessions(); sessions.ok()) {
        for (const auto& s : sessions.value()) names.emplace(s.folderId, lowerAscii(s.name));
    }
    for (std::size_t i = 0; i < bundle.sessions.size(); ++i) {
        const auto* item = actionFor(ImportPlan::Kind::Session, i);
        if (item == nullptr || item->status == ImportPlan::Status::Invalid || item->action == ImportPlan::Action::Skip) {
            ++report.skipped;
            continue;
        }
        const auto& e = bundle.sessions[i];
        SavedSession s = e.session;
        s.id.clear();
        s.credentialRef.reset();
        if (e.folderKey) {
            const auto folder = ensureFolder(*e.folderKey);
            if (!folder) {
                report.errors.push_back("session \"" + s.name + "\": its folder could not be created");
                continue;
            }
            s.folderId = folder;
        }
        if (e.profileName) {
            const std::string key = lowerAscii(*e.profileName);
            if (importedProfile.count(key)) s.profileId = importedProfile[key];
            else if (profileIdByName.count(key)) s.profileId = profileIdByName[key];
        }
        if (e.credentialSetName) {
            const auto it = setIdByName.find(lowerAscii(*e.credentialSetName));
            if (it != setIdByName.end()) s.credentialSetId = it->second;
            else report.notes.push_back("session \"" + s.name + "\": the credential set \"" + *e.credentialSetName + "\" does not exist here; the session asks for its password");
        }
        if (item->action == ImportPlan::Action::ImportAsCopy || names.count({s.folderId, lowerAscii(s.name)})) {
            const std::string base = s.name;
            s.name = base + " (imported)";
            for (int n = 2; names.count({s.folderId, lowerAscii(s.name)}) && n < 1000; ++n) s.name = base + " (imported " + std::to_string(n) + ")";
        }
        auto created = manager.createSession(s);
        if (!created.ok()) {
            report.errors.push_back("session \"" + s.name + "\": " + created.error().message);
            continue;
        }
        names.emplace(s.folderId, lowerAscii(s.name));
        if (e.key) sessionIdByKey[*e.key] = created.value().id;
        ++report.sessions;
    }
    // Macros: by name; Skip keeps (and buttons use) the existing macro of that name, a copy gets a new name.
    std::map<std::string, Id> macroIdByName;
    if (auto macros = manager.listMacros(); macros.ok()) {
        for (const auto& m : macros.value()) macroIdByName[lowerAscii(m.name)] = m.id;
    }
    std::map<std::string, Id> importedMacro;  // name in the file -> id used
    for (std::size_t i = 0; i < bundle.macros.size(); ++i) {
        const auto* item = actionFor(ImportPlan::Kind::Macro, i);
        Macro m = bundle.macros[i];
        const std::string fileName = lowerAscii(m.name);
        if (item == nullptr || item->status == ImportPlan::Status::Invalid || item->action == ImportPlan::Action::Skip) {
            if (macroIdByName.count(fileName)) importedMacro[fileName] = macroIdByName[fileName];
            ++report.skipped;
            continue;
        }
        if (item->action == ImportPlan::Action::ImportAsCopy || macroIdByName.count(fileName)) {
            std::string name = m.name + " (imported)";
            for (int n = 2; macroIdByName.count(lowerAscii(name)) && n < 1000; ++n) name = m.name + " (imported " + std::to_string(n) + ")";
            m.name = name;
        }
        m.id.clear();
        auto created = manager.createMacro(m);
        if (!created.ok()) {
            report.errors.push_back("macro \"" + m.name + "\": " + created.error().message);
            continue;
        }
        ++report.macros;
        macroIdByName[lowerAscii(m.name)] = created.value().id;
        importedMacro[fileName] = created.value().id;
    }
    // Folders of commands: by name; one that exists is used, a missing one is created when a command needs it.
    std::map<std::string, Id> commandFolderByName;
    if (const auto list = manager.listCommandFolders(); list.ok()) {
        for (const auto& f : list.value()) commandFolderByName[lowerAscii(f.name)] = f.id;
    }
    // Buttons: a session button only comes with its session (imported now); a macro button needs its macro.
    for (std::size_t i = 0; i < bundle.buttons.size(); ++i) {
        const auto* item = actionFor(ImportPlan::Kind::Button, i);
        if (item == nullptr || item->status == ImportPlan::Status::Invalid || item->action == ImportPlan::Action::Skip) {
            ++report.skipped;
            continue;
        }
        const auto& e = bundle.buttons[i];
        MacroButton b = e.button;
        b.id.clear();
        b.folderId.clear();
        if (!e.folderName.empty()) {
            const std::string key = lowerAscii(e.folderName);
            if (!commandFolderByName.count(key)) {
                if (auto made = manager.createCommandFolder(e.folderName); made.ok()) commandFolderByName[key] = made.value().id;
            }
            if (commandFolderByName.count(key)) b.folderId = commandFolderByName[key];
        }
        if (e.sessionKey) {
            if (!sessionIdByKey.count(*e.sessionKey)) {
                ++report.skipped;  // its session was skipped (or failed): the button stays with the file
                continue;
            }
            b.sessionId = sessionIdByKey[*e.sessionKey];
        }
        if (e.macroName) {
            const std::string key = lowerAscii(*e.macroName);
            if (importedMacro.count(key)) b.macroId = importedMacro[key];
            else if (macroIdByName.count(key)) b.macroId = macroIdByName[key];
            else {
                report.errors.push_back("button \"" + b.label + "\": its macro was not imported");
                continue;
            }
        }
        auto created = manager.createButton(b);
        if (!created.ok()) {
            report.errors.push_back("button \"" + b.label + "\": " + created.error().message);
            continue;
        }
        ++report.buttons;
    }
    return report;
}

}  // namespace st::sessions

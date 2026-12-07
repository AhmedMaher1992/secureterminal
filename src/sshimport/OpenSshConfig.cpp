#include "sshimport/OpenSshConfig.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include <cstdlib>

namespace st::sshimport {

namespace fs = std::filesystem;

namespace {
fs::path fromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string toUtf8(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
}  // namespace

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }

std::vector<std::string> split(std::string_view s, char sep) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        const auto pos = s.find(sep, start);
        out.emplace_back(s.substr(start, pos == std::string_view::npos ? std::string_view::npos : pos - start));
        if (pos == std::string_view::npos) break;
        start = pos + 1;
    }
    return out;
}

std::string normalizePathKey(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    return lower(path);
}

bool hasWildcard(std::string_view s) { return s.find_first_of("*?[") != std::string_view::npos; }

struct Tokenized {
    std::string keyword;
    std::vector<std::string> args;
    std::string error;
    bool empty = true;
};

// ssh_config line syntax: keyword, then whitespace or [ws]=[ws], then arguments separated by whitespace. Double quotes group
// words (with \" and \\ escapes inside); an unquoted '#' at the start of a word starts a comment.
Tokenized tokenize(std::string_view line) {
    Tokenized t;
    std::size_t i = 0;
    while (i < line.size() && isSpace(line[i])) ++i;
    if (i >= line.size() || line[i] == '#') return t;
    t.empty = false;
    const std::size_t kwStart = i;
    while (i < line.size() && !isSpace(line[i]) && line[i] != '=') ++i;
    t.keyword = std::string(line.substr(kwStart, i - kwStart));
    while (i < line.size() && isSpace(line[i])) ++i;
    if (i < line.size() && line[i] == '=') {
        ++i;
        while (i < line.size() && isSpace(line[i])) ++i;
    }
    while (i < line.size()) {
        while (i < line.size() && isSpace(line[i])) ++i;
        if (i >= line.size() || line[i] == '#') break;
        std::string word;
        bool inQuote = false;
        while (i < line.size()) {
            const char c = line[i];
            if (inQuote) {
                if (c == '\\' && i + 1 < line.size() && (line[i + 1] == '"' || line[i + 1] == '\\')) {
                    word.push_back(line[i + 1]);
                    i += 2;
                    continue;
                }
                if (c == '"') {
                    inQuote = false;
                    ++i;
                    continue;
                }
                word.push_back(c);
                ++i;
            } else {
                if (isSpace(c)) break;
                if (c == '"') {
                    inQuote = true;
                    ++i;
                    continue;
                }
                word.push_back(c);
                ++i;
            }
        }
        if (inQuote) {
            t.error = "Unterminated quote";
            return t;
        }
        t.args.push_back(std::move(word));
    }
    return t;
}

struct State {
    ParsedConfig out;
    const ParseOptions& options;
    std::vector<std::string> stack;  // normalized names of the files being read (loop detection)
    std::set<std::string> everRead;
};

void diag(State& s, Diagnostic::Severity sev, const std::string& file, int line, std::string message) {
    s.out.diagnostics.push_back({sev, file, line, std::move(message)});
}

std::string directoryOf(const std::string& path) {
    const auto pos = path.find_last_of("/\\");
    return pos == std::string::npos ? std::string() : path.substr(0, pos);
}

bool isAbsolutePath(const std::string& p) {
    if (p.empty()) return false;
    if (p[0] == '/' || p[0] == '\\') return true;
    return p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':' && (p[2] == '/' || p[2] == '\\');
}

void parseInto(State& s, std::string_view text, const std::string& file, std::size_t depth);

void handleInclude(State& s, const Directive& d, std::size_t depth) {
    for (const std::string& raw : d.args) {
        std::string path = raw;
        if (!path.empty() && path[0] == '~' && (path.size() == 1 || path[1] == '/' || path[1] == '\\')) {
            if (s.options.homeDirectory.empty()) {
                diag(s, Diagnostic::Severity::Warning, d.file, d.line, "Include '" + raw + "': the home directory is unknown, skipped");
                continue;
            }
            path = s.options.homeDirectory + path.substr(1);
        }
        if (path.find("${") != std::string::npos) {
            diag(s, Diagnostic::Severity::Warning, d.file, d.line, "Include '" + raw + "': environment variables are not expanded, skipped");
            continue;
        }
        if (!isAbsolutePath(path)) {
            const std::string base = s.options.includeBase.empty() ? directoryOf(d.file) : s.options.includeBase;
            path = base.empty() ? path : base + "/" + path;
        }
        std::vector<std::string> matches;
        if (hasWildcard(path)) {
            matches = s.options.files.glob ? s.options.files.glob(path) : std::vector<std::string>{};
            std::sort(matches.begin(), matches.end());  // deterministic lexical order
            if (matches.empty()) {
                diag(s, Diagnostic::Severity::Info, d.file, d.line, "Include '" + raw + "' matched no files");
            }
        } else {
            matches.push_back(path);
        }
        for (const std::string& m : matches) {
            const std::string key = normalizePathKey(m);
            if (std::find(s.stack.begin(), s.stack.end(), key) != s.stack.end()) {
                diag(s, Diagnostic::Severity::Error, d.file, d.line, "Include loop: '" + m + "' includes itself (directly or indirectly); skipped");
                continue;
            }
            if (depth + 1 > s.options.maxIncludeDepth) {
                diag(s, Diagnostic::Severity::Error, d.file, d.line,
                     "Include nesting is deeper than " + std::to_string(s.options.maxIncludeDepth) + " levels; '" + m + "' skipped");
                continue;
            }
            if (s.everRead.size() >= s.options.maxFiles) {
                diag(s, Diagnostic::Severity::Error, d.file, d.line,
                     "Too many included files (limit " + std::to_string(s.options.maxFiles) + "); '" + m + "' skipped");
                continue;
            }
            std::string error;
            auto content = s.options.files.read ? s.options.files.read(m, error) : std::nullopt;
            if (!content) {
                diag(s, Diagnostic::Severity::Warning, d.file, d.line, "Cannot read included file '" + m + "'" + (error.empty() ? "" : ": " + error));
                continue;
            }
            if (content->size() > s.options.maxFileBytes) {
                diag(s, Diagnostic::Severity::Error, d.file, d.line,
                     "Included file '" + m + "' is larger than " + std::to_string(s.options.maxFileBytes) + " bytes; skipped");
                continue;
            }
            s.out.files.push_back(m);
            parseInto(s, *content, m, depth + 1);
        }
    }
}

void parseInto(State& s, std::string_view text, const std::string& file, std::size_t depth) {
    const std::string key = normalizePathKey(file);
    s.stack.push_back(key);
    s.everRead.insert(key);
    int lineNo = 0;
    std::size_t directives = 0;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const auto nl = text.find('\n', pos);
        std::string_view line = text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        pos = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
        ++lineNo;
        if (lineNo == 1 && line.size() >= 3 && line.substr(0, 3) == "\xEF\xBB\xBF") line.remove_prefix(3);  // UTF-8 BOM
        if (line.find('\0') != std::string_view::npos) {
            diag(s, Diagnostic::Severity::Error, file, lineNo, "Binary data in configuration file; line skipped");
            continue;
        }
        Tokenized t = tokenize(line);
        if (t.empty) continue;
        if (!t.error.empty()) {
            diag(s, Diagnostic::Severity::Warning, file, lineNo, t.error + "; line skipped");
            continue;
        }
        if (++directives > s.options.maxDirectivesPerFile) {
            diag(s, Diagnostic::Severity::Error, file, lineNo, "Too many directives in one file; the rest is ignored");
            break;
        }
        Directive d;
        d.rawKeyword = t.keyword;
        d.keyword = lower(t.keyword);
        d.args = std::move(t.args);
        d.file = file;
        d.line = lineNo;
        if (d.keyword == "host") {
            ConfigBlock b;
            b.kind = ConfigBlock::Kind::Host;
            b.patterns = d.args;
            b.file = file;
            b.line = lineNo;
            if (b.patterns.empty()) diag(s, Diagnostic::Severity::Warning, file, lineNo, "Host without a pattern");
            s.out.blocks.push_back(std::move(b));
        } else if (d.keyword == "match") {
            ConfigBlock b;
            b.kind = ConfigBlock::Kind::Match;
            b.matchArgs = d.args;
            b.file = file;
            b.line = lineNo;
            s.out.blocks.push_back(std::move(b));
        } else if (d.keyword == "include") {
            if (d.args.empty()) {
                diag(s, Diagnostic::Severity::Warning, file, lineNo, "Include without a path");
            } else {
                handleInclude(s, d, depth);
            }
        } else {
            if (d.args.empty()) {
                diag(s, Diagnostic::Severity::Warning, file, lineNo, "Directive '" + d.rawKeyword + "' has no value; ignored");
                continue;
            }
            s.out.blocks.back().directives.push_back(std::move(d));
        }
    }
    s.stack.pop_back();
}

std::string expandPercent(const std::string& in, const std::map<char, std::string>& vars, std::vector<std::string>& unknown) {
    std::string out;
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] != '%' || i + 1 >= in.size()) {
            out.push_back(in[i]);
            continue;
        }
        const char c = in[++i];
        if (c == '%') {
            out.push_back('%');
        } else if (const auto it = vars.find(c); it != vars.end()) {
            out += it->second;
        } else {
            out.push_back('%');
            out.push_back(c);
            unknown.push_back(std::string("%") + c);
        }
    }
    return out;
}

std::optional<bool> parseBool(const std::string& v) {
    const std::string l = lower(v);
    if (l == "yes" || l == "true") return true;
    if (l == "no" || l == "false") return false;
    return std::nullopt;
}

std::optional<int> parseInt(const std::string& v, int lo, int hi) {
    if (v.empty() || v.size() > 9 || !std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; })) return std::nullopt;
    const int n = std::stoi(v);
    return n >= lo && n <= hi ? std::optional<int>(n) : std::nullopt;
}

// "[bind:]port" (or "host:port") -> (host, port). Brackets protect IPv6 literals.
bool splitEndpoint(const std::string& spec, std::string& host, std::uint16_t& port, bool allowNoHost) {
    host.clear();
    std::string portText;
    if (!spec.empty() && spec.front() == '[') {
        const auto close = spec.find(']');
        if (close == std::string::npos || close + 1 >= spec.size() || spec[close + 1] != ':') return false;
        host = spec.substr(1, close - 1);
        portText = spec.substr(close + 2);
    } else if (const auto colon = spec.rfind(':'); colon != std::string::npos) {
        if (spec.find(':') != colon) return false;  // an unbracketed IPv6 address is ambiguous
        host = spec.substr(0, colon);
        portText = spec.substr(colon + 1);
    } else if (const auto slash = spec.rfind('/'); slash != std::string::npos && !allowNoHost) {
        host = spec.substr(0, slash);  // legacy host/port form
        portText = spec.substr(slash + 1);
    } else if (allowNoHost) {
        portText = spec;
    } else {
        return false;
    }
    const auto p = parseInt(portText, 1, 65535);
    if (!p) return false;
    port = static_cast<std::uint16_t>(*p);
    return true;
}

}  // namespace

// ------------------------------------------------------------------------------------------------ matching

bool wildcardMatch(std::string_view pattern, std::string_view text) noexcept {
    std::size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || std::tolower(static_cast<unsigned char>(pattern[p])) ==
                                                           std::tolower(static_cast<unsigned char>(text[t])))) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

bool matchPatternList(const std::vector<std::string>& patterns, std::string_view host) noexcept {
    bool matched = false;
    for (const std::string& pattern : patterns) {
        if (!pattern.empty() && pattern[0] == '!') {
            if (wildcardMatch(std::string_view(pattern).substr(1), host)) return false;  // a negated match always excludes
        } else if (wildcardMatch(pattern, host)) {
            matched = true;
        }
    }
    return matched;
}

// ------------------------------------------------------------------------------------------------ file access

FileAccess FileAccess::real() {
    FileAccess f;
    f.read = [](const std::string& path, std::string& error) -> std::optional<std::string> {
        std::error_code ec;
        const fs::path p = fromUtf8(path);
        if (!fs::is_regular_file(p, ec)) {
            error = fs::exists(p, ec) ? "not a regular file" : "no such file";
            return std::nullopt;
        }
        std::ifstream in(p, std::ios::binary);
        if (!in) {
            error = "cannot be opened";
            return std::nullopt;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    };
    f.glob = [](const std::string& pattern) {
        std::vector<std::string> results;
        std::string norm = pattern;
        std::replace(norm.begin(), norm.end(), '\\', '/');
        const auto parts = split(norm, '/');
        std::vector<std::string> current{parts.empty() ? std::string() : parts[0]};
        if (!parts.empty() && parts[0].empty()) current[0] = "/";
        std::error_code ec;
        for (std::size_t i = 1; i < parts.size(); ++i) {
            std::vector<std::string> next;
            for (const std::string& base : current) {
                const auto join = [&](const std::string& name) {
                    return base.empty() || base.back() == '/' ? base + name : base + "/" + name;
                };
                if (!hasWildcard(parts[i])) {
                    next.push_back(join(parts[i]));
                    continue;
                }
                for (fs::directory_iterator it(fromUtf8(base.empty() ? "." : base), ec), end; !ec && it != end; it.increment(ec)) {
                    const std::string name = toUtf8(it->path().filename());
                    if (wildcardMatch(parts[i], name) && !(!name.empty() && name[0] == '.' && parts[i][0] != '.')) {
                        next.push_back(join(name));
                    }
                }
                ec.clear();
            }
            current = std::move(next);
        }
        for (const std::string& c : current) {
            if (fs::is_regular_file(fromUtf8(c), ec)) results.push_back(c);
        }
        return results;
    };
    return f;
}

// ------------------------------------------------------------------------------------------------ parsing entry points

ParsedConfig parseText(std::string_view text, const std::string& fileName, const ParseOptions& options) {
    State s{{}, options, {}, {}};
    ConfigBlock global;
    global.kind = ConfigBlock::Kind::Global;
    global.file = fileName;
    s.out.blocks.push_back(std::move(global));
    s.out.files.push_back(fileName);
    if (text.size() > options.maxFileBytes) {
        diag(s, Diagnostic::Severity::Error, fileName, 0, "Configuration file is larger than " + std::to_string(options.maxFileBytes) + " bytes");
        return std::move(s.out);
    }
    parseInto(s, text, fileName, 0);
    return std::move(s.out);
}

ParsedConfig parseFile(const std::string& path, const ParseOptions& options) {
    std::string error;
    auto content = options.files.read ? options.files.read(path, error) : std::nullopt;
    if (!content) {
        ParsedConfig empty;
        empty.diagnostics.push_back(
            {Diagnostic::Severity::Error, path, 0, "Cannot read the configuration file" + (error.empty() ? std::string() : ": " + error)});
        empty.files.push_back(path);
        return empty;
    }
    return parseText(*content, path, options);
}

// ------------------------------------------------------------------------------------------------ directive tables

namespace {
const std::set<std::string, std::less<>>& importedKeywords() {
    static const std::set<std::string, std::less<>> k = {
        "hostname", "user", "port", "identityfile", "identitiesonly", "preferredauthentications", "passwordauthentication",
        "kbdinteractiveauthentication", "pubkeyauthentication", "proxyjump", "localforward", "remoteforward", "dynamicforward",
        "forwardagent", "requesttty", "serveraliveinterval", "serveralivecountmax"};
    return k;
}
const std::set<std::string, std::less<>>& unsupportedKeywords() {
    static const std::set<std::string, std::less<>> k = {
        "proxycommand", "localcommand", "permitlocalcommand", "knownhostscommand", "remotecommand", "controlmaster", "controlpath",
        "controlpersist", "certificatefile", "identityagent", "addkeystoagent", "stricthostkeychecking", "userknownhostsfile",
        "globalknownhostsfile", "hostkeyalgorithms", "hostkeyalias", "ciphers", "macs", "kexalgorithms", "pubkeyacceptedalgorithms",
        "compression", "gssapiauthentication", "gssapidelegatecredentials", "forwardx11", "forwardx11trusted", "sendenv", "setenv",
        "tunnel", "tunneldevice", "connecttimeout", "connectionattempts", "batchmode", "loglevel", "canonicalizehostname",
        "canonicaldomains", "bindaddress", "bindinterface", "addressfamily", "tcpkeepalive", "exitonforwardfailure",
        "clearallforwardings", "gatewayports", "ipqos", "numberofpasswordprompts", "pkcs11provider", "securitykeyprovider",
        "visualhostkey", "verifyhostkeydns", "updatehostkeys", "hashknownhosts", "escapechar", "proxyusefdpass", "rekeylimit",
        "streamlocalbindmask", "streamlocalbindunlink", "xauthlocation", "enablesshkeysign", "fingerprinthash", "ignoreunknown",
        "nohostauthenticationforlocalhost", "hostbasedauthentication", "challengeresponseauthentication", "sessiontype",
        "stdinnull", "forkafterauthentication", "revokedhostkeys", "syslogfacility", "obscurekeystroketiming"};
    return k;
}
const std::set<std::string, std::less<>>& cumulativeKeywords() {
    static const std::set<std::string, std::less<>> k = {"identityfile", "localforward", "remoteforward", "dynamicforward",
                                                         "certificatefile", "sendenv"};
    return k;
}
}  // namespace

DirectiveSupport supportOf(std::string_view k) noexcept {
    if (importedKeywords().count(k)) return DirectiveSupport::Imported;
    if (unsupportedKeywords().count(k)) return DirectiveSupport::Unsupported;
    return DirectiveSupport::Unknown;
}

bool isCumulative(std::string_view k) noexcept { return cumulativeKeywords().count(k) != 0; }

// ------------------------------------------------------------------------------------------------ resolution

const SourceValue* ResolvedHost::first(const std::string& keyword) const {
    const auto it = values.find(keyword);
    return it == values.end() || it->second.empty() ? nullptr : &it->second.front();
}

namespace {

// Returns true when the Match block applies. Criteria that need a command, the local user or canonicalisation are not
// evaluated: the block is skipped (and reported) rather than guessed, and `exec` is never run.
bool matchBlockApplies(const ConfigBlock& b, const std::string& alias, std::vector<Diagnostic>& diagnostics) {
    if (b.matchArgs.empty()) return false;
    for (std::size_t i = 0; i < b.matchArgs.size(); ++i) {
        std::string c = lower(b.matchArgs[i]);
        bool negate = false;
        if (!c.empty() && c[0] == '!') {
            negate = true;
            c.erase(0, 1);
        }
        bool result = false;
        if (c == "all") {
            result = true;
        } else if (c == "host" || c == "originalhost") {
            if (i + 1 >= b.matchArgs.size()) return false;
            result = matchPatternList(split(b.matchArgs[++i], ','), alias);
        } else {
            diagnostics.push_back({Diagnostic::Severity::Warning, b.file, b.line,
                                   c == "exec" ? "Match exec is never executed; the Match block was skipped"
                                               : "Match criterion '" + c + "' is not supported; the Match block was skipped"});
            return false;
        }
        if (negate) result = !result;
        if (!result) return false;
    }
    return true;
}

}  // namespace

ResolvedHost resolve(const ParsedConfig& config, const std::string& alias) {
    ResolvedHost r;
    r.alias = alias;
    std::set<std::pair<std::string, int>> reported;
    for (const ConfigBlock& b : config.blocks) {
        bool applies = false;
        switch (b.kind) {
            case ConfigBlock::Kind::Global: applies = true; break;
            case ConfigBlock::Kind::Host: applies = matchPatternList(b.patterns, alias); break;
            case ConfigBlock::Kind::Match: {
                std::vector<Diagnostic> local;
                applies = matchBlockApplies(b, alias, local);
                for (auto& d : local) {
                    if (reported.insert({d.file, d.line}).second) r.diagnostics.push_back(std::move(d));
                }
                break;
            }
        }
        if (!applies) continue;
        for (const Directive& d : b.directives) {
            auto& list = r.values[d.keyword];
            if (isCumulative(d.keyword) || list.empty()) {
                list.push_back({d.args, d.file, d.line});
            }
        }
    }
    return r;
}

// ------------------------------------------------------------------------------------------------ forwards

std::optional<ForwardSpec> parseForward(st::forwarding::ForwardKind kind, const std::vector<std::string>& args, const std::string& alias,
                                        std::string& error) {
    using st::forwarding::ForwardKind;
    ForwardSpec spec;
    for (std::size_t i = 0; i < args.size(); ++i) spec.raw += (i ? " " : "") + args[i];
    st::forwarding::ForwardRule& r = spec.rule;
    r.kind = kind;
    const std::size_t need = kind == ForwardKind::Dynamic ? 1 : 2;
    if (args.size() != need) {
        error = kind == ForwardKind::Remote && args.size() == 1
                    ? "dynamic remote forwarding (-R port) is not supported"
                    : "expected " + std::string(kind == ForwardKind::Dynamic ? "[bind_address:]port" : "[bind_address:]port host:hostport");
        return std::nullopt;
    }
    std::string bind;
    std::uint16_t listenPort = 0;
    if (!splitEndpoint(args[0], bind, listenPort, true)) {
        error = "invalid listen address '" + args[0] + "'";
        return std::nullopt;
    }
    if (kind != ForwardKind::Dynamic) {
        std::string host;
        std::uint16_t port = 0;
        if (!splitEndpoint(args[1], host, port, false) || host.empty()) {
            error = "invalid destination '" + args[1] + "' (expected host:port)";
            return std::nullopt;
        }
        r.destHost = host;
        r.destPort = port;
    }
    r.bindPort = listenPort;
    const char* label = kind == ForwardKind::Local ? "LocalForward" : kind == ForwardKind::Remote ? "RemoteForward" : "DynamicForward";
    r.name = alias + " (" + label + " " + std::to_string(listenPort) + ")";
    if (bind.empty() || bind == "localhost") {
        r.bindAddress = kind == ForwardKind::Remote ? "" : "127.0.0.1";
    } else if (bind == "*") {
        r.bindAddress = kind == ForwardKind::Remote ? "*" : "0.0.0.0";
        r.allowExternalBind = true;
        spec.warnings.push_back("binds to all interfaces: the forwarded port will be reachable from the network");
    } else if (st::forwarding::isIpLiteral(bind)) {
        r.bindAddress = bind;
        if (!st::forwarding::isLoopbackAddress(bind)) {
            r.allowExternalBind = true;
            spec.warnings.push_back("binds to non-loopback address " + bind + ": the forwarded port will be reachable from the network");
        }
    } else {
        error = "the bind address '" + bind + "' must be an IP address, 'localhost' or '*'";
        return std::nullopt;
    }
    r.enabled = false;  // imported rules never start on their own
    if (const auto problem = st::forwarding::validate(r)) {
        error = *problem;
        return std::nullopt;
    }
    return spec;
}

// ------------------------------------------------------------------------------------------------ import

std::vector<st::ssh::AuthMethod> ImportCandidate::authMethods() const {
    using st::ssh::AuthMethod;
    using st::ssh::AuthMethodKind;
    std::vector<AuthMethod> methods;
    if (pubkeyAuthentication.value_or(true)) {
        for (const std::string& f : identityFiles) methods.push_back({AuthMethodKind::PublicKey, f});
        if (!identitiesOnly) methods.push_back({AuthMethodKind::Agent, {}});
    }
    if (keyboardInteractiveAuthentication.value_or(true)) methods.push_back({AuthMethodKind::KeyboardInteractive, {}});
    if (passwordAuthentication.value_or(true)) methods.push_back({AuthMethodKind::Password, {}});
    if (methods.empty()) methods.push_back({AuthMethodKind::Password, {}});
    return methods;
}

namespace {

std::string expandIdentity(const std::string& raw, const std::string& home, const std::string& host, const std::string& user,
                           std::uint16_t port, std::vector<std::string>& warnings) {
    std::string path = raw;
    if (!path.empty() && path[0] == '~' && (path.size() == 1 || path[1] == '/' || path[1] == '\\')) {
        if (home.empty()) {
            warnings.push_back("IdentityFile '" + raw + "' uses ~ but the home directory is unknown");
        } else {
            path = home + path.substr(1);
        }
    }
    std::vector<std::string> unknown;
    path = expandPercent(path, {{'d', home}, {'h', host}, {'r', user}, {'u', user}, {'p', std::to_string(port)}}, unknown);
    for (const std::string& u : unknown) {
        warnings.push_back("IdentityFile '" + raw + "': token " + u + " is not supported and was left as written");
    }
    if (path.find("${") != std::string::npos) warnings.push_back("IdentityFile '" + raw + "': environment variables are not expanded");
    std::replace(path.begin(), path.end(), '/', '\\');
    return path;
}

void addUnique(std::vector<std::string>& list, const std::string& v) {
    if (std::find(list.begin(), list.end(), v) == list.end()) list.push_back(v);
}

std::string joinArgs(const std::vector<std::string>& args) {
    std::string t;
    for (std::size_t i = 0; i < args.size(); ++i) t += (i ? " " : "") + args[i];
    return t;
}

ImportedJump resolveJump(const ParsedConfig& config, const ParseOptions& options, const st::ssh::JumpHop& typed, ImportCandidate& owner) {
    ImportedJump j;
    j.hop = typed;
    j.alias = typed.host;
    const ResolvedHost r = resolve(config, typed.host);
    if (const auto* v = r.first("hostname"); v && !v->args.empty()) {
        std::vector<std::string> unknown;
        j.hop.host = expandPercent(v->args[0], {{'h', typed.host}}, unknown);
    }
    if (typed.port == 22) {  // an explicit ":22" cannot be told from the default; the configured Port wins
        if (const auto* v = r.first("port"); v && !v->args.empty()) {
            if (const auto p = parseInt(v->args[0], 1, 65535)) j.hop.port = static_cast<std::uint16_t>(*p);
        }
    }
    if (j.hop.username.empty()) {
        if (const auto* v = r.first("user"); v && !v->args.empty()) j.hop.username = v->args[0];
    }
    if (const auto it = r.values.find("identityfile"); it != r.values.end()) {
        for (const auto& sv : it->second) {
            if (!sv.args.empty() && lower(sv.args[0]) != "none") {
                j.identityFiles.push_back(
                    expandIdentity(sv.args[0], options.homeDirectory, j.hop.host, j.hop.username, j.hop.port, owner.warnings));
            }
        }
    }
    const auto* io = r.first("identitiesonly");
    const bool identitiesOnly = io != nullptr && !io->args.empty() && parseBool(io->args[0]).value_or(false);
    for (const std::string& f : j.identityFiles) j.hop.authMethods.push_back({st::ssh::AuthMethodKind::PublicKey, f});
    if (!identitiesOnly) j.hop.authMethods.push_back({st::ssh::AuthMethodKind::Agent, {}});
    j.hop.authMethods.push_back({st::ssh::AuthMethodKind::KeyboardInteractive, {}});
    j.hop.authMethods.push_back({st::ssh::AuthMethodKind::Password, {}});
    if (const auto* pj = r.first("proxyjump"); pj != nullptr && !pj->args.empty() && lower(pj->args[0]) != "none") {
        owner.warnings.push_back("jump host '" + typed.host + "' has its own ProxyJump; it is not followed (list every hop in order)");
    }
    if (r.first("proxycommand")) {
        owner.warnings.push_back("jump host '" + typed.host + "' has a ProxyCommand; it is never executed");
        addUnique(owner.unsupported, "ProxyCommand");
    }
    return j;
}

ImportCandidate candidateFor(const ParsedConfig& config, const ParseOptions& options, const std::string& alias, const ConfigBlock& origin) {
    ImportCandidate c;
    c.alias = alias;
    c.sourceFile = origin.file;
    c.sourceLine = origin.line;
    const ResolvedHost r = resolve(config, alias);
    for (const Diagnostic& d : r.diagnostics) c.warnings.push_back(d.message + " (" + d.file + ":" + std::to_string(d.line) + ")");

    c.hostName = alias;
    if (const auto* v = r.first("hostname"); v && !v->args.empty()) {
        std::vector<std::string> unknown;
        c.hostName = expandPercent(v->args[0], {{'h', alias}}, unknown);
        for (const std::string& u : unknown) c.warnings.push_back("HostName: token " + u + " is not supported");
    }
    if (const auto* v = r.first("port"); v && !v->args.empty()) {
        if (const auto p = parseInt(v->args[0], 1, 65535)) {
            c.port = static_cast<std::uint16_t>(*p);
        } else {
            c.warnings.push_back("Port '" + v->args[0] + "' is invalid; 22 is used");
        }
    }
    if (const auto* v = r.first("user"); v && !v->args.empty()) {
        std::vector<std::string> unknown;
        c.user = expandPercent(v->args[0], {{'h', alias}}, unknown);
    }
    if (const auto it = r.values.find("identityfile"); it != r.values.end()) {
        for (const auto& sv : it->second) {
            if (sv.args.empty() || lower(sv.args[0]) == "none") continue;
            addUnique(c.identityFiles, expandIdentity(sv.args[0], options.homeDirectory, c.hostName, c.user, c.port, c.warnings));
        }
    }
    const auto boolOf = [&](const char* key) -> std::optional<bool> {
        const auto* v = r.first(key);
        if (!v || v->args.empty()) return std::nullopt;
        const auto b = parseBool(v->args[0]);
        if (!b) c.warnings.push_back(std::string(key) + ": '" + v->args[0] + "' is not yes/no; ignored");
        return b;
    };
    c.identitiesOnly = boolOf("identitiesonly").value_or(false);
    c.passwordAuthentication = boolOf("passwordauthentication");
    c.keyboardInteractiveAuthentication = boolOf("kbdinteractiveauthentication");
    c.pubkeyAuthentication = boolOf("pubkeyauthentication");
    c.forwardAgent = boolOf("forwardagent").value_or(false);
    if (c.forwardAgent) {
        c.warnings.push_back("ForwardAgent yes is imported with agent forwarding disabled; enable it in the session editor only for "
                             "hosts you trust");
    }
    if (const auto* v = r.first("preferredauthentications"); v && !v->args.empty()) {
        for (const std::string& m : split(v->args[0], ',')) {
            if (!m.empty()) c.preferredAuthentications.push_back(lower(m));
        }
    }
    if (const auto* v = r.first("requesttty"); v && !v->args.empty()) c.requestTty = lower(v->args[0]);
    if (const auto* v = r.first("serveraliveinterval"); v && !v->args.empty()) {
        c.serverAliveIntervalSeconds = parseInt(v->args[0], 0, 86400).value_or(0);
    }
    if (const auto* v = r.first("serveralivecountmax"); v && !v->args.empty()) {
        c.serverAliveCountMax = parseInt(v->args[0], 0, 1000).value_or(0);
    }

    if (const auto* v = r.first("proxyjump"); v && !v->args.empty()) {
        // OpenSSH takes one comma-separated argument; whitespace is only tolerated next to a comma ("a, b").
        std::string text;
        std::string spacing;
        for (const std::string& arg : v->args) {
            if (!text.empty() && text.back() != ',' && arg.front() != ',') spacing = "unexpected whitespace between jump hosts";
            text += arg;
        }
        c.proxyJumpText = text;
        std::vector<st::ssh::JumpHop> hops;
        if (!spacing.empty()) {
            c.warnings.push_back("ProxyJump '" + joinArgs(v->args) + "' was not imported: " + spacing);
        } else if (const auto err = st::ssh::parseProxyJump(text, hops)) {
            c.warnings.push_back("ProxyJump '" + text + "' was not imported: " + *err);
        } else {
            for (const auto& h : hops) c.jumpChain.push_back(resolveJump(config, options, h, c));
        }
    }
    using st::forwarding::ForwardKind;
    const std::pair<const char*, ForwardKind> kinds[] = {
        {"localforward", ForwardKind::Local}, {"remoteforward", ForwardKind::Remote}, {"dynamicforward", ForwardKind::Dynamic}};
    for (const auto& [key, kind] : kinds) {
        const auto it = r.values.find(key);
        if (it == r.values.end()) continue;
        for (const auto& sv : it->second) {
            std::string error;
            auto spec = parseForward(kind, sv.args, alias, error);
            if (!spec) {
                c.warnings.push_back(std::string(key) + " '" + joinArgs(sv.args) + "' was not imported: " + error + " (" + sv.file + ":" +
                                     std::to_string(sv.line) + ")");
                continue;
            }
            for (const auto& w : spec->warnings) c.warnings.push_back(spec->raw + ": " + w);
            c.forwards.push_back(std::move(*spec));
        }
    }
    for (const auto& [key, list] : r.values) {
        const DirectiveSupport support = supportOf(key);
        if (support == DirectiveSupport::Imported || list.empty()) continue;
        std::string spelled = key;  // report with the spelling used in the file
        for (const ConfigBlock& b : config.blocks) {
            for (const Directive& d : b.directives) {
                if (d.keyword == key) spelled = d.rawKeyword;
            }
        }
        addUnique(c.unsupported, support == DirectiveSupport::Unknown ? spelled + " (unknown)" : spelled);
    }
    if (r.first("proxycommand")) {
        c.warnings.push_back("ProxyCommand is never executed: this host will connect directly" +
                             std::string(c.jumpChain.empty() ? "" : " (through its ProxyJump)") + ". Use a jump host instead.");
    }
    if (r.first("localcommand") || r.first("permitlocalcommand")) c.warnings.push_back("LocalCommand is never executed");
    if (!st::ssh::isValidHostName(c.hostName)) {
        c.importable = false;
        c.warnings.push_back("The host name '" + c.hostName + "' is not valid");
    }
    if (!c.user.empty() && !st::ssh::isValidUserName(c.user)) {
        c.importable = false;
        c.warnings.push_back("The user name is not valid");
    }
    return c;
}

}  // namespace

ImportResult buildImport(const ParsedConfig& config, const ParseOptions& options) {
    ImportResult out;
    out.diagnostics = config.diagnostics;
    out.files = config.files;
    std::set<std::string> seen;
    for (const ConfigBlock& b : config.blocks) {
        if (b.kind != ConfigBlock::Kind::Host) continue;
        for (const std::string& p : b.patterns) {
            if (p.empty() || p[0] == '!') continue;
            if (hasWildcard(p)) {
                if (std::find(out.skippedPatterns.begin(), out.skippedPatterns.end(), p) == out.skippedPatterns.end()) {
                    out.skippedPatterns.push_back(p);
                }
                continue;
            }
            if (!matchPatternList(b.patterns, p)) continue;  // e.g. "Host a !a" can never match
            if (!seen.insert(lower(p)).second) continue;
            out.hosts.push_back(candidateFor(config, options, p, b));
        }
    }
    return out;
}

std::string defaultHomeDirectory() {
#ifdef _WIN32
    for (const char* name : {"USERPROFILE", "HOME"}) {
        char* value = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&value, &length, name) == 0 && value != nullptr) {
            std::string home(value);
            std::free(value);
            if (!home.empty()) return home;
        }
    }
    return {};
#else
    const char* home = std::getenv("HOME");
    return home != nullptr ? std::string(home) : std::string();
#endif
}

std::string defaultConfigPath() {
    const std::string home = defaultHomeDirectory();
    return home.empty() ? std::string() : home + "\\.ssh\\config";
}

}  // namespace st::sshimport

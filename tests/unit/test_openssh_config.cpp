#include <QtTest>

#include <map>

#include "sshimport/OpenSshConfig.h"

using namespace st::sshimport;
using st::forwarding::ForwardKind;

namespace {

/// In-memory file system for Include tests (nothing here touches the real disk).
struct MemoryFiles {
    std::map<std::string, std::string> files;
    int reads = 0;
    FileAccess access() {
        FileAccess a;
        a.read = [this](const std::string& path, std::string& error) -> std::optional<std::string> {
            ++reads;
            const auto it = files.find(path);
            if (it == files.end()) {
                error = "no such file";
                return std::nullopt;
            }
            return it->second;
        };
        a.glob = [this](const std::string& pattern) {
            std::vector<std::string> out;
            const auto slash = pattern.find_last_of('/');
            const std::string dir = pattern.substr(0, slash + 1);
            const std::string leaf = pattern.substr(slash + 1);
            for (const auto& [path, content] : files) {
                if (path.rfind(dir, 0) == 0 && path.find('/', dir.size()) == std::string::npos && wildcardMatch(leaf, path.substr(dir.size()))) {
                    out.push_back(path);
                }
            }
            return out;
        };
        return a;
    }
};

ParseOptions options(MemoryFiles& fs) {
    ParseOptions o;
    o.homeDirectory = "C:/Users/me";
    o.includeBase = "C:/Users/me/.ssh";
    o.files = fs.access();
    return o;
}

const ImportCandidate* find(const ImportResult& r, const char* alias) {
    for (const auto& h : r.hosts) {
        if (h.alias == alias) return &h;
    }
    return nullptr;
}

bool hasWarning(const ImportCandidate& c, const char* part) {
    return std::any_of(c.warnings.begin(), c.warnings.end(), [&](const std::string& w) { return w.find(part) != std::string::npos; });
}

const char* kRealistic = R"(# ~/.ssh/config of a typical admin
Include config.d/*.conf

Host bastion
    HostName bastion.example.com
    User ops
    Port 2222
    IdentityFile ~/.ssh/id_bastion
    IdentitiesOnly yes

Host prod-db prod-web
    HostName %h.internal.example.com
    User deploy
    ProxyJump bastion
    LocalForward 15432 db.internal:5432
    LocalForward 127.0.0.1:8080 localhost:80
    DynamicForward 1080
    ServerAliveInterval 30
    ServerAliveCountMax 4

Host legacy
    HostName 10.1.2.3
    ProxyCommand ssh -W %h:%p gateway
    LocalCommand notify-send connected
    PermitLocalCommand yes
    PasswordAuthentication yes
    PubkeyAuthentication no

Host *.example.com !secret.example.com
    User wildcard-user

Host *
    User fallback
    ServerAliveInterval 60
    Compression yes
    ForwardAgent yes
)";

}  // namespace

class OpenSshConfigTest : public QObject {
    Q_OBJECT

private slots:
    // ---------------------------------------------------------------- syntax
    void commentsBlankLinesWhitespaceAndEquals() {
        MemoryFiles fs;
        const auto cfg = parseText("# comment\n\n   \t\nHost   a\n\tHostName=a.example.com\n  Port = 2200  \n  User\t=\tbob # trailing comment\n", "C:/c", options(fs));
        const auto r = buildImport(cfg, options(fs));
        QCOMPARE(r.hosts.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(r.hosts[0].hostName), QStringLiteral("a.example.com"));
        QCOMPARE(r.hosts[0].port, std::uint16_t(2200));
        QCOMPARE(QString::fromStdString(r.hosts[0].user), QStringLiteral("bob"));
    }
    void keywordsAreCaseInsensitive() {
        MemoryFiles fs;
        const auto r = buildImport(parseText("hOsT a\nHOSTNAME x.example.com\nport 99\nuSeR u\n", "C:/c", options(fs)), options(fs));
        QCOMPARE(QString::fromStdString(r.hosts[0].hostName), QStringLiteral("x.example.com"));
        QCOMPARE(r.hosts[0].port, std::uint16_t(99));
    }
    void quotedValuesKeepSpacesAndHashes() {
        MemoryFiles fs;
        const auto cfg = parseText("Host a\n  IdentityFile \"C:/Users/me/My Keys/id #1\"\n  User \"quoted user\"\n", "C:/c", options(fs));
        const auto r = buildImport(cfg, options(fs));
        QCOMPARE(r.hosts[0].identityFiles.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(r.hosts[0].identityFiles[0]), QStringLiteral("C:\\Users\\me\\My Keys\\id #1"));
        QCOMPARE(QString::fromStdString(r.hosts[0].user), QStringLiteral("quoted user"));
    }
    void unterminatedQuoteIsReportedAndSkipped() {
        MemoryFiles fs;
        const auto cfg = parseText("Host a\n  User \"oops\n  Port 22\n", "C:/c", options(fs));
        QVERIFY(std::any_of(cfg.diagnostics.begin(), cfg.diagnostics.end(), [](const Diagnostic& d) { return d.line == 2 && d.message.find("quote") != std::string::npos; }));
        QCOMPARE(buildImport(cfg, options(fs)).hosts.size(), std::size_t(1));
    }
    void crlfBomAndBinaryGarbage() {
        MemoryFiles fs;
        const std::string text = std::string("\xEF\xBB\xBF") + "Host a\r\n  User bob\r\n";
        const auto r = buildImport(parseText(text, "C:/c", options(fs)), options(fs));
        QCOMPARE(QString::fromStdString(r.hosts.at(0).user), QStringLiteral("bob"));
        const auto bad = parseText(std::string("Host a\n") + std::string("Us\0er x\n", 8), "C:/c", options(fs));
        QVERIFY(!bad.diagnostics.empty());
    }
    void directivesWithoutValuesAreIgnoredWithADiagnostic() {
        MemoryFiles fs;
        const auto cfg = parseText("Host a\n  Port\n  User x\n", "C:/c", options(fs));
        QVERIFY(!cfg.diagnostics.empty());
        QCOMPARE(QString::fromStdString(buildImport(cfg, options(fs)).hosts[0].user), QStringLiteral("x"));
    }

    // ---------------------------------------------------------------- matching and precedence
    void wildcardMatching() {
        QVERIFY(wildcardMatch("*.example.com", "a.b.example.com"));
        QVERIFY(!wildcardMatch("*.example.com", "example.com"));
        QVERIFY(wildcardMatch("web?", "WEB1"));
        QVERIFY(!wildcardMatch("web?", "web12"));
        QVERIFY(wildcardMatch("*", ""));
        QVERIFY(wildcardMatch("a*b*c", "aXXbYYc"));
        QVERIFY(!wildcardMatch("a*b*c", "aXXbYY"));
    }
    void negatedPatternsExcludeEvenWhenAnotherPatternMatches() {
        const std::vector<std::string> list = {"!prod.example.com", "*.example.com"};
        QVERIFY(!matchPatternList(list, "prod.example.com"));
        QVERIFY(matchPatternList(list, "dev.example.com"));
        QVERIFY(!matchPatternList({"!only"}, "x"));  // a negation alone never matches
        QVERIFY(!matchPatternList({"*.example.com", "!prod.example.com"}, "prod.example.com"));  // order does not matter
    }
    void firstValueWinsAndGlobalDefaultsApplyInOrder() {
        MemoryFiles fs;
        const auto cfg = parseText("Host *\n  User default\n\nHost prod.example.com\n  User admin\n  Port 2222\n", "C:/c", options(fs));
        // "Host *" comes first, so its User wins (OpenSSH semantics); Port only appears later
        const auto prod = resolve(cfg, "prod.example.com");
        QCOMPARE(QString::fromStdString(prod.first("user")->args[0]), QStringLiteral("default"));
        QCOMPARE(QString::fromStdString(prod.first("port")->args[0]), QStringLiteral("2222"));
        // the usual idiom puts specific hosts first
        const auto cfg2 = parseText("Host prod.example.com\n  User admin\n\nHost *\n  User default\n  Port 22\n", "C:/c", options(fs));
        QCOMPARE(QString::fromStdString(resolve(cfg2, "prod.example.com").first("user")->args[0]), QStringLiteral("admin"));
        QCOMPARE(QString::fromStdString(resolve(cfg2, "other").first("user")->args[0]), QStringLiteral("default"));
    }
    void globalDirectivesBeforeAnyHostApplyToEveryHost() {
        MemoryFiles fs;
        const auto cfg = parseText("User first\nHost a\n  User second\n", "C:/c", options(fs));
        QCOMPARE(QString::fromStdString(resolve(cfg, "a").first("user")->args[0]), QStringLiteral("first"));
    }
    void cumulativeDirectivesCollectEveryMatch() {
        MemoryFiles fs;
        const auto cfg = parseText("Host a\n  IdentityFile k1\n  LocalForward 1 h:1\nHost *\n  IdentityFile k2\n  LocalForward 2 h:2\n", "C:/c", options(fs));
        const auto r = resolve(cfg, "a");
        QCOMPARE(r.values.at("identityfile").size(), std::size_t(2));
        QCOMPARE(r.values.at("localforward").size(), std::size_t(2));
    }
    void multiplePatternsOnOneHostLineCreateOneCandidateEach() {
        MemoryFiles fs;
        const auto r = buildImport(parseText(kRealistic, "C:/c", options(fs)), options(fs));
        for (const char* alias : {"bastion", "prod-db", "prod-web", "legacy"}) QVERIFY2(find(r, alias), alias);
        QCOMPARE(r.hosts.size(), std::size_t(4));
        QVERIFY(std::find(r.skippedPatterns.begin(), r.skippedPatterns.end(), "*") != r.skippedPatterns.end());
        QVERIFY(std::find(r.skippedPatterns.begin(), r.skippedPatterns.end(), "*.example.com") != r.skippedPatterns.end());
    }
    void realisticConfigResolvesDefaultsAndExpandsTokens() {
        MemoryFiles fs;
        const auto r = buildImport(parseText(kRealistic, "C:/c", options(fs)), options(fs));
        const auto* db = find(r, "prod-db");
        QVERIFY(db);
        QCOMPARE(QString::fromStdString(db->hostName), QStringLiteral("prod-db.internal.example.com"));  // %h
        QCOMPARE(QString::fromStdString(db->user), QStringLiteral("deploy"));
        QCOMPARE(db->serverAliveIntervalSeconds, 30);  // specific block before "Host *"
        QCOMPARE(db->serverAliveCountMax, 4);
        QVERIFY(db->forwardAgent);                      // from Host *
        QVERIFY(std::find(db->unsupported.begin(), db->unsupported.end(), "Compression") != db->unsupported.end());
        const auto* bastion = find(r, "bastion");
        QCOMPARE(bastion->port, std::uint16_t(2222));
        QVERIFY(bastion->identitiesOnly);
        QCOMPARE(QString::fromStdString(bastion->identityFiles.at(0)), QStringLiteral("C:\\Users\\me\\.ssh\\id_bastion"));
        QVERIFY(!bastion->authMethods().empty());
        QVERIFY(bastion->authMethods().front().kind == st::ssh::AuthMethodKind::PublicKey);
        for (const auto& m : bastion->authMethods()) QVERIFY(m.kind != st::ssh::AuthMethodKind::Agent);  // IdentitiesOnly
    }

    // ---------------------------------------------------------------- ProxyJump
    void proxyJumpIsStructuralAndResolvesThroughHostBlocks() {
        MemoryFiles fs;
        const auto r = buildImport(parseText(kRealistic, "C:/c", options(fs)), options(fs));
        const auto* db = find(r, "prod-db");
        QCOMPARE(db->jumpChain.size(), std::size_t(1));
        const auto& hop = db->jumpChain[0];
        QCOMPARE(QString::fromStdString(hop.hop.host), QStringLiteral("bastion.example.com"));
        QCOMPARE(hop.hop.port, std::uint16_t(2222));
        QCOMPARE(QString::fromStdString(hop.hop.username), QStringLiteral("ops"));
        QCOMPARE(QString::fromStdString(hop.alias), QStringLiteral("bastion"));
        QCOMPARE(hop.identityFiles.size(), std::size_t(1));
        QVERIFY(hop.hop.authMethods.front().kind == st::ssh::AuthMethodKind::PublicKey);
        QCOMPARE(QString::fromStdString(db->proxyJumpText), QStringLiteral("bastion"));
    }
    void multipleJumpsIpv6UsersAndPorts() {
        MemoryFiles fs;
        const auto r = buildImport(parseText("Host t\n  HostName target\n  ProxyJump alice@j1.example.com:2200, [2001:db8::5]:2300 ,bob@j3\n", "C:/c", options(fs)), options(fs));
        const auto& chain = r.hosts[0].jumpChain;
        QCOMPARE(chain.size(), std::size_t(3));
        QCOMPARE(QString::fromStdString(chain[0].hop.username), QStringLiteral("alice"));
        QCOMPARE(chain[0].hop.port, std::uint16_t(2200));
        QCOMPARE(QString::fromStdString(chain[1].hop.host), QStringLiteral("2001:db8::5"));
        QCOMPARE(chain[1].hop.port, std::uint16_t(2300));
        QCOMPARE(QString::fromStdString(chain[2].hop.host), QStringLiteral("j3"));
    }
    void proxyJumpNoneAndMalformedValues() {
        MemoryFiles fs;
        auto r = buildImport(parseText("Host a\n  ProxyJump none\nHost b\n  ProxyJump bad host name\nHost c\n  ProxyJump h:99999\n", "C:/c", options(fs)), options(fs));
        QVERIFY(find(r, "a")->jumpChain.empty());
        QVERIFY(find(r, "a")->warnings.empty());
        QVERIFY(find(r, "b")->jumpChain.empty());
        QVERIFY(hasWarning(*find(r, "c"), "was not imported"));
    }

    // ---------------------------------------------------------------- forwards
    void forwardDirectivesParseIntoRules() {
        MemoryFiles fs;
        const auto r = buildImport(parseText(kRealistic, "C:/c", options(fs)), options(fs));
        const auto* db = find(r, "prod-db");
        QCOMPARE(db->forwards.size(), std::size_t(3));
        const auto& a = db->forwards[0].rule;
        QCOMPARE(a.kind, ForwardKind::Local);
        QCOMPARE(a.bindPort, std::uint16_t(15432));
        QCOMPARE(QString::fromStdString(a.bindAddress), QStringLiteral("127.0.0.1"));  // default stays on loopback
        QVERIFY(!a.allowExternalBind);
        QCOMPARE(QString::fromStdString(a.destHost), QStringLiteral("db.internal"));
        QCOMPARE(a.destPort, std::uint16_t(5432));
        QVERIFY(!a.enabled);  // imported rules never auto-start
        QCOMPARE(db->forwards[2].rule.kind, ForwardKind::Dynamic);
        QCOMPARE(db->forwards[2].rule.bindPort, std::uint16_t(1080));
    }
    void forwardBindAddressesAndIpv6() {
        std::string error;
        auto f = parseForward(ForwardKind::Local, {"[::1]:8080", "[2001:db8::1]:22"}, "h", error);
        QVERIFY2(f, error.c_str());
        QCOMPARE(QString::fromStdString(f->rule.bindAddress), QStringLiteral("::1"));
        QCOMPARE(QString::fromStdString(f->rule.destHost), QStringLiteral("2001:db8::1"));
        QVERIFY(!f->rule.allowExternalBind);
        auto all = parseForward(ForwardKind::Local, {"*:8080", "h:80"}, "h", error);
        QVERIFY(all);
        QVERIFY(all->rule.allowExternalBind);  // explicit in the file, but flagged to the user
        QVERIFY(!all->warnings.empty());
        auto lan = parseForward(ForwardKind::Dynamic, {"192.168.1.5:1080"}, "h", error);
        QVERIFY(lan && lan->rule.allowExternalBind && !lan->warnings.empty());
        auto remote = parseForward(ForwardKind::Remote, {"9000", "localhost:80"}, "h", error);
        QVERIFY(remote);
        QCOMPARE(remote->rule.bindAddress, std::string());
        QVERIFY(!parseForward(ForwardKind::Local, {"8080"}, "h", error));
        QVERIFY(!parseForward(ForwardKind::Local, {"8080", "nohostport"}, "h", error));
        QVERIFY(!parseForward(ForwardKind::Local, {"0", "h:1"}, "h", error));
        QVERIFY(!parseForward(ForwardKind::Local, {"evil.example.com:8080", "h:1"}, "h", error));
        QVERIFY(!parseForward(ForwardKind::Remote, {"9000"}, "h", error));  // -R port (dynamic remote) unsupported
        QVERIFY(!parseForward(ForwardKind::Dynamic, {"x"}, "h", error));
    }

    // ---------------------------------------------------------------- security: nothing is ever executed
    void proxyCommandAndLocalCommandAreParsedFlaggedAndNeverExecuted() {
        MemoryFiles fs;
        const auto r = buildImport(parseText(kRealistic, "C:/c", options(fs)), options(fs));
        const auto* legacy = find(r, "legacy");
        QVERIFY(legacy);
        QVERIFY(std::find(legacy->unsupported.begin(), legacy->unsupported.end(), "ProxyCommand") != legacy->unsupported.end());
        QVERIFY(std::find(legacy->unsupported.begin(), legacy->unsupported.end(), "LocalCommand") != legacy->unsupported.end());
        QVERIFY(hasWarning(*legacy, "ProxyCommand is never executed"));
        QVERIFY(hasWarning(*legacy, "LocalCommand is never executed"));
        QVERIFY(legacy->jumpChain.empty());
        QCOMPARE(legacy->authMethods().size(), std::size_t(2));  // pubkey no; kbd-interactive (default) and password
        QVERIFY(supportOf("proxycommand") == DirectiveSupport::Unsupported);
        QVERIFY(supportOf("localcommand") == DirectiveSupport::Unsupported);
        QVERIFY(supportOf("knownhostscommand") == DirectiveSupport::Unsupported);
        QVERIFY(supportOf("proxyjump") == DirectiveSupport::Imported);
        QVERIFY(supportOf("somethingnew") == DirectiveSupport::Unknown);
    }
    void matchExecIsNeverRunAndUnsupportedMatchBlocksAreSkipped() {
        MemoryFiles fs;
        const auto cfg = parseText("Host a\n  User base\nMatch exec \"touch C:/pwned\"\n  User evil\nMatch user root\n  User evil2\nMatch host a\n  Port 2200\nMatch all\n  ServerAliveInterval 5\n", "C:/c", options(fs));
        const auto r = buildImport(cfg, options(fs));
        const auto& a = r.hosts.at(0);
        QCOMPARE(QString::fromStdString(a.user), QStringLiteral("base"));
        QCOMPARE(a.port, std::uint16_t(2200));
        QCOMPARE(a.serverAliveIntervalSeconds, 5);
        QVERIFY(hasWarning(a, "Match exec is never executed"));
        QVERIFY(hasWarning(a, "'user' is not supported"));
        QVERIFY(!QFileInfo::exists("C:/pwned"));
    }
    void unsupportedAndUnknownKeywordsAreListed() {
        MemoryFiles fs;
        const auto r = buildImport(parseText("Host a\n  ControlMaster auto\n  FancyNewOption 1\n  ForwardAgent yes\n", "C:/c", options(fs)), options(fs));
        const auto& u = r.hosts[0].unsupported;
        QVERIFY(std::find(u.begin(), u.end(), "ControlMaster") != u.end());
        QVERIFY(std::find(u.begin(), u.end(), "FancyNewOption (unknown)") != u.end());
        QVERIFY(hasWarning(r.hosts[0], "ForwardAgent"));
    }
    void environmentVariablesAreNotExpanded() {
        MemoryFiles fs;
        fs.files["C:/Users/me/.ssh/x"] = "Host x\n";
        const auto cfg = parseText("Include ${HOME}/evil\nHost a\n  IdentityFile ${HOME}/key\n", "C:/Users/me/.ssh/config", options(fs));
        QVERIFY(std::any_of(cfg.diagnostics.begin(), cfg.diagnostics.end(), [](const Diagnostic& d) { return d.message.find("environment") != std::string::npos; }));
        QVERIFY(hasWarning(buildImport(cfg, options(fs)).hosts.at(0), "environment"));
        QCOMPARE(fs.reads, 0);
    }
    void invalidHostOrUserMakesACandidateNotImportable() {
        MemoryFiles fs;
        const auto r = buildImport(parseText("Host a\n  HostName \"bad host\"\nHost b\n  User -oProxyCommand=x\n", "C:/c", options(fs)), options(fs));
        QVERIFY(!find(r, "a")->importable);
        QVERIFY(!find(r, "b")->importable);
    }

    // ---------------------------------------------------------------- Include
    void includeInlinesFilesWhereTheyAppear() {
        MemoryFiles fs;
        fs.files["C:/Users/me/.ssh/config.d/10-a.conf"] = "Host a\n  HostName a.example.com\n";
        fs.files["C:/Users/me/.ssh/config.d/20-b.conf"] = "Host b\n  HostName b.example.com\n";
        fs.files["C:/Users/me/.ssh/config.d/readme.txt"] = "Host not-included\n";
        const auto cfg = parseText("Include config.d/*.conf\nHost *\n  User u\n", "C:/Users/me/.ssh/config", options(fs));
        const auto r = buildImport(cfg, options(fs));
        QCOMPARE(r.hosts.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(r.hosts[0].alias), QStringLiteral("a"));  // lexical order
        QCOMPARE(QString::fromStdString(r.hosts[1].alias), QStringLiteral("b"));
        QCOMPARE(QString::fromStdString(r.hosts[0].user), QStringLiteral("u"));
        QCOMPARE(QString::fromStdString(r.hosts[0].sourceFile), QStringLiteral("C:/Users/me/.ssh/config.d/10-a.conf"));
        QCOMPARE(cfg.files.size(), std::size_t(3));
    }
    void includeAtTheEndOfAHostBlockContinuesThatBlock() {
        MemoryFiles fs;
        fs.files["C:/Users/me/.ssh/extra"] = "  Port 2201\n";
        const auto r = buildImport(parseText("Host a\n  User x\n  Include extra\nHost b\n", "C:/Users/me/.ssh/config", options(fs)), options(fs));
        QCOMPARE(r.hosts[0].port, std::uint16_t(2201));
        QCOMPARE(r.hosts[1].port, std::uint16_t(22));
    }
    void nestedIncludeAndAbsoluteAndTildePaths() {
        MemoryFiles fs;
        fs.files["C:/Users/me/.ssh/a"] = "Include ~/.ssh/b\nHost a\n";
        fs.files["C:/Users/me/.ssh/b"] = "Include C:/shared/c\nHost b\n";
        fs.files["C:/shared/c"] = "Host c\n";
        const auto r = buildImport(parseText("Include a\n", "C:/Users/me/.ssh/config", options(fs)), options(fs));
        QCOMPARE(r.hosts.size(), std::size_t(3));
        QCOMPARE(QString::fromStdString(r.hosts[0].alias), QStringLiteral("c"));  // innermost first: textual order
    }
    void recursiveIncludeIsDetectedAndStopped() {
        MemoryFiles fs;
        fs.files["C:/Users/me/.ssh/a"] = "Include b\nHost a\n";
        fs.files["C:/Users/me/.ssh/b"] = "Include a\nHost b\n";
        const auto cfg = parseText("Include a\nInclude config\n", "C:/Users/me/.ssh/config", options(fs));
        int loops = 0;
        for (const auto& d : cfg.diagnostics) loops += d.message.find("loop") != std::string::npos;
        QVERIFY(loops >= 2);  // a <-> b, and the root including itself
        QCOMPARE(buildImport(cfg, options(fs)).hosts.size(), std::size_t(2));
    }
    void includeDepthIsLimited() {
        MemoryFiles fs;
        for (int i = 0; i < 12; ++i) {
            fs.files["C:/d/f" + std::to_string(i)] = "Include C:/d/f" + std::to_string(i + 1) + "\nHost h" + std::to_string(i) + "\n";
        }
        fs.files["C:/d/f12"] = "Host last\n";
        auto o = options(fs);
        o.maxIncludeDepth = 5;
        const auto cfg = parseText("Include C:/d/f0\n", "C:/d/root", o);
        QVERIFY(std::any_of(cfg.diagnostics.begin(), cfg.diagnostics.end(), [](const Diagnostic& d) { return d.message.find("deeper") != std::string::npos; }));
        QVERIFY(buildImport(cfg, o).hosts.size() < 12);
    }
    void missingIncludesAreReportedWithAUsefulMessage() {
        MemoryFiles fs;
        const auto cfg = parseText("Include nothing-here\nInclude none/*.conf\nHost a\n", "C:/Users/me/.ssh/config", options(fs));
        bool missing = false, noMatch = false;
        for (const auto& d : cfg.diagnostics) {
            missing = missing || (d.severity == Diagnostic::Severity::Warning && d.message.find("Cannot read included file") != std::string::npos && d.line == 1);
            noMatch = noMatch || (d.severity == Diagnostic::Severity::Info && d.message.find("matched no files") != std::string::npos);
        }
        QVERIFY(missing);
        QVERIFY(noMatch);
        QCOMPARE(buildImport(cfg, options(fs)).hosts.size(), std::size_t(1));  // the rest still imports
    }
    void oversizedIncludesAndTooManyFilesAreRejected() {
        MemoryFiles fs;
        fs.files["C:/Users/me/.ssh/big"] = std::string(5000, '#');
        auto o = options(fs);
        o.maxFileBytes = 1000;
        const auto cfg = parseText("Include big\nHost a\n", "C:/Users/me/.ssh/config", o);
        QVERIFY(std::any_of(cfg.diagnostics.begin(), cfg.diagnostics.end(), [](const Diagnostic& d) { return d.message.find("larger") != std::string::npos; }));
        MemoryFiles many;
        std::string root;
        for (int i = 0; i < 10; ++i) {
            many.files["C:/m/" + std::to_string(i)] = "Host h" + std::to_string(i) + "\n";
            root += "Include C:/m/" + std::to_string(i) + "\n";
        }
        auto o2 = options(many);
        o2.maxFiles = 4;
        const auto cfg2 = parseText(root, "C:/m/root", o2);
        QVERIFY(std::any_of(cfg2.diagnostics.begin(), cfg2.diagnostics.end(), [](const Diagnostic& d) { return d.message.find("Too many included files") != std::string::npos; }));
    }
    void aMissingRootFileIsAnError() {
        MemoryFiles fs;
        const auto cfg = parseFile("C:/nope/config", options(fs));
        QCOMPARE(cfg.diagnostics.size(), std::size_t(1));
        QVERIFY(cfg.diagnostics[0].severity == Diagnostic::Severity::Error);
        QVERIFY(buildImport(cfg, options(fs)).hosts.empty());
    }
    void theRealFileSystemIsUsedOnlyThroughTheDefaultAccess() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QDir().mkpath(dir.filePath("config.d"));
        const auto write = [&](const QString& rel, const char* text) {
            QFile f(dir.filePath(rel));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(text);
        };
        write("config", "Include config.d/*\nHost main\n  HostName main.example.com\n");
        write("config.d/one", "Host one\n  HostName one.example.com\n");
        write("config.d/two", "Host two\n  HostName two.example.com\n");
        ParseOptions o;
        o.homeDirectory = dir.path().toStdString();
        o.includeBase = dir.path().toStdString();
        const auto cfg = parseFile(dir.filePath("config").toStdString(), o);
        const auto r = buildImport(cfg, o);
        QCOMPARE(r.hosts.size(), std::size_t(3));
        QCOMPARE(QString::fromStdString(r.hosts[0].alias), QStringLiteral("one"));
    }
};

QTEST_APPLESS_MAIN(OpenSshConfigTest)
#include "test_openssh_config.moc"

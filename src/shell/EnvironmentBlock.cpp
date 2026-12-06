#include "shell/EnvironmentBlock.h"

#include <algorithm>
#include <cwctype>

namespace st::shell {

namespace {

std::wstring upper(const std::wstring& s) {
    std::wstring u = s;
    for (wchar_t& c : u) {
        c = static_cast<wchar_t>(std::towupper(c));
    }
    return u;
}

}  // namespace

std::vector<EnvVar> parseEnvironmentBlock(const wchar_t* block) {
    std::vector<EnvVar> vars;
    if (block == nullptr) {
        return vars;
    }
    for (const wchar_t* p = block; *p != L'\0';) {
        const std::wstring entry(p);
        p += entry.size() + 1;
        // A leading '=' marks hidden entries such as "=C:=C:\dir"; the name starts after it.
        const std::size_t eq = entry.find(L'=', entry.empty() || entry[0] != L'=' ? 0 : 1);
        if (eq == std::wstring::npos) {
            continue;
        }
        vars.emplace_back(entry.substr(0, eq), entry.substr(eq + 1));
    }
    return vars;
}

EnvironmentResult buildEnvironmentBlock(std::vector<EnvVar> base, const std::vector<EnvOverride>& overrides) {
    EnvironmentResult r;
    for (const EnvOverride& o : overrides) {
        if (o.name.empty() || o.name.find_first_of(std::wstring(L"=\0", 2)) != std::wstring::npos) {
            r.error = "invalid environment variable name";
            return r;
        }
        if (o.value && o.value->find(L'\0') != std::wstring::npos) {
            r.error = "environment variable value contains a NUL character";
            return r;
        }
        const std::wstring key = upper(o.name);
        std::erase_if(base, [&](const EnvVar& v) { return upper(v.first) == key; });
        if (o.value) {
            base.emplace_back(o.name, *o.value);
        }
    }
    std::sort(base.begin(), base.end(), [](const EnvVar& a, const EnvVar& b) { return upper(a.first) < upper(b.first); });
    for (const EnvVar& v : base) {
        r.block.insert(r.block.end(), v.first.begin(), v.first.end());
        r.block.push_back(L'=');
        r.block.insert(r.block.end(), v.second.begin(), v.second.end());
        r.block.push_back(L'\0');
    }
    if (r.block.empty()) {
        r.block.push_back(L'\0');  // an empty block is still "\0\0"
    }
    r.block.push_back(L'\0');
    r.ok = true;
    return r;
}

}  // namespace st::shell

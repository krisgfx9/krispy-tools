#include "update_core.h"
#include "update_json.h"
#include <map>
#include <vector>

namespace updates {
bool ParseVersion(const std::string& text, Version& out) {
    size_t pos = !text.empty() && text[0] == 'v' ? 1 : 0;
    unsigned parts[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        size_t start = pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            unsigned digit = (unsigned)(text[pos++] - '0');
            if (parts[i] > (65535U - digit) / 10) return false;
            parts[i] = parts[i] * 10 + digit;
        }
        if (start == pos || (pos - start > 1 && text[start] == '0')) return false;
        if (i != 2 && (pos >= text.size() || text[pos++] != '.')) return false;
    }
    if (pos != text.size()) return false;
    out = { parts[0], parts[1], parts[2] };
    return true;
}

bool Newer(const Version& a, const Version& b) {
    if (a.major != b.major) return a.major > b.major;
    if (a.minor != b.minor) return a.minor > b.minor;
    return a.patch > b.patch;
}

std::string VersionText(const Version& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

bool ValidDigest(const std::string& digest, std::string& hex) {
    hex.clear();
    if (digest.size() != 71 || digest.compare(0, 7, "sha256:") != 0) return false;
    for (size_t i = 7; i < digest.size(); ++i) {
        char c = digest[i];
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        if (!((c >= 'a' && c <= 'f') || (c >= '0' && c <= '9'))) return false;
        hex += c;
    }
    return true;
}

bool AllowedDownloadUrl(const std::wstring& url) {
    // Exact hosts only, including the slash: no userinfo, port, or lookalike domains.
    for (const wchar_t* host : { L"https://github.com/", L"https://release-assets.githubusercontent.com/",
                                 L"https://objects.githubusercontent.com/" }) {
        if (url.compare(0, std::char_traits<wchar_t>::length(host), host) == 0 &&
            url.find(L'\r') == std::wstring::npos && url.find(L'\n') == std::wstring::npos &&
            url.find(L'#') == std::wstring::npos) return true;
    }
    return false;
}

bool CheckSchedule::Due(std::uint64_t now) const {
    // A clock moved backwards must not disable checking indefinitely.
    return now >= nextAutomatic || nextAutomatic - now > 24 * 60 * 60;
}
bool CheckSchedule::ManualAllowed(std::uint64_t now) const {
    bool serverAllows = now >= retryAfter || retryAfter - now > 24 * 60 * 60;
    return serverAllows && (!lastAttempt || now < lastAttempt || now - lastAttempt >= 60);
}
void CheckSchedule::Finished(std::uint64_t now, bool success, std::uint64_t serverRetry) {
    lastAttempt = now;
    retryAfter = serverRetry > now ? serverRetry : 0;
    nextAutomatic = now + (success ? 24 * 60 * 60 : 60 * 60);
    if (retryAfter > nextAutomatic) nextAutomatic = retryAfter;
}

namespace {
using json::Json;
using json::Parser;

bool AssetSize(const Json& value, std::uint64_t& out) {
    if (value.text.empty()) return false;
    out = 0;
    for (char c : value.text) {
        if (c < '0' || c > '9' || out > (MaxDownloadBytes - (unsigned)(c - '0')) / 10) return false;
        out = out * 10 + c - '0';
    }
    return out > 0 && out <= MaxDownloadBytes;
}
}

ReleaseResult ParseRelease(const std::string& json, const Version& current, ReleaseInfo& out) {
    out = {};
    Json root;
    if (!Parser(json).Parse(root)) return ReleaseResult::Invalid;
    const Json* tag = root.Get("tag_name", Json::String);
    const Json* draft = root.Get("draft", Json::Boolean);
    const Json* pre = root.Get("prerelease", Json::Boolean);
    const Json* page = root.Get("html_url", Json::String);
    const Json* assets = root.Get("assets", Json::Array);
    if (!tag || !draft || !pre || !page || !assets || !ParseVersion(tag->text, out.version)) return ReleaseResult::Invalid;
    out.tag = tag->text;
    out.page = std::string("https://github.com/") + Repository + "/releases/tag/" + out.tag;
    if (out.page != page->text) { out = {}; return ReleaseResult::Invalid; }
    if (draft->boolean || pre->boolean || !Newer(out.version, current)) { out = {}; return ReleaseResult::NoUpdate; }
    std::string name = "BatteryHub-Setup-" + VersionText(out.version) + ".exe";
    std::string base = std::string("https://github.com/") + Repository + "/releases/download/" + out.tag + "/";
    unsigned matches = 0, sumsMatches = 0, signatureMatches = 0;
    for (const Json& asset : assets->array) {
        const Json* assetName = asset.Get("name", Json::String);
        if (!assetName) continue;
        // The signed checksum list and its signature: small files at their exact release URLs.
        for (bool signature : { false, true }) {
            const char* file = signature ? "SHA256SUMS.txt.sig" : "SHA256SUMS.txt";
            if (assetName->text != file) continue;
            ++(signature ? signatureMatches : sumsMatches);
            const Json* state = asset.Get("state", Json::String);
            const Json* url = asset.Get("browser_download_url", Json::String);
            const Json* size = asset.Get("size", Json::Number);
            std::uint64_t bytes = 0;
            if (state && state->text == "uploaded" && url && url->text == base + file && size && AssetSize(*size, bytes) &&
                bytes <= (signature ? 1024u : 64u * 1024)) {
                (signature ? out.signatureUrl : out.sumsUrl) = url->text;
                (signature ? out.signatureSize : out.sumsSize) = bytes;
            }
        }
        if (assetName->text != name) continue;
        ++matches;
        const Json* state = asset.Get("state", Json::String);
        const Json* url = asset.Get("browser_download_url", Json::String);
        const Json* digest = asset.Get("digest", Json::String);
        const Json* size = asset.Get("size", Json::Number);
        std::string expected = std::string("https://github.com/") + Repository + "/releases/download/" + out.tag + "/" + name;
        std::string hash;
        std::uint64_t bytes = 0;
        if (state && state->text == "uploaded" && url && url->text == expected &&
            digest && ValidDigest(digest->text, hash) && size && AssetSize(*size, bytes)) {
            out.download = url->text;
            out.sha256 = hash;
            out.size = bytes;
        }
    }
    if (matches != 1) { out.download.clear(); out.sha256.clear(); out.size = 0; }
    if (sumsMatches != 1) { out.sumsUrl.clear(); out.sumsSize = 0; }
    if (signatureMatches != 1) { out.signatureUrl.clear(); out.signatureSize = 0; }
    return ReleaseResult::Available;
}

bool ScoopInstall(const std::wstring& executable) {
    // Split into folder names, lower-case, either slash.
    std::vector<std::wstring> parts(1);
    for (wchar_t c : executable) {
        if (c == L'\\' || c == L'/') { parts.emplace_back(); continue; }
        parts.back() += (c >= L'A' && c <= L'Z') ? (wchar_t)(c - L'A' + L'a') : c;
    }
    // <root>\apps\<app>\<version or current>\BatteryHub.exe, where <root> is "scoop" or the app is "batteryhub".
    for (size_t i = 1; i + 3 < parts.size(); ++i) {
        if (parts[i] != L"apps" || parts[i + 1].empty() || parts[i + 2].empty() || i + 4 != parts.size()) continue;
        if (parts[i - 1] == L"scoop" || parts[i + 1] == L"batteryhub") return true;
    }
    return false;
}
}

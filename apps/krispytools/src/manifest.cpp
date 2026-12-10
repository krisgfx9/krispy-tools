#include "manifest.h"

#include "update_json.h"

namespace hub {
namespace {

using updates::json::Json;

const char* const kIds[kEntries] = { "krispytools", "batteryhub", "nowplaying", "volumemixer", "pomodoro", "todo" };

bool Size(const Json& value, std::uint64_t& out) {
    if (value.text.empty() || value.text.size() > 12) return false;
    out = 0;
    for (char c : value.text) {
        if (c < '0' || c > '9') return false;
        out = out * 10 + (unsigned)(c - '0');
    }
    return out > 0 && out <= updates::MaxDownloadBytes;
}

bool Hex64(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

// {"asset": name, "url": base + name, "sha256": hex, "size": n} with the expected name.
bool ReadAsset(const Json* entry, const std::string& base, const std::string& expectedName, Asset& out) {
    if (!entry) return false;
    const Json* name = entry->Get("asset", Json::String);
    const Json* url = entry->Get("url", Json::String);
    const Json* sha = entry->Get("sha256", Json::String);
    const Json* size = entry->Get("size", Json::Number);
    Asset a;
    if (!name || !url || !sha || !size || name->text != expectedName || url->text != base + expectedName ||
        !Hex64(sha->text) || !Size(*size, a.size)) return false;
    a.name = name->text;
    a.url = url->text;
    a.sha256 = sha->text;
    out = a;
    return true;
}

}  // namespace

const char* AssetPrefix(int app) {
    switch (app) {
        case 0: return "KrispyTools";
        case 1: return "BatteryHub";
        case 2: return "NowPlaying";
        case 3: return "VolumeMixer";
        case 4: return "Pomodoro";
        case 5: return "Todo";
    }
    return "";
}

std::string ZipName(int app, const updates::Version& v) {
    return std::string(AssetPrefix(app)) + "-" + updates::VersionText(v) + "-portable.zip";
}

std::string SetupName(int app, const updates::Version& v) {
    return std::string(AssetPrefix(app)) + "-Setup-" + updates::VersionText(v) + ".exe";
}

int AppFromId(const std::string& id) {
    for (int i = 0; i < kEntries; ++i)
        if (id == kIds[i]) return i;
    return -1;
}

bool ParseIdList(const std::string& text, std::vector<int>& out) {
    out.clear();
    if (text == "all") {
        for (int a = kFirstApp; a <= kLastApp; ++a) out.push_back(a);
        return true;
    }
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t comma = text.find(',', pos);
        std::string id = text.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        int app = AppFromId(id);
        if (app < kFirstApp || app > kLastApp) return false;
        bool seen = false;
        for (int a : out) seen |= a == app;
        if (!seen) out.push_back(app);
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return !out.empty();
}

bool ParseManifest(const std::string& text, Manifest& out) {
    out = {};
    Json root;
    if (!updates::json::Parser(text).Parse(root)) return false;
    const Json* format = root.Get("format", Json::Number);
    const Json* tag = root.Get("tag", Json::String);
    const Json* sums = root.Get("sums", Json::String);
    const Json* signature = root.Get("signature", Json::String);
    const Json* apps = root.Get("apps", Json::Object);
    updates::Version release;
    if (!format || format->text != "1" || !tag || !sums || !signature || !apps ||
        !updates::ParseVersion(tag->text, release) || tag->text[0] != 'v') return false;
    Manifest m;
    m.tag = tag->text;
    m.base = std::string("https://github.com/") + updates::Repository + "/releases/download/" + m.tag + "/";
    if (sums->text != m.base + "SHA256SUMS.txt" || signature->text != m.base + "SHA256SUMS.txt.sig") return false;
    m.sumsUrl = sums->text;
    m.signatureUrl = signature->text;
    for (int app = 0; app < kEntries; ++app) {
        const Json* entry = apps->Get(kIds[app], Json::Object);
        const Json* version = entry ? entry->Get("version", Json::String) : nullptr;
        AppRelease r;
        if (!version || !updates::ParseVersion(version->text, r.version) || version->text[0] == 'v') continue;
        // The hub ships as its setup; every app as a portable zip.
        std::string name = app == 0 ? SetupName(app, r.version) : ZipName(app, r.version);
        if (!ReadAsset(entry, m.base, name, r.zip)) continue;
        if (app == 1) {
            const Json* setup = entry->Get("setup", Json::Object);
            if (setup && !ReadAsset(setup, m.base, SetupName(app, r.version), r.setup)) continue;
        }
        r.present = true;
        m.apps[app] = r;
    }
    out = m;
    return true;
}

Target Decide(int app, const Facts& f) {
    Target t;
    const wchar_t* id = app == 1 ? L"batteryhub" : app == 2 ? L"nowplaying" : app == 3 ? L"volumemixer" : app == 4 ? L"pomodoro"
                      : app == 5 ? L"todo" : L"krispytools";
    auto same = [](const std::wstring& a, const std::wstring& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            wchar_t x = a[i], y = b[i];
            if (x >= L'A' && x <= L'Z') x += 32;
            if (y >= L'A' && y <= L'Z') y += 32;
            if (x == L'/') x = L'\\';
            if (y == L'/') y = L'\\';
            if (x != y) return false;
        }
        return true;
    };
    auto trim = [](std::wstring d) {
        while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
        return d;
    };
    std::wstring inno = app == 1 ? trim(f.innoDir) : L"";
    bool innoUsable = !inno.empty() && f.innoHasExe;
    // 1. Where the hub put it before (a moved or re-pointed install key wins over the defaults).
    if (!f.keyDir.empty() && f.keyDirHasExe) {
        t.dir = trim(f.keyDir);
        t.installed = true;
        t.inno = innoUsable && same(t.dir, inno);
    } else if (innoUsable) {
        // 2. An existing BatteryHub-Setup install: manage BatteryHub where it is.
        t.dir = inno;
        t.installed = true;
        t.inno = true;
    } else {
        // 3. Per user, no administrator rights: %LOCALAPPDATA%\Programs\KrispyTools\<id>.
        t.dir = trim(f.defaultRoot) + L"\\" + id;
        t.installed = f.defaultHasExe;
        return t;
    }
    // A folder this account cannot write (BatteryHub installed for all users) is updated by its own setup.
    if (t.inno && (f.innoAllUsers || !f.innoWritable)) t.method = Method::Setup;
    return t;
}

bool UpdateAvailable(const std::string& installed, const AppRelease& latest) {
    updates::Version current;
    return latest.present && updates::ParseVersion(installed, current) && updates::Newer(latest.version, current);
}

}  // namespace hub

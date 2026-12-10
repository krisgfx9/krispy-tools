// Krispy Tools hub: the release manifest, version comparison and where an app is installed.
#include "../apps/krispytools/src/manifest.h"

#include <cassert>
#include <cstdio>
#include <string>

namespace {

const std::string kBase = "https://github.com/krisgfx9/Wireless-Device-Battery-Monitor/releases/download/v1.4.0/";
const std::string kHash = std::string(64, 'a');

std::string Entry(const std::string& version, const std::string& asset, const std::string& extra = "",
                  const std::string& url = "") {
    return "{\"version\":\"" + version + "\",\"asset\":\"" + asset + "\",\"url\":\"" + (url.empty() ? kBase + asset : url) +
           "\",\"sha256\":\"" + kHash + "\",\"size\":1234" + extra + "}";
}

std::string Manifest(const std::string& apps, const std::string& tag = "v1.4.0", const std::string& sums = "") {
    return "{\"format\":1,\"tag\":\"" + tag + "\",\"sums\":\"" + (sums.empty() ? kBase + "SHA256SUMS.txt" : sums) +
           "\",\"signature\":\"" + kBase + "SHA256SUMS.txt.sig\",\"apps\":{" + apps + "}}";
}

std::string AllApps() {
    return "\"krispytools\":" + Entry("1.4.0", "KrispyTools-Setup-1.4.0.exe") +
           ",\"batteryhub\":" + Entry("1.4.0", "BatteryHub-1.4.0-portable.zip",
                                      ",\"setup\":{\"asset\":\"BatteryHub-Setup-1.4.0.exe\",\"url\":\"" + kBase +
                                      "BatteryHub-Setup-1.4.0.exe\",\"sha256\":\"" + kHash + "\",\"size\":99}") +
           ",\"nowplaying\":" + Entry("1.3.2", "NowPlaying-1.3.2-portable.zip") +
           ",\"volumemixer\":" + Entry("1.4.0", "VolumeMixer-1.4.0-portable.zip");
}

void TestManifest() {
    hub::Manifest m;
    assert(hub::ParseManifest(Manifest(AllApps()), m));
    assert(m.tag == "v1.4.0" && m.base == kBase && m.sumsUrl == kBase + "SHA256SUMS.txt");
    for (int a = 0; a < 4; ++a) assert(m.apps[a].present);
    assert(m.apps[0].zip.name == "KrispyTools-Setup-1.4.0.exe");
    assert(m.apps[1].zip.name == "BatteryHub-1.4.0-portable.zip" && m.apps[1].zip.size == 1234 && m.apps[1].zip.sha256 == kHash);
    assert(m.apps[1].setup.Valid() && m.apps[1].setup.size == 99);
    // An app may lag behind the release: its own version names its asset.
    assert(m.apps[2].version.major == 1 && m.apps[2].version.minor == 3 && m.apps[2].version.patch == 2);
    assert(!m.apps[3].setup.Valid());

    // Whole-file rejections: bad JSON, format, tag, sums or signature URL outside the release.
    assert(!hub::ParseManifest("", m));
    assert(!hub::ParseManifest("{\"format\":1}", m));
    assert(!hub::ParseManifest(Manifest(AllApps(), "1.4.0"), m));        // tag needs the v
    assert(!hub::ParseManifest(Manifest(AllApps(), "v1.4"), m));
    assert(!hub::ParseManifest(Manifest(AllApps(), "v1.4.0", "https://evil.example/SHA256SUMS.txt"), m));
    std::string other = Manifest(AllApps());
    other.replace(other.find("\"format\":1"), 10, "\"format\":2");
    assert(!hub::ParseManifest(other, m));
    assert(!hub::ParseManifest(Manifest(AllApps()) + "x", m));
    std::string duplicate = Manifest(AllApps());
    duplicate.replace(duplicate.find("{\"format\""), 1, "{\"tag\":\"v1.4.0\",");
    assert(!hub::ParseManifest(duplicate, m));

    // Per-entry rejections leave the others alone.
    auto one = [&](const std::string& entry) {
        hub::Manifest r;
        assert(hub::ParseManifest(Manifest("\"nowplaying\":" + entry), r));
        return r.apps[2].present;
    };
    assert(one(Entry("1.4.0", "NowPlaying-1.4.0-portable.zip")));
    assert(!one(Entry("1.4.1", "NowPlaying-1.4.0-portable.zip")));                      // name/version mismatch
    assert(!one(Entry("v1.4.0", "NowPlaying-v1.4.0-portable.zip")));                    // version without v
    assert(!one(Entry("1.4.0", "BatteryHub-1.4.0-portable.zip")));                      // another app's asset
    assert(!one(Entry("1.4.0", "NowPlaying-1.4.0-portable.zip", "", "https://github.com/x/y/NowPlaying-1.4.0-portable.zip")));
    assert(!one(Entry("1.4.0", "NowPlaying-1.4.0-portable.zip", "",
                      "https://github.com/krisgfx9/Wireless-Device-Battery-Monitor/releases/download/v1.3.0/NowPlaying-1.4.0-portable.zip")));
    std::string upper = Entry("1.4.0", "NowPlaying-1.4.0-portable.zip");
    upper.replace(upper.find(kHash), 1, "A");
    assert(!one(upper));                                                                // hash must be lower-case hex
    std::string zero = Entry("1.4.0", "NowPlaying-1.4.0-portable.zip");
    zero.replace(zero.find("1234"), 4, "0");
    assert(!one(zero));
    std::string huge = Entry("1.4.0", "NowPlaying-1.4.0-portable.zip");
    huge.replace(huge.find("1234"), 4, "999999999999");
    assert(!one(huge));
    std::string text = Entry("1.4.0", "NowPlaying-1.4.0-portable.zip");
    text.replace(text.find("1234"), 4, "\"1234\"");
    assert(!one(text));
    // Unknown ids are ignored (a newer release may add apps).
    assert(hub::ParseManifest(Manifest("\"newapp\":" + Entry("1.0.0", "NewApp-1.0.0-portable.zip")), m) && !m.apps[1].present);
    // BatteryHub's setup entry, when present, must be right too.
    hub::Manifest bad;
    std::string wrongSetup = Manifest("\"batteryhub\":" + Entry("1.4.0", "BatteryHub-1.4.0-portable.zip",
                                       ",\"setup\":{\"asset\":\"BatteryHub-Setup-1.3.0.exe\",\"url\":\"" + kBase +
                                       "BatteryHub-Setup-1.3.0.exe\",\"sha256\":\"" + kHash + "\",\"size\":99}"));
    assert(hub::ParseManifest(wrongSetup, bad) && !bad.apps[1].present);
}

void TestNamesAndIds() {
    updates::Version v{ 2, 0, 11 };
    assert(hub::ZipName(1, v) == "BatteryHub-2.0.11-portable.zip");
    assert(hub::ZipName(2, v) == "NowPlaying-2.0.11-portable.zip");
    assert(hub::ZipName(3, v) == "VolumeMixer-2.0.11-portable.zip");
    assert(hub::ZipName(4, v) == "Pomodoro-2.0.11-portable.zip");
    assert(hub::ZipName(5, v) == "Todo-2.0.11-portable.zip");
    assert(hub::AppFromId("pomodoro") == 4 && hub::AppFromId("todo") == 5 && hub::AppFromId("to-do") == -1);
    assert(hub::SetupName(0, v) == "KrispyTools-Setup-2.0.11.exe");
    assert(hub::AppFromId("volumemixer") == 3 && hub::AppFromId("krispytools") == 0 && hub::AppFromId("VolumeMixer") == -1);
    std::vector<int> ids;
    assert(hub::ParseIdList("batteryhub,nowplaying,volumemixer", ids) && ids == std::vector<int>({ 1, 2, 3 }));
    assert(hub::ParseIdList("volumemixer,batteryhub,volumemixer", ids) && ids == std::vector<int>({ 3, 1 }));
    assert(hub::ParseIdList("all", ids) && (ids == std::vector<int>{ 1, 2, 3, 4, 5 }));
    assert(!hub::ParseIdList("", ids));
    assert(!hub::ParseIdList("krispytools", ids));  // the hub is not installed through itself
    assert(!hub::ParseIdList("batteryhub,", ids));
    assert(!hub::ParseIdList("batteryhub,foo", ids));
}

void TestVersions() {
    hub::AppRelease r;
    r.present = true;
    r.version = { 1, 4, 0 };
    assert(hub::UpdateAvailable("1.3.9", r));
    assert(hub::UpdateAvailable("0.9.12", r));
    assert(!hub::UpdateAvailable("1.4.0", r));
    assert(!hub::UpdateAvailable("1.10.0", r));  // numeric, not text order
    assert(!hub::UpdateAvailable("", r));        // unknown installed version: never offered as an update
    assert(!hub::UpdateAvailable("1.4", r));
    r.version = { 1, 10, 0 };
    assert(hub::UpdateAvailable("1.9.0", r));
    r.present = false;
    assert(!hub::UpdateAvailable("1.0.0", r));
}

void TestDecide() {
    const std::wstring root = L"C:\\Users\\u\\AppData\\Local\\Programs\\KrispyTools";
    hub::Facts f;
    f.defaultRoot = root + L"\\";
    // Nothing installed: per user, under the hub's folder.
    auto t = hub::Decide(2, f);
    assert(t.dir == root + L"\\nowplaying" && t.method == hub::Method::Zip && !t.inno && !t.installed);
    f.defaultHasExe = true;
    assert(hub::Decide(2, f).installed);
    f.defaultHasExe = false;
    // The install key wins when its exe is there.
    f.keyDir = L"D:\\Apps\\NowPlaying\\";
    f.keyDirHasExe = true;
    t = hub::Decide(2, f);
    assert(t.dir == L"D:\\Apps\\NowPlaying" && t.installed && !t.inno);
    // A stale key (exe gone) falls back to the default folder.
    f.keyDirHasExe = false;
    assert(hub::Decide(2, f).dir == root + L"\\nowplaying");

    // BatteryHub installed by BatteryHub-Setup (per user): updated in place from the zip.
    hub::Facts b;
    b.defaultRoot = root;
    b.innoDir = L"C:\\Users\\u\\AppData\\Local\\Programs\\BatteryHub\\";
    b.innoHasExe = true;
    b.innoWritable = true;
    t = hub::Decide(1, b);
    assert(t.dir == L"C:\\Users\\u\\AppData\\Local\\Programs\\BatteryHub" && t.inno && t.installed && t.method == hub::Method::Zip);
    // Installed for all users (Program Files): its own signed setup does the update.
    b.innoAllUsers = true;
    b.innoWritable = false;
    t = hub::Decide(1, b);
    assert(t.inno && t.method == hub::Method::Setup);
    // A per-user install in a folder this account cannot write: also the setup.
    b.innoAllUsers = false;
    assert(hub::Decide(1, b).method == hub::Method::Setup);
    // The Inno location is only for BatteryHub.
    assert(!hub::Decide(2, b).inno && hub::Decide(2, b).dir == root + L"\\nowplaying");
    // The Inno entry without an exe (deleted by hand): a fresh per-user install.
    b.innoHasExe = false;
    t = hub::Decide(1, b);
    assert(!t.inno && !t.installed && t.dir == root + L"\\batteryhub");
    // The hub's key pointing at the same Inno folder (case and slashes differ): still the Inno install.
    b.innoHasExe = true;
    b.innoWritable = true;
    b.keyDir = L"c:/users/u/appdata/local/programs/batteryhub";
    b.keyDirHasExe = true;
    t = hub::Decide(1, b);
    assert(t.inno && t.method == hub::Method::Zip && t.installed);
    // The key pointing elsewhere (moved by the hub earlier): that folder, not managed by Inno.
    b.keyDir = root + L"\\batteryhub";
    t = hub::Decide(1, b);
    assert(!t.inno && t.dir == root + L"\\batteryhub");
}

}  // namespace

int main() {
    TestManifest();
    TestNamesAndIds();
    TestVersions();
    TestDecide();
    std::puts("Krispy Tools manifest tests passed (manifest, names, ids, versions, install folders).");
}

#pragma once
// The release manifest (krispy-tools.json, attached to every GitHub release) and the hub's install decisions.
// No Windows calls here, so tests/krispy_manifest_test.cpp covers all of it. Format: docs/krispy-tools.md.
#include <cstdint>
#include <string>
#include <vector>

#include "update_core.h"

namespace hub {

// The apps the hub manages, in display order (krispy::AppId values 1..5; 0 is the hub itself).
constexpr int kFirstApp = 1, kLastApp = 5, kEntries = kLastApp + 1;

// One downloadable file of a release.
struct Asset {
    std::string name, url, sha256;  // sha256: 64 lower-case hex digits
    std::uint64_t size = 0;
    bool Valid() const { return !name.empty() && sha256.size() == 64 && size > 0; }
};

struct AppRelease {
    bool present = false;
    updates::Version version;
    Asset zip;    // the portable zip the hub installs (the hub's own entry: its setup)
    Asset setup;  // BatteryHub only: its Inno setup, for a BatteryHub installed for all users
};

struct Manifest {
    std::string tag;                  // v1.2.3
    std::string base;                 // https://github.com/<repo>/releases/download/<tag>/
    std::string sumsUrl, signatureUrl;
    AppRelease apps[kEntries];        // by krispy::AppId
};

// Asset names: <Prefix>-<version>-portable.zip; the hub (and BatteryHub's setup): <Prefix>-Setup-<version>.exe.
const char* AssetPrefix(int app);
std::string ZipName(int app, const updates::Version& v);
std::string SetupName(int app, const updates::Version& v);
// "batteryhub" -> 1; -1 when unknown.
int AppFromId(const std::string& id);
// "batteryhub,nowplaying" or "all" -> app numbers (1..5), in order, no duplicates. False on an unknown id.
bool ParseIdList(const std::string& text, std::vector<int>& out);

// Strict: every URL must be base + its asset name, names must match the version, hashes well formed.
// An entry that fails is left out (present = false); a bad tag or sums/signature URL rejects the whole file.
bool ParseManifest(const std::string& json, Manifest& out);

// Where an app lives (or will) and how the hub installs it there.
enum class Method { Zip, Setup };
struct Facts {
    std::wstring keyDir;         // HKCU\Software\KrispyTools\Apps\<id> InstallDir, if any
    bool keyDirHasExe = false;
    std::wstring innoDir;        // BatteryHub-Setup's InstallLocation (BatteryHub only), if any
    bool innoHasExe = false, innoAllUsers = false, innoWritable = false;
    std::wstring defaultRoot;    // %LOCALAPPDATA%\Programs\KrispyTools (or the test root)
    bool defaultHasExe = false;  // <defaultRoot>\<id>\<exe> exists (installed, install key lost)
};
struct Target {
    std::wstring dir;
    Method method = Method::Zip;
    bool inno = false;      // an existing BatteryHub-Setup install: its uninstaller removes it
    bool installed = false; // the exe is there
};
Target Decide(int app, const Facts& facts);

// True when the hub should offer `latest` over `installed` (missing installed version = unknown, so no).
bool UpdateAvailable(const std::string& installed, const AppRelease& latest);

}  // namespace hub

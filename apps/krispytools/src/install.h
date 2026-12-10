#pragma once
// Installing, updating and removing the suite's apps (see docs/krispy-tools.md, "Install and update").
#include <windows.h>

#include <atomic>
#include <functional>
#include <string>

#include "manifest.h"

namespace hub {

// Where the hub works. Normally the real places; KRISPY_TOOLS_TEST_ROOT=<folder> moves everything into that
// folder and under HKCU\Software\KrispyTools\Test (no BatteryHub-Setup detection) so tests never touch a real
// install. --manifest <file> reads the manifest and its assets from a local folder instead of GitHub.
struct Environment {
    std::wstring programs;       // %LOCALAPPDATA%\Programs\KrispyTools
    std::wstring data;           // %LOCALAPPDATA%\KrispyTools (downloads)
    std::wstring appsKey;        // Software\KrispyTools\Apps
    std::wstring runKey;         // Software\Microsoft\Windows\CurrentVersion\Run
    std::wstring localManifest;  // --manifest
    bool test = false;
    bool startApps = true;       // start an app after a fresh install (--no-start: off)
};
Environment& Env();
void InitEnvironment(const std::wstring& localManifest, bool startApps);

struct AppState {
    Target target;
    std::wstring exe;      // target.dir\<exe>
    std::string version;   // installed version, "" when unknown or not installed
    bool running = false;  // its main window exists
    bool startup = false;  // its Run value starts this exe
};
AppState Query(int app);

const wchar_t* DisplayName(int app);
const wchar_t* RunValueName(int app);
bool SetStartup(int app, bool on);
bool StartApp(int app);
// Starts the app if needed, then asks it for its settings menu.
bool OpenSettings(int app);

struct Job {
    std::atomic<bool> cancelled{ false };
    std::atomic<unsigned> percent{ 0 };
    std::function<void(const std::wstring&)> status;  // called on the worker thread
};

bool FetchManifest(Manifest& out, std::wstring& error, Job& job);
// Installs `app` or updates it to the manifest's version (a no-op when current).
bool InstallApp(int app, const Manifest& m, Job& job, std::wstring& error);
bool UninstallApp(int app, Job& job, std::wstring& error);
// Downloads and checks the hub's own setup and starts it (silent update of KrispyTools.exe); the hub then exits.
bool UpdateHub(const Manifest& m, Job& job, std::wstring& error);

}  // namespace hub

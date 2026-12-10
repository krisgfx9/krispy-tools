// Installing, updating and removing the apps. Every download is checked twice before it is used: its SHA-256 and
// size must match the manifest, and that hash must be listed for that exact file name in the release's
// SHA256SUMS.txt signed with the release key (update_signature.h). The manifest itself is not trusted.
//
// Zips are extracted with Windows' own tar.exe (bsdtar, in System32 since Windows 10 1803): no zip code in the hub.
// Portable zips are flat (files only); folders in a zip are ignored.
#include "install.h"

#include <shellapi.h>
#include <shlobj.h>

#include <vector>

#include "app_version.h"
#include "i18n.h"
#include "krispy_sync.h"
#include "update_download.h"
#include "update_signature.h"

namespace hub {
namespace {

using krispy::AppId;

constexpr const wchar_t* kInnoKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{7E0B5C2A-3F4D-4C8E-9B61-2D5A8F1C4E93}_is1";
constexpr const wchar_t* kOldSuffix = L".krispy-old";

Environment g_env;

std::wstring EnvVar(const wchar_t* name) {
    wchar_t buf[32768];
    DWORD n = GetEnvironmentVariableW(name, buf, ARRAYSIZE(buf));
    return n && n < ARRAYSIZE(buf) ? std::wstring(buf, n) : L"";
}

bool FileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring AppKey(int app) { return g_env.appsKey + L"\\" + krispy::IdText(static_cast<AppId>(app)); }

std::wstring RegText(HKEY root, const std::wstring& key, const wchar_t* value, REGSAM view = 0) {
    HKEY h;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ | view, &h) != ERROR_SUCCESS) return L"";
    wchar_t buf[2048]{};
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    LSTATUS s = RegGetValueW(h, nullptr, value, RRF_RT_REG_SZ, nullptr, buf, &bytes);
    RegCloseKey(h);
    return s == ERROR_SUCCESS ? buf : L"";
}

void SetRegText(const std::wstring& key, const wchar_t* value, const std::wstring& text) {
    RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), value, REG_SZ, text.c_str(), (DWORD)((text.size() + 1) * sizeof(wchar_t)));
}

std::string Narrow(const std::wstring& w) {
    std::string out;
    for (wchar_t c : w) {
        if (c > 127) return "";
        out += (char)c;
    }
    return out;
}

std::wstring Wide(const std::string& s) { return updates::Widen(s); }

// BatteryHub-Setup's own record: where it installed BatteryHub, for whom, and its uninstaller.
struct InnoInstall {
    std::wstring dir, uninstall;
    bool allUsers = false;
};
InnoInstall FindInno() {
    InnoInstall out;
    if (g_env.test) return out;
    for (bool all : { false, true })
        for (REGSAM view : { KEY_WOW64_64KEY, KEY_WOW64_32KEY }) {
            std::wstring dir = RegText(all ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, kInnoKey, L"InstallLocation", view);
            if (dir.empty()) continue;
            out.dir = dir;
            out.uninstall = RegText(all ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, kInnoKey, L"UninstallString", view);
            out.allUsers = all;
            return out;
        }
    return out;
}

bool Writable(const std::wstring& dir) {
    std::wstring probe = dir + L"\\~krispy-write-test.tmp";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

std::string FileVersion(const std::wstring& exe) {
    DWORD ignored = 0, bytes = GetFileVersionInfoSizeW(exe.c_str(), &ignored);
    if (!bytes || bytes > 1024 * 1024) return "";
    std::vector<unsigned char> data(bytes);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT size = 0;
    if (!GetFileVersionInfoW(exe.c_str(), 0, bytes, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", (void**)&info, &size) || size < sizeof(*info)) return "";
    updates::Version v{ HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS) };
    return v.major || v.minor || v.patch ? updates::VersionText(v) : "";  // 0.0.0 = a development build
}

std::wstring Unquoted(const std::wstring& command) {
    if (command.empty()) return L"";
    if (command[0] == L'"') {
        size_t end = command.find(L'"', 1);
        return command.substr(1, end == std::wstring::npos ? std::wstring::npos : end - 1);
    }
    size_t space = command.find(L' ');
    return command.substr(0, space);
}

bool SamePath(const std::wstring& a, const std::wstring& b) { return !a.empty() && _wcsicmp(a.c_str(), b.c_str()) == 0; }

// The long form of a path that exists (8.3 names such as KRISTI~1 expanded), or the path as it is.
std::wstring LongPath(const std::wstring& path) {
    wchar_t buf[32768];
    DWORD n = GetLongPathNameW(path.c_str(), buf, ARRAYSIZE(buf));
    return n && n < ARRAYSIZE(buf) ? std::wstring(buf, n) : path;
}

bool InDir(const std::wstring& fileIn, const std::wstring& dirIn) {
    std::wstring file = LongPath(fileIn), dir = LongPath(dirIn);
    return file.size() > dir.size() + 1 && _wcsnicmp(file.c_str(), dir.c_str(), dir.size()) == 0 && file[dir.size()] == L'\\';
}

void Status(Job& job, const std::wstring& text) {
    if (job.status) job.status(text);
}

// Removes a folder the hub created (downloads), with everything in it.
void RemoveTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            std::wstring path = dir + L"\\" + name;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                RemoveTree(path);
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                RemoveDirectoryW(path.c_str());
            else {
                SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(path.c_str());
            }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryW(dir.c_str());
}

bool RunAndWait(const std::wstring& exe, const std::wstring& args, DWORD timeout, DWORD& code, bool shell = false) {
    code = (DWORD)-1;
    HANDLE process = nullptr;
    if (shell) {  // ShellExecute: a setup or uninstaller that asks for administrator rights gets the UAC prompt
        SHELLEXECUTEINFOW info{ sizeof(info) };
        info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        info.lpFile = exe.c_str();
        info.lpParameters = args.c_str();
        info.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&info) || !info.hProcess) return false;
        process = info.hProcess;
    } else {
        std::wstring command = L"\"" + exe + L"\" " + args;
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
            return false;
        CloseHandle(pi.hThread);
        process = pi.hProcess;
    }
    bool done = WaitForSingleObject(process, timeout) == WAIT_OBJECT_0 && GetExitCodeProcess(process, &code);
    CloseHandle(process);
    return done;
}

// Closes the app if this copy of it (in `dir`) runs: the suite's Quit event, then WM_CLOSE for builds from before the
// suite. Another copy elsewhere (a portable one) is left alone: its files are not the ones being replaced.
bool StopApp(int app, const std::wstring& dir, bool& wasRunning, std::wstring& error) {
    wasRunning = false;
    HWND w = krispy::FindApp(static_cast<AppId>(app));
    if (!w) return true;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE p = pid ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!p) return true;
    wchar_t image[32768];
    DWORD size = ARRAYSIZE(image);
    bool ours = QueryFullProcessImageNameW(p, 0, image, &size) && InDir(std::wstring(image, size), dir);
    if (!ours) {
        CloseHandle(p);
        return true;
    }
    wasRunning = true;
    krispy::Post(static_cast<AppId>(app), krispy::Event::Quit, AppId::Hub);
    bool gone = WaitForSingleObject(p, 4000) == WAIT_OBJECT_0;
    if (!gone) {
        if ((w = krispy::FindApp(static_cast<AppId>(app)))) PostMessageW(w, WM_CLOSE, 0, 0);
        gone = WaitForSingleObject(p, 20000) == WAIT_OBJECT_0;
    }
    CloseHandle(p);
    if (!gone) error = TF(L"{app} did not close. Close it and try again.", { { L"app", DisplayName(app) } });
    return gone;
}

bool Extract(const std::wstring& zip, const std::wstring& into) {
    std::wstring tar = EnvVar(L"SystemRoot") + L"\\System32\\tar.exe";
    DWORD code = 1;
    if (!FileExists(tar) || !CreateDirectoryW(into.c_str(), nullptr)) return false;
    return RunAndWait(tar, L"-xf \"" + zip + L"\" -C \"" + into + L"\"", 120000, code) && code == 0;
}

std::vector<std::wstring> FilesIn(const std::wstring& dir) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) out.push_back(fd.cFileName);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return out;
}

// Moves every file of `from` into `to`, keeping the replaced ones as *.krispy-old until all moved; on a failure the
// old files come back.
bool ReplaceFiles(const std::wstring& from, const std::wstring& to, const std::vector<std::wstring>& names) {
    if (SHCreateDirectoryExW(nullptr, to.c_str(), nullptr) != ERROR_SUCCESS && GetLastError() != ERROR_ALREADY_EXISTS &&
        GetFileAttributesW(to.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    struct Moved { std::wstring dst; bool hadOld; };
    std::vector<Moved> moved;
    bool ok = true;
    for (const auto& name : names) {
        std::wstring dst = to + L"\\" + name, old = dst + kOldSuffix;
        DeleteFileW(old.c_str());
        bool hadOld = FileExists(dst);
        if (hadOld && !MoveFileExW(dst.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) { ok = false; break; }
        if (!MoveFileExW((from + L"\\" + name).c_str(), dst.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
            if (hadOld) MoveFileExW(old.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
            ok = false;
            break;
        }
        moved.push_back({ dst, hadOld });
    }
    for (const auto& m : moved) {
        std::wstring old = m.dst + kOldSuffix;
        if (ok) DeleteFileW(old.c_str());
        else if (m.hadOld) MoveFileExW(old.c_str(), m.dst.c_str(), MOVEFILE_REPLACE_EXISTING);
        else DeleteFileW(m.dst.c_str());
    }
    return ok;
}

void WriteInstallKey(int app, const std::wstring& dir, const std::string& version, const std::vector<std::wstring>& files) {
    std::wstring key = AppKey(app);
    SetRegText(key, L"InstallDir", dir);
    SetRegText(key, L"Version", Wide(version));
    std::wstring multi;
    for (const auto& f : files) multi += f + L'\0';
    multi += L'\0';
    RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"Files", REG_MULTI_SZ, multi.data(), (DWORD)(multi.size() * sizeof(wchar_t)));
}

std::vector<std::wstring> InstalledFiles(int app) {
    std::vector<std::wstring> out;
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, AppKey(app).c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return out;
    std::vector<wchar_t> buf(16384, 0);
    DWORD bytes = (DWORD)(buf.size() - 2) * sizeof(wchar_t);
    if (RegGetValueW(h, nullptr, L"Files", RRF_RT_REG_MULTI_SZ, nullptr, buf.data(), &bytes) == ERROR_SUCCESS)
        for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) {
            std::wstring name = p;
            if (name.find_first_of(L"\\/:") == std::wstring::npos && name != L"." && name != L"..") out.push_back(name);
        }
    RegCloseKey(h);
    return out;
}

// Reads a release file: from GitHub, or from the --manifest folder (by its asset name).
bool FetchText(const std::string& url, std::uint64_t limit, Job& job, std::string& out) {
    out.clear();
    if (!g_env.localManifest.empty()) {
        size_t slash = url.rfind('/');
        std::wstring dir = g_env.localManifest.substr(0, g_env.localManifest.find_last_of(L"\\/") + 1);
        HANDLE h = CreateFileW((dir + Wide(url.substr(slash + 1))).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size;
        bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && (std::uint64_t)size.QuadPart <= limit;
        DWORD got = 0;
        if (ok) {
            out.resize((size_t)size.QuadPart);
            ok = ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
        }
        CloseHandle(h);
        return ok;
    }
    updates::Transfer t;
    t.agent = L"KrispyTools/" WB_VERSION_WSTRING;
    t.cancelled = &job.cancelled;
    return updates::GetText(url, 0, limit, t, out);
}

bool FetchFile(const Asset& asset, const std::wstring& path, Job& job) {
    if (!g_env.localManifest.empty()) {
        std::wstring dir = g_env.localManifest.substr(0, g_env.localManifest.find_last_of(L"\\/") + 1);
        if (!CopyFileW((dir + Wide(asset.name)).c_str(), path.c_str(), TRUE)) return false;
        job.percent = 100;
        if (updates::VerifyFile(path, asset.sha256, asset.size)) return true;
        DeleteFileW(path.c_str());
        return false;
    }
    updates::Transfer t;
    t.agent = L"KrispyTools/" WB_VERSION_WSTRING;
    t.cancelled = &job.cancelled;
    t.progress = &job.percent;
    return updates::DownloadFile(Wide(asset.url), asset.size, asset.sha256, path, t);
}

// The release key's word on `asset`: its hash is in the signed SHA256SUMS.txt. Development builds also accept
// KRISPY_TOOLS_TEST_KEY (a public key, base64), so local tests can sign their own files.
bool SignedRelease(const Manifest& m, const Asset& asset, Job& job) {
    std::string sums, signature;
    if (!FetchText(m.sumsUrl, updates::MaxSumsBytes, job, sums) ||
        !FetchText(m.signatureUrl, updates::MaxSignatureBytes, job, signature)) return false;
    if (updates::SignedFile(sums, signature, asset.name, asset.sha256)) return true;
    std::string testKey = Narrow(EnvVar(L"KRISPY_TOOLS_TEST_KEY")), listed;
    return !appversion::official && !testKey.empty() && updates::VerifySignature(sums, signature, testKey) &&
           updates::SignedHash(sums, asset.name, listed) && listed == asset.sha256;
}

std::wstring NewWorkFolder() {
    std::wstring root = g_env.data + L"\\downloads";
    SHCreateDirectoryExW(nullptr, root.c_str(), nullptr);
    return updates::NewDownloadDirectoryIn(root);
}

// Downloads and checks `asset` into a new work folder; returns the file, or empty with `error` set.
std::wstring Download(int app, const Manifest& m, const Asset& asset, Job& job, std::wstring& work, std::wstring& error) {
    Status(job, TF(L"Checking the signature of {app}...", { { L"app", DisplayName(app) } }));
    if (!SignedRelease(m, asset, job)) {
        error = job.cancelled ? T(L"Cancelled.")
                              : TF(L"The signature of {app} could not be checked, so it was not installed.", { { L"app", DisplayName(app) } });
        return L"";
    }
    work = NewWorkFolder();
    if (work.empty()) {
        error = T(L"Could not create a download folder.");
        return L"";
    }
    Status(job, TF(L"Downloading {app}...", { { L"app", DisplayName(app) } }));
    job.percent = 0;
    std::wstring file = work + L"\\" + Wide(asset.name);
    if (!FetchFile(asset, file, job)) {
        error = job.cancelled ? T(L"Cancelled.")
                              : TF(L"{app} could not be downloaded or did not match its signature.", { { L"app", DisplayName(app) } });
        return L"";
    }
    return file;
}

void Changed() { krispy::PostAll(krispy::Event::AppsChanged, AppId::Hub); }

}  // namespace

Environment& Env() { return g_env; }

void InitEnvironment(const std::wstring& localManifest, bool startApps) {
    std::wstring test = EnvVar(L"KRISPY_TOOLS_TEST_ROOT");
    std::wstring local = EnvVar(L"LOCALAPPDATA");
    g_env.test = !test.empty();
    g_env.programs = g_env.test ? test + L"\\Programs" : local + L"\\Programs\\KrispyTools";
    g_env.data = g_env.test ? test + L"\\Data" : local + L"\\KrispyTools";
    g_env.appsKey = g_env.test ? L"Software\\KrispyTools\\Test\\Apps" : krispy::kInstallKey;
    g_env.runKey = g_env.test ? L"Software\\KrispyTools\\Test\\Run" : L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    g_env.localManifest = localManifest;
    g_env.startApps = startApps;
}

const wchar_t* DisplayName(int app) {
    switch (app) {
        case 1: return L"BatteryHub";
        case 2: return T(L"Now Playing");
        case 3: return T(L"Volume Mixer");
        case 4: return T(L"Pomodoro");
        case 5: return T(L"To-do");
    }
    return L"Krispy Tools";
}

// BatteryHub keeps the value name of its single-app days, so its own "Start with Windows" item agrees.
const wchar_t* RunValueName(int app) {
    switch (app) {
        case 1: return L"WirelessBattery";
        case 2: return L"KrispyNowPlaying";
        case 3: return L"KrispyVolumeMixer";
        case 4: return L"KrispyPomodoro";
        case 5: return L"KrispyTodo";
    }
    return L"";
}

AppState Query(int app) {
    AppState s;
    const wchar_t* exe = krispy::ExeName(static_cast<AppId>(app));
    Facts f;
    f.keyDir = RegText(HKEY_CURRENT_USER, AppKey(app), L"InstallDir");
    f.keyDirHasExe = !f.keyDir.empty() && FileExists(f.keyDir + L"\\" + exe);
    InnoInstall inno = app == 1 ? FindInno() : InnoInstall{};
    if (!inno.dir.empty()) {
        f.innoDir = inno.dir;
        while (f.innoDir.size() > 3 && f.innoDir.back() == L'\\') f.innoDir.pop_back();
        f.innoHasExe = FileExists(f.innoDir + L"\\" + exe);
        f.innoAllUsers = inno.allUsers;
        f.innoWritable = f.innoHasExe && Writable(f.innoDir);
    }
    f.defaultRoot = g_env.programs;
    f.defaultHasExe = FileExists(g_env.programs + L"\\" + krispy::IdText(static_cast<AppId>(app)) + L"\\" + exe);
    s.target = Decide(app, f);
    s.exe = s.target.dir + L"\\" + exe;
    if (s.target.installed) {
        s.version = FileVersion(s.exe);
        if (s.version.empty() && f.keyDirHasExe) s.version = Narrow(RegText(HKEY_CURRENT_USER, AppKey(app), L"Version"));
        if (s.version.empty() && s.target.inno)
            s.version = Narrow(RegText(inno.allUsers ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, kInnoKey, L"DisplayVersion"));
    }
    s.running = krispy::Running(static_cast<AppId>(app));
    s.startup = s.target.installed && SamePath(Unquoted(RegText(HKEY_CURRENT_USER, g_env.runKey, RunValueName(app))), s.exe);
    return s;
}

bool SetStartup(int app, bool on) {
    AppState s = Query(app);
    if (!s.target.installed) return false;
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, g_env.runKey.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;
    LSTATUS r;
    if (on) {
        std::wstring v = L"\"" + s.exe + L"\"";
        r = RegSetValueExW(k, RunValueName(app), 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        r = RegDeleteValueW(k, RunValueName(app));
        if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
    }
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

bool StartApp(int app) {
    AppState s = Query(app);
    if (!s.target.installed) return false;
    std::wstring command = L"\"" + s.exe + L"\"";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(s.exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, s.target.dir.c_str(), &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool OpenSettings(int app) {
    auto id = static_cast<AppId>(app);
    if (!krispy::Running(id)) {
        if (!StartApp(app)) return false;
        for (int i = 0; i < 100 && !krispy::Running(id); ++i) Sleep(50);
    }
    HWND w = krispy::FindApp(id);
    if (!w) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    AllowSetForegroundWindow(pid);  // so its menu can take the focus
    return krispy::Post(id, krispy::Event::OpenSettings, AppId::Hub);
}

bool FetchManifest(Manifest& out, std::wstring& error, Job& job) {
    Status(job, T(L"Checking for updates..."));
    std::string text;
    std::string url = std::string("https://github.com/") + updates::Repository + "/releases/latest/download/krispy-tools.json";
    bool ok = false;
    if (!g_env.localManifest.empty()) {
        // The local file's own name, whatever it is.
        std::wstring name = g_env.localManifest.substr(g_env.localManifest.find_last_of(L"\\/") + 1);
        ok = FetchText("x/" + Narrow(name), 256 * 1024, job, text);
    } else {
        ok = FetchText(url, 256 * 1024, job, text);
    }
    if (!ok) {
        error = job.cancelled ? T(L"Cancelled.") : T(L"Could not get the latest release from GitHub. Check your Internet connection and try again.");
        return false;
    }
    if (!ParseManifest(text, out)) {
        error = T(L"The release information is not valid. Please try again later.");
        return false;
    }
    return true;
}

bool InstallApp(int app, const Manifest& m, Job& job, std::wstring& error) {
    const AppRelease& r = m.apps[app];
    if (!r.present) {
        error = TF(L"This release has no download for {app}.", { { L"app", DisplayName(app) } });
        return false;
    }
    AppState s = Query(app);
    std::string version = updates::VersionText(r.version);
    if (s.target.installed && !UpdateAvailable(s.version, r) && !s.version.empty()) return true;  // current already
    bool setup = s.target.method == Method::Setup;
    if (setup && !r.setup.Valid()) {
        error = T(L"BatteryHub is installed for all users. Update it from BatteryHub's own menu.");
        return false;
    }
    std::wstring work;
    std::wstring file = Download(app, m, setup ? r.setup : r.zip, job, work, error);
    bool ok = false, wasRunning = false;
    if (!file.empty() && setup) {
        // BatteryHub installed for all users: its own setup, which asks for administrator rights.
        Status(job, TF(L"Installing {app}...", { { L"app", DisplayName(app) } }));
        DWORD code = 1;
        ok = StopApp(app, s.target.dir, wasRunning, error) &&
             RunAndWait(file, L"/SILENT /SUPPRESSMSGBOXES /NORESTART /ALLUSERS /WBUPDATE=1", 15 * 60000, code, true) && code == 0;
        if (!ok && error.empty()) error = TF(L"{app} could not be updated.", { { L"app", DisplayName(app) } });
    } else if (!file.empty()) {
        Status(job, TF(L"Installing {app}...", { { L"app", DisplayName(app) } }));
        std::wstring staging = work + L"\\files";
        std::vector<std::wstring> files;
        if (!Extract(file, staging) || !FileExists(staging + L"\\" + krispy::ExeName(static_cast<AppId>(app)))) {
            error = TF(L"The download of {app} could not be unpacked.", { { L"app", DisplayName(app) } });
        } else if (StopApp(app, s.target.dir, wasRunning, error)) {
            files = FilesIn(staging);
            ok = ReplaceFiles(staging, s.target.dir, files);
            if (!ok) error = TF(L"The files of {app} could not be replaced. Your current version was kept.", { { L"app", DisplayName(app) } });
        }
        if (ok) {
            // Keep earlier files in the list too (a file a newer zip dropped is still removed on uninstall).
            for (const auto& f : InstalledFiles(app)) {
                bool listed = false;
                for (const auto& g : files) listed |= _wcsicmp(f.c_str(), g.c_str()) == 0;
                if (!listed && FileExists(s.target.dir + L"\\" + f)) files.push_back(f);
            }
            WriteInstallKey(app, s.target.dir, version, files);
            // BatteryHub-Setup's entry in Apps & features shows the version now installed.
            if (s.target.inno && !FindInno().allUsers) SetRegText(kInnoKey, L"DisplayVersion", Wide(version));
        }
    }
    if (!work.empty()) RemoveTree(work);
    if (ok && setup) {
        AppState now = Query(app);
        WriteInstallKey(app, now.target.dir, version, InstalledFiles(app));
    }
    // Start it again if it ran; a fresh install starts too (unless --no-start).
    if (ok && (wasRunning || (!s.target.installed && g_env.startApps)) && !krispy::Running(static_cast<AppId>(app))) StartApp(app);
    if (ok) Changed();
    return ok;
}

bool UninstallApp(int app, Job& job, std::wstring& error) {
    AppState s = Query(app);
    if (!s.target.installed) {
        RegDeleteTreeW(HKEY_CURRENT_USER, AppKey(app).c_str());
        return true;
    }
    Status(job, TF(L"Removing {app}...", { { L"app", DisplayName(app) } }));
    bool wasRunning = false;
    if (!StopApp(app, s.target.dir, wasRunning, error)) return false;
    if (s.startup) SetStartup(app, false);
    if (s.target.inno) {
        // Installed by BatteryHub-Setup: its uninstaller removes it (and its Apps & features entry).
        InnoInstall inno = FindInno();
        std::wstring exe = Unquoted(inno.uninstall);
        DWORD code = 1;
        if (exe.empty() || !FileExists(exe) ||
            !RunAndWait(exe, L"/SILENT /SUPPRESSMSGBOXES /NORESTART", 10 * 60000, code, true) || code != 0) {
            error = T(L"BatteryHub's uninstaller did not finish.");
            return false;
        }
    } else {
        std::vector<std::wstring> files = InstalledFiles(app);
        if (files.empty()) files.push_back(krispy::ExeName(static_cast<AppId>(app)));
        for (const auto& f : files) {
            std::wstring path = s.target.dir + L"\\" + f;
            if (FileExists(path) && !DeleteFileW(path.c_str())) {
                error = TF(L"{app} could not be removed completely.", { { L"app", DisplayName(app) } });
                return false;
            }
            DeleteFileW((path + kOldSuffix).c_str());
        }
        RemoveDirectoryW(s.target.dir.c_str());  // only when nothing else is left in it
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, AppKey(app).c_str());
    Changed();
    return true;
}

bool UpdateHub(const Manifest& m, Job& job, std::wstring& error) {
    const AppRelease& r = m.apps[0];
    if (!r.present) return true;
    std::wstring work;
    std::wstring file = Download(0, m, r.zip, job, work, error);
    if (file.empty()) {
        if (!work.empty()) RemoveTree(work);
        return false;
    }
    // Not waited for: the setup closes this hub (CloseApplications) and starts it again (/KRISPYUPDATE=1).
    // The download folder goes with the next run's cleanup.
    std::wstring args = L"/SILENT /SUPPRESSMSGBOXES /NORESTART /KRISPYUPDATE=1";
    if ((INT_PTR)ShellExecuteW(nullptr, L"open", file.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL) <= 32) {
        RemoveTree(work);
        error = T(L"The Krispy Tools update could not be started.");
        return false;
    }
    return true;
}

}  // namespace hub

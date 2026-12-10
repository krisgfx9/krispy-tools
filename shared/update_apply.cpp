#include "update_apply.h"
#include "update_win.h"
#include "i18n.h"
#include <shellapi.h>
#include <objbase.h>
#include <vector>

namespace updates {
std::wstring QuoteArgument(const std::wstring& argument) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : argument) {
        if (c == L'\\') { ++slashes; continue; }
        if (c == L'\"') out.append(slashes * 2 + 1, L'\\');
        else out.append(slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    out += L'\"';
    return out;
}

namespace {
constexpr const wchar_t* PendingKey = L"Software\\WirelessBattery\\Updates";

std::wstring Wide(const std::string& text) { return std::wstring(text.begin(), text.end()); }

bool Launch(const std::wstring& executable, const std::wstring& arguments, bool elevate, HANDLE* process) {
    if (process) *process = nullptr;
    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) return false;
    SHELLEXECUTEINFOW info{ sizeof(info) };
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    info.lpVerb = elevate ? L"runas" : L"open";
    info.lpFile = executable.c_str();
    info.lpParameters = arguments.empty() ? nullptr : arguments.c_str();
    info.nShow = SW_SHOWNORMAL;
    bool launched = ShellExecuteExW(&info) != FALSE;
    DWORD error = launched ? ERROR_SUCCESS : GetLastError();
    if (launched && process && !info.hProcess) {
        launched = false;
        error = ERROR_INVALID_HANDLE;
    }
    if (launched && process) *process = info.hProcess;
    else if (info.hProcess) CloseHandle(info.hProcess);
    if (SUCCEEDED(com)) CoUninitialize();
    SetLastError(error);
    return launched;
}

void LogLine(const char* text) {
    wchar_t local[32768];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, ARRAYSIZE(local));
    if (!n || n >= ARRAYSIZE(local)) return;
    std::wstring directory = std::wstring(local) + L"\\WirelessBattery";
    CreateDirectoryW(directory.c_str(), nullptr);
    HANDLE log = CreateFileW((directory + L"\\update.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME time;
    GetSystemTime(&time);
    char line[160];
    int length = wsprintfA(line, "%04u-%02u-%02u %02u:%02u:%02u UTC %s\r\n",
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, text);
    DWORD written;
    WriteFile(log, line, length, &written, nullptr);
    CloseHandle(log);
}

bool InstalledVersion(const std::wstring& exe, const Version& expected) {
    DWORD ignored = 0, bytes = GetFileVersionInfoSizeW(exe.c_str(), &ignored);
    if (!bytes || bytes > 1024 * 1024) return false;
    std::vector<unsigned char> data(bytes);
    if (!GetFileVersionInfoW(exe.c_str(), 0, bytes, data.data())) return false;
    VS_FIXEDFILEINFO* info = nullptr;
    UINT size = 0;
    return VerQueryValueW(data.data(), L"\\", (void**)&info, &size) && size >= sizeof(*info) &&
        HIWORD(info->dwFileVersionMS) == expected.major && LOWORD(info->dwFileVersionMS) == expected.minor &&
        HIWORD(info->dwFileVersionLS) == expected.patch;
}

std::wstring ReadPending(const wchar_t* name) {
    wchar_t value[128] = {};
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, PendingKey, name, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) return {};
    return value;
}

void WritePending(const wchar_t* name, const std::wstring& value) {
    RegSetKeyValueW(HKEY_CURRENT_USER, PendingKey, name, REG_SZ, value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
}

void ClearPending() {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, PendingKey, L"PendingVersion");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, PendingKey, L"PendingFolder");
}

// Deletes the downloaded setup of a finished update. `folder` must be one of the app's own 32-hex download folders.
void DeleteDownload(const std::wstring& folder) {
    if (folder.size() != 32) return;
    for (wchar_t c : folder)
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return;
    std::wstring root = DownloadRoot();
    if (root.empty()) return;
    std::wstring directory = root + L"\\" + folder;
    DeleteFileW((directory + L"\\update-setup.exe").c_str());
    RemoveDirectoryW(directory.c_str());  // non-recursive: unknown files keep the folder
}
}

bool StartApply(HWND owner, const std::wstring& installer, const ReleaseInfo& release, HANDLE* process) {
    if (process) *process = nullptr;
    auto target = ExecutablePath();
    auto installed = FindInstallation(target);
    // Keep the verified installer locked against replacement until Windows has mapped it into the setup process.
    HANDLE guard = CreateFileW(installer.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!installed.valid || !release.CanInstall() || guard == INVALID_HANDLE_VALUE || !VerifyFile(installer, release.sha256, release.size)) {
        if (guard != INVALID_HANDLE_VALUE) CloseHandle(guard);
        MessageBoxW(owner, T(L"The update or installation could not be verified. Please use the official release page."),
            T(L"BatteryHub update"), MB_OK | MB_ICONINFORMATION);
        return false;
    }
    size_t slash = installer.find_last_of(L'\\');
    std::wstring folder = slash == std::wstring::npos ? L"" : installer.substr(0, slash);
    folder = folder.substr(folder.find_last_of(L'\\') + 1);
    // Setup closes this instance (PrepareToInstall runs "--quit"), installs, and then starts BatteryHub again
    // with --update-finished; that new instance reports the result (ReportFinishedUpdate).
    WritePending(L"PendingVersion", Wide(VersionText(release.version)));
    WritePending(L"PendingFolder", folder);
    std::wstring arguments = L"/SP- /SILENT /NORESTART /RESTARTEXITCODE=3010 /WBUPDATE=1 /WBRELAUNCH=1 /DIR=" +
        QuoteArgument(installed.directory) + (installed.allUsers ? L" /ALLUSERS" : L" /CURRENTUSER");
    bool launched = Launch(installer, arguments, installed.allUsers, process);
    CloseHandle(guard);
    if (!launched) {
        ClearPending();
        MessageBoxW(owner, T(L"The update was cancelled or could not start. Your current version was kept."),
            T(L"BatteryHub update"), MB_OK | MB_ICONINFORMATION);
        return false;
    }
    return true;
}

const wchar_t* SetupExited(HANDLE process, const std::wstring& installer) {
    // Setup ended while this instance is still running, so it never closed the app: the update did not happen.
    DWORD code = 1;
    if (!GetExitCodeProcess(process, &code)) code = 1;
    char text[64];
    wsprintfA(text, "installer exit=%lu", code);
    LogLine(text);
    ClearPending();
    if (!installer.empty()) DeleteFileW(installer.c_str());
    if (code == 3010) return L"Windows needs to restart before this update is complete. Your computer will not restart automatically.";
    if (code != 0) return L"The update did not finish. You may need to rerun the installer from the official release page.";
    return nullptr;
}

const wchar_t* ReportFinishedUpdate(const wchar_t* commandLine) {
    const wchar_t* flag = commandLine ? wcsstr(commandLine, L"--update-finished=") : nullptr;
    std::wstring expected = ReadPending(L"PendingVersion"), folder = ReadPending(L"PendingFolder");
    if (!flag || expected.empty()) return nullptr;  // not started by an update this app began
    bool setupDone = flag[18] == L'1';
    ClearPending();
    DeleteDownload(folder);
    LogLine(setupDone ? "installer exit=0" : "installer exit=1 (setup did not complete)");
    if (!setupDone) return L"The update did not finish. You may need to rerun the installer from the official release page.";
    std::string ascii;
    for (wchar_t c : expected) ascii += c < 128 ? (char)c : '?';
    Version version;
    if (!ParseVersion(ascii, version) || !InstalledVersion(ExecutablePath(), version)) return L"Setup finished, but the new version could not be confirmed. Please check the installed version.";
    return nullptr;
}

int RunApplyMode(int argc, wchar_t** argv) {
    // Versions up to 1.1.2 ran a temporary copy of the app with --apply-update; updates now start setup directly.
    if (argc < 2 || wcscmp(argv[1], L"--apply-update") != 0) return -1;
    return 2;
}
}

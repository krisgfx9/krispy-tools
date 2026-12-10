#pragma once
// What every small tray-only Krispy app needs and nothing more: its exe path, Start with Windows, the install key the
// hub reads, the tray icon's first-start move out of the hidden overflow, the taskbar's light/dark theme for menus and
// icons, and --quit. Header-only (inline), so an app pays only for what it calls. Used by Pomodoro and To-do.
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <string>

#include "app_version.h"
#include "krispy_sync.h"

namespace tray_basics {

constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

inline std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, ARRAYSIZE(buf));
    return std::wstring(buf, n < ARRAYSIZE(buf) ? n : 0);
}

inline DWORD LoadDword(const wchar_t* name, DWORD def) {
    DWORD v = def, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, krispy::kSettingsKey, name, RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS) v = def;
    return v;
}

inline void SaveDword(const wchar_t* name, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, krispy::kSettingsKey, name, REG_DWORD, &v, sizeof(v));
}

inline bool AutostartEnabled(const wchar_t* runValue) {
    wchar_t buf[MAX_PATH * 2];
    DWORD sz = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, runValue, RRF_RT_REG_SZ, nullptr, buf, &sz) != ERROR_SUCCESS) return false;
    return _wcsicmp(buf, (L"\"" + ExePath() + L"\"").c_str()) == 0;
}

inline void SetAutostart(const wchar_t* runValue, bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring v = L"\"" + ExePath() + L"\"";
        RegSetValueExW(k, runValue, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, runValue);
    }
    RegCloseKey(k);
}

// HKCU\Software\KrispyTools\Apps\<id>: where this copy lives and its version, for the hub.
inline void RegisterInstall(krispy::AppId self) {
    std::wstring key = std::wstring(krispy::kInstallKey) + L"\\" + krispy::IdText(self);
    std::wstring dir = ExePath();
    size_t slash = dir.find_last_of(L'\\');
    if (slash != std::wstring::npos) dir.resize(slash);
    std::wstring ver = appversion::wide;
    RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"InstallDir", REG_SZ, dir.c_str(), (DWORD)((dir.size() + 1) * sizeof(wchar_t)));
    RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"Version", REG_SZ, ver.c_str(), (DWORD)((ver.size() + 1) * sizeof(wchar_t)));
}

inline bool LightTaskbar() {
    DWORD v = 0, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v != 0;
}

// Dark or light native menus (uxtheme's SetPreferredAppMode / FlushMenuThemes, by ordinal).
inline void ApplyMenuTheme(bool light) {
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    using FlushMenuThemesFn = void(WINAPI*)();
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static auto setMode = ux ? (SetPreferredAppModeFn)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(135)) : nullptr;
    static auto flush = ux ? (FlushMenuThemesFn)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(136)) : nullptr;
    if (setMode) setMode(light ? 3 : 2);
    if (flush) flush();
}

// ---- tray icon ----------------------------------------------------------------------------------

struct Tray {
    HWND wnd = nullptr;
    UINT id = 1, callback = WM_APP + 1;
    bool added = false;

    bool Call(DWORD msg, HICON icon, const std::wstring& tip) {
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = wnd;
        nid.uID = id;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        nid.uCallbackMessage = callback;
        nid.hIcon = icon;
        lstrcpynW(nid.szTip, tip.c_str(), ARRAYSIZE(nid.szTip));
        bool ok = Shell_NotifyIconW(msg, &nid) != FALSE;
        if (ok && msg == NIM_ADD) {
            nid.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &nid);
        }
        return ok;
    }
    // While Explorer is busy (sign-in) NIM_ADD can time out although the icon was added, and NIM_MODIFY fails for an
    // icon the shell no longer has, so each one falls back to the other.
    void Show(HICON icon, const std::wstring& tip) {
        if (Call(added ? NIM_MODIFY : NIM_ADD, icon, tip)) { added = true; return; }
        added = Call(added ? NIM_ADD : NIM_MODIFY, icon, tip);
        if (added) {
            NOTIFYICONDATAW nid{ sizeof(nid) };
            nid.hWnd = wnd;
            nid.uID = id;
            nid.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &nid);
        }
    }
    // A Windows notification from the icon (a click on it comes back as NIN_BALLOONUSERCLICK).
    void Notify(const std::wstring& title, const std::wstring& text, bool sound = true) {
        if (!added) return;
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = wnd;
        nid.uID = id;
        nid.uFlags = NIF_INFO;
        // NIIF_USER needs an icon of its own: the app's (resource 1) at the large size; without one the shell may
        // drop the notification. The shell copies it, so it is freed right after.
        HICON big = nullptr;
        LoadIconWithScaleDown(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), &big);
        nid.hBalloonIcon = big;
        nid.dwInfoFlags = (big ? NIIF_USER | NIIF_LARGE_ICON : NIIF_INFO) | (sound ? 0 : NIIF_NOSOUND);
        lstrcpynW(nid.szInfoTitle, title.c_str(), ARRAYSIZE(nid.szInfoTitle));
        lstrcpynW(nid.szInfo, text.c_str(), ARRAYSIZE(nid.szInfo));
        Shell_NotifyIconW(NIM_MODIFY, &nid);
        if (big) DestroyIcon(big);
    }
    void Delete() {
        if (!added) return;
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = wnd;
        nid.uID = id;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        added = false;
    }
    bool Rect(RECT& r) const {
        NOTIFYICONIDENTIFIER nii{ sizeof(nii) };
        nii.hWnd = wnd;
        nii.uID = id;
        return added && SUCCEEDED(Shell_NotifyIconGetRect(&nii, &r));
    }
};

// Windows 11 puts a new tray icon in the hidden overflow (^), where a tray-only app seems not to start. The shell
// keeps one HKCU\Control Panel\NotifyIconSettings\<n> key per icon (executable path + uID), written shortly after
// NIM_ADD; IsPromoted = 1 there is the switch under Settings > Personalization > Taskbar > Other system tray icons.
// Call it on a timer after the first NIM_ADD until it returns true (a few tries), once per install.
inline bool SamePath(std::wstring a, const std::wstring& b) {
    if (a.size() > 38 && a[0] == L'{' && a[37] == L'}') {  // "{known folder GUID}\rest"
        GUID id;
        PWSTR base = nullptr;
        if (SUCCEEDED(CLSIDFromString(a.substr(0, 38).c_str(), &id)) && SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &base)))
            a = std::wstring(base) + a.substr(38);
        CoTaskMemFree(base);
    }
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

inline bool PromoteIcon(UINT iconId) {
    std::wstring exe = ExePath();
    HKEY root;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &root) != ERROR_SUCCESS) return false;
    bool found = false;
    wchar_t name[64];
    for (DWORD i = 0; !found; ++i) {
        DWORD len = ARRAYSIZE(name);
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY k;
        if (RegOpenKeyExW(root, name, 0, KEY_READ | KEY_SET_VALUE, &k) != ERROR_SUCCESS) continue;
        DWORD id = 0, size = sizeof(id);
        wchar_t path[MAX_PATH * 2] = {};
        DWORD psize = sizeof(path) - sizeof(wchar_t);
        if (RegGetValueW(k, nullptr, L"UID", RRF_RT_REG_DWORD, nullptr, &id, &size) == ERROR_SUCCESS && id == iconId &&
            RegGetValueW(k, nullptr, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, path, &psize) == ERROR_SUCCESS && SamePath(path, exe)) {
            DWORD one = 1;
            RegSetValueExW(k, L"IsPromoted", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
            found = true;
        }
        RegCloseKey(k);
    }
    RegCloseKey(root);
    return found;
}

// --quit: closes a running copy and waits for it (installers, the hub's fallback when Quit is not enough).
inline int QuitRunning(krispy::AppId self) {
    HWND w = krispy::FindApp(self);
    if (!w) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE running = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
    if (!running) return 1;
    PostMessageW(w, krispy::SyncMessage(), static_cast<WPARAM>(krispy::Event::Quit), static_cast<LPARAM>(self));
    DWORD exited = WaitForSingleObject(running, 30000);
    CloseHandle(running);
    return exited == WAIT_OBJECT_0 ? 0 : 1;
}

// The DPI of the taskbar (tray icons are drawn at its small-icon size).
inline int TrayIconSize() {
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    UINT dpi = taskbar ? GetDpiForWindow(taskbar) : 0;
    return GetSystemMetricsForDpi(SM_CXSMICON, dpi ? dpi : GetDpiForSystem());
}

}  // namespace tray_basics

#pragma once
// Krispy Tools: the contract every app in the suite follows so they work together without a resident hub process.
// Header-only, no dependencies beyond <windows.h>. Every app (BatteryHub, Now Playing, Volume Mixer, Pomodoro, To-do,
// Krispy Tools) includes this file; change it only in a way all of them still agree on. See docs/krispy-tools.md.
//
// How the apps stay in sync:
//  * Discovery: each app has one hidden top-level window of a known class (kMainClass*). FindWindowW on it tells
//    whether the app runs; messages go to it.
//  * Events: the registered message kSyncMessageName, posted to every running app's main window (PostAll), with an
//    Event in wParam and the sender's AppId in lParam.
//  * Payloads: WM_COPYDATA to a main window, dwData = kCopyDataTag, the bytes one of the structs below.
//  * Taskbar strips: strips of all apps carry the window property kStripProp, so an app placing its strip treats
//    the others' strips as things not to cover, and never as "another process above me" (no raising fights).
//  * Settings: every app keeps its settings under HKCU\Software\WirelessBattery with the value names it already
//    used (no migration for existing users). Install state lives under HKCU\Software\KrispyTools\Apps\<id>.
#include <windows.h>

namespace krispy {

enum class AppId : int { Hub = 0, BatteryHub = 1, NowPlaying = 2, VolumeMixer = 3, Pomodoro = 4, Todo = 5 };
constexpr int kAppCount = 6;

// Stable ids: registry key names, release asset prefixes, command-line names.
inline const wchar_t* IdText(AppId a) {
    switch (a) {
        case AppId::Hub:         return L"krispytools";
        case AppId::BatteryHub:  return L"batteryhub";
        case AppId::NowPlaying:  return L"nowplaying";
        case AppId::VolumeMixer: return L"volumemixer";
        case AppId::Pomodoro:    return L"pomodoro";
        case AppId::Todo:        return L"todo";
    }
    return L"";
}

inline const wchar_t* ExeName(AppId a) {
    switch (a) {
        case AppId::Hub:         return L"KrispyTools.exe";
        case AppId::BatteryHub:  return L"BatteryHub.exe";
        case AppId::NowPlaying:  return L"NowPlaying.exe";
        case AppId::VolumeMixer: return L"VolumeMixer.exe";
        case AppId::Pomodoro:    return L"Pomodoro.exe";
        case AppId::Todo:        return L"Todo.exe";
    }
    return L"";
}

// Hidden top-level main windows (WirelessBatteryWnd is BatteryHub's historic name; keep it so old shortcuts and
// single-instance checks still work).
inline const wchar_t* MainClass(AppId a) {
    switch (a) {
        case AppId::Hub:         return L"KrispyToolsWnd";
        case AppId::BatteryHub:  return L"WirelessBatteryWnd";
        case AppId::NowPlaying:  return L"KrispyNowPlayingWnd";
        case AppId::VolumeMixer: return L"KrispyVolumeMixerWnd";
        case AppId::Pomodoro:    return L"KrispyPomodoroWnd";
        case AppId::Todo:        return L"KrispyTodoWnd";
    }
    return L"";
}

// Strip windows on the taskbar (class names kept from the single-app days).
constexpr const wchar_t* kBatteryStripClass = L"WirelessBatteryWidget";
constexpr const wchar_t* kNowPlayingStripClass = L"WirelessBatteryNowPlaying";
// Set (to any non-null handle, e.g. (HANDLE)1) on every taskbar strip window of every Krispy app.
constexpr const wchar_t* kStripProp = L"KrispyToolsStrip";

constexpr const wchar_t* kSettingsKey = L"Software\\WirelessBattery";
constexpr const wchar_t* kInstallKey = L"Software\\KrispyTools\\Apps";  // \<IdText>: InstallDir, Version (REG_SZ)

constexpr const wchar_t* kSyncMessageName = L"KrispyTools.Sync.v1";
inline UINT SyncMessage() {
    static const UINT m = RegisterWindowMessageW(kSyncMessageName);
    return m;
}

enum class Event : WPARAM {
    Started = 1,         // the sender has just started (others may re-place strips, refresh menus)
    Exiting = 2,         // the sender is about to exit
    StripMoved = 3,      // the sender's strip changed place or size: re-place yours (now, not on the next timer)
    SettingsChanged = 4, // the sender wrote shared settings others read
    OpenSettings = 5,    // to one app: show your menu / settings near the cursor (from the hub)
    Quit = 6,            // to one app: exit (the hub before updating or uninstalling it)
    AppsChanged = 7,     // the hub installed, updated or removed an app
};

constexpr ULONG_PTR kCopyDataTag = 0x3156544B;  // 'KTV1'

// WM_COPYDATA payload kinds (first field of every payload).
enum class Payload : int {
    OpenAppVolume = 1,   // Now Playing -> Volume Mixer: open the one-app volume popup
};

struct OpenAppVolume {
    Payload kind = Payload::OpenAppVolume;
    RECT anchor{};          // screen rectangle to open next to (the speaker button)
    wchar_t key[260] = {};  // app_volume App::key of the app that is playing
};

inline HWND FindApp(AppId a) { return FindWindowW(MainClass(a), nullptr); }
inline bool Running(AppId a) { return FindApp(a) != nullptr; }

inline bool Post(AppId to, Event e, AppId from) {
    HWND w = FindApp(to);
    return w && PostMessageW(w, SyncMessage(), static_cast<WPARAM>(e), static_cast<LPARAM>(from));
}

// To every other running app of the suite.
inline void PostAll(Event e, AppId from) {
    for (int i = 0; i < kAppCount; ++i)
        if (static_cast<AppId>(i) != from) Post(static_cast<AppId>(i), e, from);
}

template <class T>
inline bool Send(AppId to, const T& payload, HWND from = nullptr) {
    HWND w = FindApp(to);
    if (!w) return false;
    COPYDATASTRUCT cd{ kCopyDataTag, static_cast<DWORD>(sizeof(T)), const_cast<T*>(&payload) };
    return SendMessageTimeoutW(w, WM_COPYDATA, reinterpret_cast<WPARAM>(from), reinterpret_cast<LPARAM>(&cd),
                               SMTO_ABORTIFHUNG, 500, nullptr) != 0;
}

// Reads a payload of type T from a WM_COPYDATA lParam; null when it is not one.
template <class T>
inline const T* Received(LPARAM lp, Payload kind) {
    auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(lp);
    if (!cd || cd->dwData != kCopyDataTag || cd->cbData != sizeof(T) || !cd->lpData) return nullptr;
    auto* p = static_cast<const T*>(cd->lpData);
    return p->kind == kind ? p : nullptr;
}

// True for a strip window of any Krispy app (ours or another app's).
inline bool IsKrispyStrip(HWND w) { return w && GetPropW(w, kStripProp) != nullptr; }

}  // namespace krispy

#pragma once
// The pure part of per-app volume control (app_volume.cpp): grouping Core Audio sessions into one entry per
// app, matching a Now Playing source (its AppUserModelID) to an app's sessions, slider value <-> volume
// scalar, and the saved per-app volumes. No Windows calls, so tests/app_volume_test.cpp can run it anywhere.
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <map>
#include <string>
#include <vector>

namespace app_volume {

// ---- slider value <-> volume scalar -------------------------------------------------------------
// Like Windows' Volume Mixer: the slider is linear in the session's volume scalar (0.0 .. 1.0), shown 0..100.

inline int ToPercent(float scalar) {
    if (!(scalar > 0)) return 0;  // also NaN
    if (scalar >= 1) return 100;
    return (int)std::lround(scalar * 100.0);
}

inline float ToScalar(int percent) {
    return (float)std::min(100, std::max(0, percent)) / 100.0f;
}

// Mouse wheel: 2 per notch (like the Windows volume flyout). Touchpads send smaller deltas; they add up in
// `remainder` until they make a step. Returns the new percent, 0..100.
inline int ApplyWheel(int percent, int delta, int& remainder, int perNotch = 2) {
    remainder += delta;
    int notches = remainder / 120;  // towards zero
    remainder -= notches * 120;
    return std::min(100, std::max(0, percent + notches * perNotch));
}

// The speaker glyph (Segoe Fluent Icons / MDL2 Assets) for a level: crossed out when muted, else 0..3 waves.
inline wchar_t LevelGlyph(int percent, bool muted) {
    if (muted) return 0xE74F;      // Mute
    if (percent <= 0) return 0xE992;  // Volume0
    return percent < 34 ? 0xE993 : percent < 67 ? 0xE994 : 0xE995;  // Volume1..3
}

// What the mixer tray icon shows, as one number, so it is redrawn only when that changes:
// kNoDevice without a playback device, kMuted when muted, else the master volume in percent.
constexpr int kNoDevice = -2, kMuted = -1;
inline int TrayIconState(bool present, float scalar, bool muted) {
    if (!present) return kNoDevice;
    if (muted) return kMuted;
    return ToPercent(scalar);
}

// The percent for a click or drag at x on a track from left to right (inclusive ends).
inline int PercentAt(int x, int left, int right) {
    if (right <= left) return 0;
    if (x <= left) return 0;
    if (x >= right) return 100;
    return (int)std::lround((x - left) * 100.0 / (right - left));
}

// ---- grouping sessions into apps ----------------------------------------------------------------

inline std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)std::towlower(c);
    return s;
}

// "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe" -> "chrome"
inline std::wstring ExeBase(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    if (name.size() > 4 && Lower(name.substr(name.size() - 4)) == L".exe") name.erase(name.size() - 4);
    return Lower(name);
}

// One Core Audio session, as read from IAudioSessionControl2 / ISimpleAudioVolume.
struct SessionInfo {
    unsigned long pid = 0;
    bool system = false;          // IsSystemSoundsSession
    std::wstring exePath;         // full image path of the process; empty when it can't be read
    std::wstring displayName;     // the session's DisplayName (resolved), often empty
    std::wstring description;     // the exe's FileDescription ("Google Chrome"), often set
    std::wstring iconPath;        // the session's IconPath, often empty
    std::wstring packageFamily;   // packaged apps: "SpotifyAB.SpotifyMusic_zpdnekdrzrea0"
    float volume = 1;
    bool muted = false;
    bool active = false;          // AudioSessionStateActive: playing right now
};

constexpr const wchar_t* kSystemKey = L"#system";

// Sessions of one app share a key: the exe path (any case), "#system" for system sounds, else the process.
inline std::wstring GroupKey(const SessionInfo& s) {
    if (s.system) return kSystemKey;
    if (!s.exePath.empty()) return Lower(s.exePath);
    return L"#pid:" + std::to_wstring(s.pid);
}

struct App {
    std::wstring key;            // GroupKey
    std::wstring name;           // shown in the list ("Google Chrome"); "" for system sounds (the UI names it)
    std::wstring exePath;        // for the icon
    std::wstring iconPath;       // a session's IconPath, preferred for the icon when set
    std::wstring exeBase;        // "chrome"
    std::wstring packageFamily;
    std::vector<unsigned long> pids;
    int sessions = 0;
    float volume = 1;            // shown value: the loudest playing session, else the loudest one
    bool muted = false;          // all of its sessions muted
    bool active = false;         // any session playing
    bool system = false;
};

// The name shown for a session: its DisplayName, else the exe's description, else the exe name.
inline std::wstring SessionName(const SessionInfo& s) {
    if (!s.displayName.empty()) return s.displayName;
    if (!s.description.empty()) return s.description;
    std::wstring path = s.exePath;
    size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    if (name.size() > 4 && Lower(name.substr(name.size() - 4)) == L".exe") name.erase(name.size() - 4);
    return name;
}

// One entry per app, sorted by name (any case), system sounds last.
inline std::vector<App> Group(const std::vector<SessionInfo>& sessions) {
    std::vector<App> apps;
    std::map<std::wstring, size_t> index;
    std::vector<float> loudestActive;
    std::vector<int> nameRank;  // where the name came from: 2 DisplayName, 1 exe description, 0 exe name
    for (const auto& s : sessions) {
        std::wstring key = GroupKey(s);
        auto it = index.find(key);
        size_t i;
        if (it == index.end()) {
            i = apps.size();
            index[key] = i;
            App a;
            a.key = key;
            a.system = s.system;
            a.exePath = s.exePath;
            a.exeBase = ExeBase(s.exePath);
            a.volume = s.volume;
            a.muted = true;
            apps.push_back(a);
            loudestActive.push_back(-1);
            nameRank.push_back(-1);
        } else {
            i = it->second;
        }
        App& a = apps[i];
        // The best name any of its sessions has: a DisplayName wins over the exe description, that over the exe name.
        int rank = !s.displayName.empty() ? 2 : !s.description.empty() ? 1 : 0;
        if (!s.system && rank > nameRank[i]) {
            a.name = SessionName(s);
            nameRank[i] = rank;
        }
        if (a.iconPath.empty()) a.iconPath = s.iconPath;
        if (a.packageFamily.empty()) a.packageFamily = s.packageFamily;
        if (std::find(a.pids.begin(), a.pids.end(), s.pid) == a.pids.end()) a.pids.push_back(s.pid);
        a.volume = a.sessions == 0 ? s.volume : std::max(a.volume, s.volume);
        if (s.active) loudestActive[i] = std::max(loudestActive[i], s.volume);
        a.muted = a.muted && s.muted;
        a.active = a.active || s.active;
        a.sessions++;
    }
    for (size_t i = 0; i < apps.size(); i++)
        if (loudestActive[i] >= 0) apps[i].volume = loudestActive[i];
    std::stable_sort(apps.begin(), apps.end(), [](const App& x, const App& y) {
        if (x.system != y.system) return !x.system;
        return Lower(x.name) < Lower(y.name);
    });
    return apps;
}

// ---- matching a Now Playing source to an app ------------------------------------------------------

// The exe names (lower case, no ".exe") an AppUserModelID most likely belongs to.
inline std::vector<std::wstring> ExeCandidates(const std::wstring& aumid) {
    std::vector<std::wstring> out;
    if (aumid.empty()) return out;
    std::wstring id = Lower(aumid);
    static const std::pair<const wchar_t*, const wchar_t*> known[] = {
        { L"chrome", L"chrome" }, { L"msedge", L"msedge" }, { L"308046b0af4a39cb", L"firefox" },  // Firefox
        { L"6f193ccc56814779", L"firefox" },  // Firefox Nightly
        { L"e7cf176e110c211b", L"firefox" },  // Firefox Developer Edition
        { L"brave", L"brave" }, { L"opera", L"opera" }, { L"vivaldi", L"vivaldi" },
        { L"spotify.exe", L"spotify" }, { L"spotify", L"spotify" },
    };
    for (const auto& k : known)
        if (id == k.first) out.push_back(k.second);
    // Browser web apps and profiles: "Chrome._crx_abc", "MSEdge.UserData.Default", "Brave.xyz"
    size_t dot = id.find(L'.');
    if (dot != std::wstring::npos && id.find(L'\\') == std::wstring::npos) {
        std::wstring head = id.substr(0, dot);
        for (const auto& k : known)
            if (head == k.first && std::find(out.begin(), out.end(), std::wstring(k.second)) == out.end()) out.push_back(k.second);
    }
    // A path or a bare exe name: "C:\\...\\foobar2000.exe", "vlc.exe"
    if (id.find(L'\\') != std::wstring::npos || id.find(L'/') != std::wstring::npos ||
        (id.size() > 4 && id.compare(id.size() - 4, 4, L".exe") == 0)) {
        std::wstring base = ExeBase(id);
        if (!base.empty() && std::find(out.begin(), out.end(), base) == out.end()) out.push_back(base);
    }
    return out;
}

// The package family of a packaged app's AUMID: "SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify" -> before '!'.
inline std::wstring AumidPackageFamily(const std::wstring& aumid) {
    size_t bang = aumid.find(L'!');
    if (bang == std::wstring::npos || bang == 0) return L"";
    std::wstring pf = aumid.substr(0, bang);
    if (pf.find(L'_') == std::wstring::npos) return L"";
    return Lower(pf);
}

// Index in `apps` of the app playing the media whose source is `aumid` (display name `appName`, as
// media_session reports them); -1 when none matches. Tries the package family, then the exe name,
// then the display name; among several matches, one that is playing right now wins.
inline int MatchMedia(const std::wstring& aumid, const std::wstring& appName, const std::vector<App>& apps) {
    auto pick = [&](auto&& pred) {
        int best = -1;
        for (size_t i = 0; i < apps.size(); i++) {
            if (apps[i].system || !pred(apps[i])) continue;
            if (best < 0 || (apps[i].active && !apps[(size_t)best].active)) best = (int)i;
        }
        return best;
    };
    std::wstring pf = AumidPackageFamily(aumid);
    if (!pf.empty()) {
        int i = pick([&](const App& a) { return !a.packageFamily.empty() && Lower(a.packageFamily) == pf; });
        if (i >= 0) return i;
    }
    for (const auto& exe : ExeCandidates(aumid)) {
        int i = pick([&](const App& a) { return a.exeBase == exe; });
        if (i >= 0) return i;
    }
    if (!appName.empty()) {
        std::wstring n = Lower(appName);
        int i = pick([&](const App& a) { return Lower(a.name) == n; });
        if (i >= 0) return i;
        // "Spotify" (display name) against spotify.exe
        std::wstring squashed;
        for (wchar_t c : n)
            if (c != L' ') squashed += c;
        i = pick([&](const App& a) { return !a.exeBase.empty() && a.exeBase == squashed; });
        if (i >= 0) return i;
    }
    return -1;
}

// ---- remembered volumes -----------------------------------------------------------------------------
// "Remember app volumes": per app (by exe name, so a reinstall or update to a new folder keeps it) the last
// volume; saved as REG_MULTI_SZ lines "name<TAB>percent".

inline std::wstring RememberKey(const App& a) {
    if (a.system) return L"";  // Windows keeps the system sounds level itself
    return a.exeBase;
}

inline std::vector<std::wstring> SavedToLines(const std::map<std::wstring, int>& saved) {
    std::vector<std::wstring> lines;
    for (const auto& kv : saved)
        if (!kv.first.empty() && kv.first.find(L'\t') == std::wstring::npos)
            lines.push_back(kv.first + L"\t" + std::to_wstring(std::min(100, std::max(0, kv.second))));
    return lines;
}

inline std::map<std::wstring, int> SavedFromLines(const std::vector<std::wstring>& lines) {
    std::map<std::wstring, int> saved;
    for (const auto& l : lines) {
        size_t tab = l.find(L'\t');
        if (tab == std::wstring::npos || tab == 0 || tab + 1 >= l.size()) continue;
        wchar_t* end = nullptr;
        long v = wcstol(l.c_str() + tab + 1, &end, 10);
        if (!end || *end || v < 0 || v > 100) continue;
        saved[Lower(l.substr(0, tab))] = (int)v;
    }
    return saved;
}

}  // namespace app_volume

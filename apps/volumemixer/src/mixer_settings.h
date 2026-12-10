#pragma once
// Volume Mixer's settings logic that needs no Windows: the "open the mixer" shortcut as one registry DWORD, and
// taking it over from BatteryHub's "Hotkeys" list (the AppVolumes action) for people updating from the single app.
// Header-only and free of windows.h so tests/volumemixer_settings_test.cpp can check it on its own.
#include <cwchar>
#include <string>
#include <vector>

namespace mixer_settings {

// Modifier bits, the same values as RegisterHotKey's MOD_ALT, MOD_CONTROL, MOD_SHIFT and MOD_WIN (and
// BatteryHub's hotkey_model.h).
constexpr unsigned kAlt = 0x1, kCtrl = 0x2, kShift = 0x4, kWin = 0x8;
// HOTKEYF_* bits of the hotkey control (HKM_GETHOTKEY / HKM_SETHOTKEY).
constexpr unsigned kHkShift = 0x1, kHkCtrl = 0x2, kHkAlt = 0x4;

// BatteryHub's hotkeys::Action::AppVolumes and its default combo (Ctrl+Alt+Shift+V).
constexpr long kAppVolumesAction = 6;

struct Shortcut {
    bool enabled = false;
    unsigned mods = 0;
    unsigned vk = 0;
    bool operator==(const Shortcut& o) const { return enabled == o.enabled && mods == o.mods && vk == o.vk; }
};

inline Shortcut Default() { return { true, kCtrl | kAlt | kShift, 'V' }; }

inline bool Valid(unsigned mods, unsigned vk) { return vk > 0 && vk <= 0xFE && mods <= 0xF; }

// Registry value "VolumeMixerHotkey" (REG_DWORD): bit 31 = on, bits 8..11 the modifiers, bits 0..7 the key.
// The key is kept while the shortcut is off, so turning it back on brings the same keys.
inline unsigned long Encode(const Shortcut& s) {
    return (s.enabled ? 0x80000000ul : 0ul) | ((unsigned long)(s.mods & 0xF) << 8) | (s.vk & 0xFF);
}

inline bool Decode(unsigned long v, Shortcut& out) {
    if (v & 0x7FFFF000ul) return false;  // unknown bits: not ours
    Shortcut s{ (v & 0x80000000ul) != 0, (unsigned)((v >> 8) & 0xF), (unsigned)(v & 0xFF) };
    if (!Valid(s.mods, s.vk)) return false;
    out = s;
    return true;
}

// One line of BatteryHub's "Hotkeys" REG_MULTI_SZ: "enabled<TAB>action<TAB>mods<TAB>vk[<TAB>...]".
// True with the shortcut when the line is the AppVolumes action.
inline bool FromBatteryHubLine(const std::wstring& line, Shortcut& out) {
    std::vector<std::wstring> f;
    for (size_t start = 0;;) {
        size_t tab = line.find(L'\t', start);
        f.push_back(line.substr(start, tab == std::wstring::npos ? std::wstring::npos : tab - start));
        if (tab == std::wstring::npos || f.size() == 4) break;
        start = tab + 1;
    }
    if (f.size() < 4) return false;
    long v[4];
    for (int i = 0; i < 4; i++) {
        if (f[i].empty()) return false;
        wchar_t* end = nullptr;
        v[i] = wcstol(f[i].c_str(), &end, 10);
        if (!end || *end) return false;
    }
    if (v[1] != kAppVolumesAction || v[2] < 0 || v[3] < 0 || !Valid((unsigned)v[2], (unsigned)v[3])) return false;
    out = { v[0] != 0, (unsigned)v[2], (unsigned)v[3] };
    return true;
}

// The shortcut a first start of Volume Mixer takes from BatteryHub's list (REG_MULTI_SZ already split into lines):
// the first enabled AppVolumes binding, else the first one (off), else the default (on).
inline Shortcut FromBatteryHub(const std::vector<std::wstring>& lines) {
    Shortcut first{}, s{};
    bool any = false;
    for (auto& line : lines) {
        if (!FromBatteryHubLine(line, s)) continue;
        if (s.enabled) return s;
        if (!any) { first = s; any = true; }
    }
    return any ? first : Default();
}

// Splits a REG_MULTI_SZ buffer (strings, each ending in a null, a final empty string) into lines.
inline std::vector<std::wstring> SplitMultiSz(const wchar_t* p, size_t chars) {
    std::vector<std::wstring> out;
    size_t i = 0;
    while (i < chars && p[i]) {
        size_t n = 0;
        while (i + n < chars && p[i + n]) n++;
        out.emplace_back(p + i, n);
        i += n + 1;
    }
    return out;
}

// The hotkey control's HOTKEYF_* flags to RegisterHotKey's MOD_* bits and back (the control has no Win key: a
// shortcut with Win keeps it when the control only changes the key).
inline unsigned ModsFromHotkeyFlags(unsigned hk) {
    return ((hk & kHkShift) ? kShift : 0) | ((hk & kHkCtrl) ? kCtrl : 0) | ((hk & kHkAlt) ? kAlt : 0);
}
inline unsigned HotkeyFlagsFromMods(unsigned mods) {
    return ((mods & kShift) ? kHkShift : 0) | ((mods & kCtrl) ? kHkCtrl : 0) | ((mods & kAlt) ? kHkAlt : 0);
}

// "Win+Ctrl+Alt+Shift+" followed by the key's name (the caller supplies it: Windows names keys in the keyboard's language).
inline std::wstring ComboText(unsigned mods, const std::wstring& keyName) {
    std::wstring s;
    if (mods & kWin) s += L"Win+";
    if (mods & kCtrl) s += L"Ctrl+";
    if (mods & kAlt) s += L"Alt+";
    if (mods & kShift) s += L"Shift+";
    return s + keyName;
}

// A global shortcut needs a modifier, except F13..F24 (keys no app uses, often macro keys), which are fine alone.
inline bool Acceptable(unsigned mods, unsigned vk) {
    if (!Valid(mods, vk)) return false;
    if (vk == 0x10 || vk == 0x11 || vk == 0x12 || vk == 0x5B || vk == 0x5C || (vk >= 0xA0 && vk <= 0xA5)) return false;  // a modifier itself
    if (mods) return true;
    return vk >= 0x7C && vk <= 0x87;
}

}  // namespace mixer_settings

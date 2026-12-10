#include "app_volume.h"

#include <windows.h>
#include <appmodel.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace app_volume {
namespace {

const wchar_t* kSettingsKey = L"Software\\WirelessBattery";
// Passed with our own volume changes (Core Audio hands it back in the change notifications).
const GUID kContext = { 0x6b1f3c52, 0x8d0e, 0x4b7a, { 0x9c, 0x31, 0x5e, 0x2a, 0x7d, 0x44, 0x10, 0xe9 } };
// PKEY_Device_FriendlyName {A45C254E-DF1C-4EFD-8020-67D146A850E0}, 14
const PROPERTYKEY kFriendlyName = { { 0xA45C254E, 0xDF1C, 0x4EFD, { 0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0 } }, 14 };

enum : unsigned { kStop = 1, kRebuild = 2, kRefresh = 4, kDevices = 8, kCommands = 16 };
enum CmdType { kCmdVolume, kCmdMute, kCmdMasterVolume, kCmdMasterMute };
struct Cmd {
    CmdType type;
    std::wstring key;
    float volume;
    bool muted;
};

std::mutex g_lock;  // guards everything below that the UI thread touches
Snapshot g_snap;
std::vector<std::pair<HWND, UINT>> g_subs;
std::vector<Cmd> g_cmds;
bool g_rememberLoaded = false, g_remember = false;
std::map<std::wstring, int> g_saved;  // remembered levels by exe name
bool g_savedDirty = false;
ULONGLONG g_savedChangedAt = 0;

std::thread g_thread;
HANDLE g_wake;  // auto-reset; set by the notifications and by queued commands
std::atomic<unsigned> g_flags{ 0 };

void Wake(unsigned f) {
    g_flags.fetch_or(f);
    if (g_wake) SetEvent(g_wake);
}

}  // namespace

// Core Audio calls these on its own threads; they only flag what changed and wake the worker, which does
// all the COM work. One static instance, so reference counting is a no-op. Outside the anonymous namespace
// on purpose (see IPolicyConfigLocal in audio_mute.cpp).
class AppVolumeSink final : public IAudioSessionNotification,
                            public IAudioSessionEvents,
                            public IMMNotificationClient,
                            public IAudioEndpointVolumeCallback {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IAudioSessionNotification)) *out = static_cast<IAudioSessionNotification*>(this);
        else if (iid == __uuidof(IAudioSessionEvents)) *out = static_cast<IAudioSessionEvents*>(this);
        else if (iid == __uuidof(IMMNotificationClient)) *out = static_cast<IMMNotificationClient*>(this);
        else if (iid == __uuidof(IAudioEndpointVolumeCallback)) *out = static_cast<IAudioEndpointVolumeCallback*>(this);
        else { *out = nullptr; return E_NOINTERFACE; }
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    // IAudioSessionNotification: an app opened a new session
    HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl*) override { Wake(kRebuild); return S_OK; }

    // IAudioSessionEvents
    HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR, LPCGUID) override { Wake(kRefresh); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR, LPCGUID) override { Wake(kRefresh); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float, BOOL, LPCGUID) override { Wake(kRefresh); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD, float*, DWORD, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnStateChanged(AudioSessionState s) override {
        Wake(s == AudioSessionStateExpired ? kRebuild : kRefresh);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnSessionDisconnected(AudioSessionDisconnectReason) override { Wake(kRebuild); return S_OK; }

    // IMMNotificationClient: playback devices plugged in or out, or a new default
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { Wake(kDevices); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { Wake(kDevices); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { Wake(kDevices); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole) Wake(kDevices);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    // IAudioEndpointVolumeCallback: the master volume or mute changed
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA) override { Wake(kRefresh); return S_OK; }
};

namespace {

AppVolumeSink g_sink;

template <class T> void SafeRelease(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

// "@%SystemRoot%\System32\AudioSrv.Dll,-202" -> "System Sounds"; plain text stays as it is.
std::wstring ResolveIndirect(const std::wstring& s) {
    if (s.empty() || s[0] != L'@') return s;
    using Fn = HRESULT(WINAPI*)(PCWSTR, PWSTR, UINT, void**);
    static HMODULE shl = LoadLibraryExW(L"shlwapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static Fn load = shl ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(shl, "SHLoadIndirectString"))) : nullptr;
    wchar_t buf[512] = {};
    if (load && SUCCEEDED(load(s.c_str(), buf, ARRAYSIZE(buf), nullptr))) return buf;
    return L"";
}

std::wstring TakeString(LPWSTR p) {
    std::wstring s = p ? p : L"";
    CoTaskMemFree(p);
    return s;
}

// The exe's FileDescription ("Google Chrome"), cached per path.
std::wstring Description(const std::wstring& path) {
    static std::map<std::wstring, std::wstring> cache;
    auto it = cache.find(path);
    if (it != cache.end()) return it->second;
    std::wstring desc;
    DWORD handle = 0, size = path.empty() ? 0 : GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size) {
        std::vector<BYTE> data(size);
        if (GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
            struct Lang { WORD lang, cp; }* langs = nullptr;
            UINT len = 0;
            std::vector<std::pair<WORD, WORD>> tries;
            if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&langs), &len) && langs)
                for (UINT i = 0; i < len / sizeof(Lang); i++) tries.push_back({ langs[i].lang, langs[i].cp });
            tries.push_back({ 0x0409, 0x04B0 });
            tries.push_back({ 0x0409, 0x04E4 });
            for (auto& t : tries) {
                wchar_t q[64];
                swprintf(q, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", t.first, t.second);
                wchar_t* v = nullptr;
                UINT vl = 0;
                if (VerQueryValueW(data.data(), q, reinterpret_cast<void**>(&v), &vl) && v && vl > 1 && *v) {
                    desc = v;
                    break;
                }
            }
        }
    }
    while (!desc.empty() && desc.back() == L' ') desc.pop_back();
    cache[path] = desc;
    return desc;
}

// A packaged app's name as the Start menu shows it ("Media Player"), from its AppUserModelID.
std::wstring PackagedAppName(HANDLE process) {
    static const GUID kFolderApps = { 0x1e87508d, 0x89c2, 0x42f0, { 0x8a, 0x7e, 0x64, 0x5a, 0x0f, 0x50, 0xca, 0x58 } };
    static const GUID kIidShellItem = { 0x43826d1e, 0xe718, 0x42ee, { 0xbc, 0x55, 0xa1, 0xe2, 0x61, 0xc3, 0x7b, 0xfe } };
    wchar_t aumid[512];
    UINT32 len = ARRAYSIZE(aumid);
    if (GetApplicationUserModelId(process, &len, aumid) != ERROR_SUCCESS) return L"";
    std::wstring name;
    void* raw = nullptr;
    if (SUCCEEDED(SHCreateItemInKnownFolder(kFolderApps, 0, aumid, kIidShellItem, &raw)) && raw) {
        auto* item = static_cast<IShellItem*>(raw);
        wchar_t* s = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &s)) && s) name = s;
        CoTaskMemFree(s);
        item->Release();
    }
    return name;
}

// The exe file name of a process whose full path can't be read (a service, a protected process).
std::wstring ExeNameOf(DWORD pid) {
    std::wstring name;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return name;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (pe.th32ProcessID == pid) { name = pe.szExeFile; break; }
    CloseHandle(snap);
    return name;
}

std::wstring FriendlyName(IMMDevice* dev) {
    std::wstring name;
    IPropertyStore* props = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(props->GetValue(kFriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) name = pv.pwszVal;
        PropVariantClear(&pv);
        props->Release();
    }
    return name;
}

// ---- the worker (all of this runs on its thread) ------------------------------------------------

struct SessionRec {
    IAudioSessionControl2* ctl = nullptr;
    ISimpleAudioVolume* vol = nullptr;
    std::wstring instance;  // GetSessionInstanceIdentifier: unique per session, across devices
    std::wstring key;       // GroupKey
    SessionInfo info;
};

struct DeviceRec {
    IAudioSessionManager2* mgr = nullptr;
};

struct Worker {
    IMMDeviceEnumerator* en = nullptr;
    bool enRegistered = false;
    std::vector<DeviceRec> devices;
    std::vector<SessionRec> sessions;
    IAudioEndpointVolume* master = nullptr;
    std::wstring masterName;
    std::set<std::wstring> seen;               // session instances already known (remembered levels go to new ones only)
    bool first = true;                         // the first enumeration: nothing is "new" yet
    std::map<std::wstring, float> lastVolume;  // per app key, to notice level changes for "Remember app volumes"

    void DropSession(SessionRec& s) {
        if (s.ctl) s.ctl->UnregisterAudioSessionNotification(&g_sink);
        SafeRelease(s.vol);
        SafeRelease(s.ctl);
    }

    void DropDevices() {
        for (auto& s : sessions) DropSession(s);
        sessions.clear();
        for (auto& d : devices) {
            if (d.mgr) d.mgr->UnregisterSessionNotification(&g_sink);
            SafeRelease(d.mgr);
        }
        devices.clear();
        if (master) master->UnregisterControlChangeNotify(&g_sink);
        SafeRelease(master);
        masterName.clear();
    }

    // Every active playback device's session manager, and the default device's master volume.
    void OpenDevices() {
        DropDevices();
        IMMDeviceCollection* all = nullptr;
        UINT count = 0;
        if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &all)) && all) {
            all->GetCount(&count);
            for (UINT i = 0; i < count; i++) {
                IMMDevice* dev = nullptr;
                if (FAILED(all->Item(i, &dev)) || !dev) continue;
                DeviceRec d;
                void* raw = nullptr;
                if (SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_INPROC_SERVER, nullptr, &raw)) && raw) {
                    d.mgr = static_cast<IAudioSessionManager2*>(raw);
                    // Must be registered from an MTA thread, or the notifications never come.
                    d.mgr->RegisterSessionNotification(&g_sink);
                    devices.push_back(d);
                }
                dev->Release();
            }
            all->Release();
        }
        IMMDevice* def = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &def)) && def) {
            void* raw = nullptr;
            if (SUCCEEDED(def->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, nullptr, &raw)) && raw) {
                master = static_cast<IAudioEndpointVolume*>(raw);
                if (FAILED(master->RegisterControlChangeNotify(&g_sink))) {}  // still readable without notifications
            }
            masterName = FriendlyName(def);
            def->Release();
        }
    }

    void ReadStatic(SessionRec& s) {
        SessionInfo& i = s.info;
        DWORD pid = 0;
        s.ctl->GetProcessId(&pid);  // AUDCLNT_S_NO_SINGLE_PROCESS still gives the first process
        i.pid = pid;
        i.system = s.ctl->IsSystemSoundsSession() == S_OK;
        if (!i.system && pid) {
            if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                wchar_t path[MAX_PATH * 2];
                DWORD len = ARRAYSIZE(path);
                if (QueryFullProcessImageNameW(h, 0, path, &len)) i.exePath.assign(path, len);
                wchar_t pf[256];
                UINT32 pfLen = ARRAYSIZE(pf);
                if (GetPackageFamilyName(h, &pfLen, pf) == ERROR_SUCCESS) {
                    i.packageFamily = pf;
                    i.description = PackagedAppName(h);
                }
                CloseHandle(h);
            }
            if (i.exePath.empty()) i.exePath = ExeNameOf(pid);  // protected processes and services: at least the name
            if (i.description.empty()) i.description = Description(i.exePath);
        }
        s.key = GroupKey(i);
    }

    void ReadDynamic(SessionRec& s) {
        LPWSTR p = nullptr;
        s.info.displayName = SUCCEEDED(s.ctl->GetDisplayName(&p)) ? ResolveIndirect(TakeString(p)) : L"";
        p = nullptr;
        s.info.iconPath = SUCCEEDED(s.ctl->GetIconPath(&p)) ? TakeString(p) : L"";
        float v = 1;
        BOOL m = FALSE;
        if (s.vol && SUCCEEDED(s.vol->GetMasterVolume(&v))) s.info.volume = v;
        if (s.vol && SUCCEEDED(s.vol->GetMute(&m))) s.info.muted = m != FALSE;
        AudioSessionState st = AudioSessionStateInactive;
        s.info.active = SUCCEEDED(s.ctl->GetState(&st)) && st == AudioSessionStateActive;
    }

    // Matches the session list to what the devices have now: new sessions get watched (and their app's
    // remembered level), gone or expired ones are dropped.
    void Sync() {
        std::set<std::wstring> present;
        for (auto& d : devices) {
            IAudioSessionEnumerator* list = nullptr;
            int count = 0;
            if (FAILED(d.mgr->GetSessionEnumerator(&list)) || !list) continue;
            list->GetCount(&count);
            for (int i = 0; i < count; i++) {
                IAudioSessionControl* c1 = nullptr;
                if (FAILED(list->GetSession(i, &c1)) || !c1) continue;
                void* raw = nullptr;
                IAudioSessionControl2* ctl = nullptr;
                if (SUCCEEDED(c1->QueryInterface(__uuidof(IAudioSessionControl2), &raw)) && raw) ctl = static_cast<IAudioSessionControl2*>(raw);
                c1->Release();
                if (!ctl) continue;
                AudioSessionState st = AudioSessionStateInactive;
                LPWSTR id = nullptr;
                std::wstring inst;
                if (FAILED(ctl->GetState(&st)) || st == AudioSessionStateExpired || FAILED(ctl->GetSessionInstanceIdentifier(&id)) ||
                    (inst = TakeString(id)).empty() || present.count(inst)) {
                    ctl->Release();
                    continue;
                }
                present.insert(inst);
                bool known = false;
                for (auto& s : sessions) known |= s.instance == inst;
                if (known) { ctl->Release(); continue; }
                SessionRec s;
                s.ctl = ctl;
                s.instance = inst;
                raw = nullptr;
                if (SUCCEEDED(ctl->QueryInterface(__uuidof(ISimpleAudioVolume), &raw)) && raw) s.vol = static_cast<ISimpleAudioVolume*>(raw);
                ctl->RegisterAudioSessionNotification(&g_sink);
                ReadStatic(s);
                if (!first && !seen.count(inst)) ApplyRemembered(s);
                seen.insert(inst);
                sessions.push_back(s);
            }
            list->Release();
        }
        for (size_t i = 0; i < sessions.size();) {
            if (present.count(sessions[i].instance)) { i++; continue; }
            DropSession(sessions[i]);
            sessions.erase(sessions.begin() + (long)i);
        }
        first = false;
    }

    void ApplyRemembered(SessionRec& s) {
        if (s.info.system || !s.vol) return;
        std::wstring name = ExeBase(s.info.exePath);
        float v = -1;
        {
            std::lock_guard<std::mutex> l(g_lock);
            if (!g_remember) return;
            auto it = g_saved.find(name);
            if (it != g_saved.end()) v = ToScalar(it->second);
        }
        if (v >= 0) s.vol->SetMasterVolume(v, &kContext);
    }

    void RunCommands() {
        std::vector<Cmd> cmds;
        {
            std::lock_guard<std::mutex> l(g_lock);
            cmds.swap(g_cmds);
        }
        // A slider drag queues many levels: only the last one for each target matters.
        for (size_t i = 0; i < cmds.size(); i++) {
            bool later = false;
            for (size_t j = i + 1; j < cmds.size() && !later; j++) later = cmds[j].type == cmds[i].type && cmds[j].key == cmds[i].key;
            if (later) continue;
            const Cmd& c = cmds[i];
            switch (c.type) {
                case kCmdVolume:
                case kCmdMute: {
                    std::wstring remember;
                    for (auto& s : sessions) {
                        if (s.key != c.key || !s.vol) continue;
                        if (c.type == kCmdVolume) s.vol->SetMasterVolume(c.volume, &kContext);
                        else s.vol->SetMute(c.muted ? TRUE : FALSE, &kContext);
                        if (!s.info.system) remember = ExeBase(s.info.exePath);
                    }
                    if (c.type == kCmdVolume && !remember.empty()) {
                        std::lock_guard<std::mutex> l(g_lock);
                        if (g_remember) {
                            g_saved[remember] = ToPercent(c.volume);
                            g_savedDirty = true;
                            g_savedChangedAt = GetTickCount64();
                        }
                    }
                    break;
                }
                case kCmdMasterVolume:
                    if (master) master->SetMasterVolumeLevelScalar(c.volume, &kContext);
                    break;
                case kCmdMasterMute:
                    if (master) master->SetMute(c.muted ? TRUE : FALSE, &kContext);
                    break;
            }
        }
    }

    void Publish() {
        for (auto& s : sessions) ReadDynamic(s);
        Snapshot snap;
        snap.ready = true;
        if (master) {
            float v = 0;
            BOOL m = FALSE;
            snap.masterPresent = SUCCEEDED(master->GetMasterVolumeLevelScalar(&v));
            snap.masterVolume = v;
            if (SUCCEEDED(master->GetMute(&m))) snap.masterMuted = m != FALSE;
            snap.deviceName = masterName;
        }
        std::vector<SessionInfo> infos;
        for (auto& s : sessions)
            if (s.info.pid != GetCurrentProcessId()) infos.push_back(s.info);
        snap.apps = Group(infos);

        std::vector<std::pair<HWND, UINT>> notify;
        {
            std::lock_guard<std::mutex> l(g_lock);
            // Levels changed elsewhere (the Windows mixer, the app itself) are remembered too.
            if (g_remember)
                for (const auto& a : snap.apps) {
                    std::wstring rk = RememberKey(a);
                    auto it = lastVolume.find(a.key);
                    if (!rk.empty() && it != lastVolume.end() && ToPercent(it->second) != ToPercent(a.volume)) {
                        g_saved[rk] = ToPercent(a.volume);
                        g_savedDirty = true;
                        g_savedChangedAt = GetTickCount64();
                    }
                }
            lastVolume.clear();
            for (const auto& a : snap.apps) lastVolume[a.key] = a.volume;
            if (Same(snap, g_snap)) return;
            snap.version = g_snap.version + 1;
            g_snap = std::move(snap);
            notify = g_subs;
        }
        for (auto& n : notify) PostMessageW(n.first, n.second, 0, 0);
    }

    static bool Same(const Snapshot& a, const Snapshot& b) {
        if (a.ready != b.ready || a.masterPresent != b.masterPresent || ToPercent(a.masterVolume) != ToPercent(b.masterVolume) ||
            a.masterVolume != b.masterVolume || a.masterMuted != b.masterMuted || a.deviceName != b.deviceName || a.apps.size() != b.apps.size())
            return false;
        for (size_t i = 0; i < a.apps.size(); i++) {
            const App &x = a.apps[i], &y = b.apps[i];
            if (x.key != y.key || x.name != y.name || x.volume != y.volume || x.muted != y.muted || x.active != y.active ||
                x.iconPath != y.iconPath || x.sessions != y.sessions || x.pids != y.pids)
                return false;
        }
        return true;
    }
};

void SaveRemembered() {
    std::vector<std::wstring> lines;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (!g_savedDirty) return;
        g_savedDirty = false;
        lines = SavedToLines(g_saved);
    }
    std::wstring multi;
    for (auto& s : lines) multi += s + L'\0';
    multi += L'\0';
    RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"AppVolumes", REG_MULTI_SZ, multi.c_str(), (DWORD)(multi.size() * sizeof(wchar_t)));
}

void Run() {
    HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Worker w;
    void* raw = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IMMDeviceEnumerator), &raw)) && raw) {
        w.en = static_cast<IMMDeviceEnumerator*>(raw);
        w.enRegistered = SUCCEEDED(w.en->RegisterEndpointNotificationCallback(&g_sink));
        w.OpenDevices();
        w.Sync();
        w.Publish();
    }
    for (;;) {
        bool dirty;
        ULONGLONG since;
        {
            std::lock_guard<std::mutex> l(g_lock);
            dirty = g_savedDirty;
            since = GetTickCount64() - g_savedChangedAt;
        }
        // Remembered levels are written once the slider has rested for a moment.
        DWORD timeout = !dirty ? INFINITE : since >= 1500 ? 0 : (DWORD)(1500 - since);
        if (WaitForSingleObject(g_wake, timeout) == WAIT_TIMEOUT) {
            SaveRemembered();
            continue;
        }
        unsigned f = g_flags.exchange(0);
        if (f & kStop) break;
        if (!w.en) continue;
        if (f & kDevices) {
            w.OpenDevices();
            f |= kRebuild;
        }
        if (f & kRebuild) w.Sync();
        if (f & kCommands) w.RunCommands();
        w.Publish();
    }
    if (w.en) {
        w.DropDevices();
        if (w.enRegistered) w.en->UnregisterEndpointNotificationCallback(&g_sink);
        w.en->Release();
    }
    SaveRemembered();
    if (SUCCEEDED(init)) CoUninitialize();
}

void LoadRememberLocked() {
    if (g_rememberLoaded) return;
    g_rememberLoaded = true;
    DWORD v = 0, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"RememberAppVolumes", RRF_RT_REG_DWORD, nullptr, &v, &sz);
    g_remember = v != 0;
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"AppVolumes", RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &bytes) == ERROR_SUCCESS && bytes) {
        std::vector<wchar_t> buf(bytes / sizeof(wchar_t) + 2, 0);
        if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"AppVolumes", RRF_RT_REG_MULTI_SZ, nullptr, buf.data(), &bytes) == ERROR_SUCCESS) {
            std::vector<std::wstring> lines;
            for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) lines.push_back(p);
            g_saved = SavedFromLines(lines);
        }
    }
}

void EnsureRunning() {
    if (g_thread.joinable()) return;
    if (!g_wake) g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_flags = 0;
    g_thread = std::thread(Run);
}

void StopIfIdle() {
    bool idle;
    {
        std::lock_guard<std::mutex> l(g_lock);
        idle = g_subs.empty() && !g_remember;
    }
    if (!idle || !g_thread.joinable()) return;
    Wake(kStop);
    g_thread.join();
    std::lock_guard<std::mutex> l(g_lock);
    unsigned v = g_snap.version;
    g_snap = Snapshot{};
    g_snap.version = v + 1;
    g_cmds.clear();
}

void Queue(Cmd c) {
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_cmds.push_back(std::move(c));
    }
    Wake(kCommands);
}

}  // namespace

void Subscribe(HWND hwnd, UINT msg) {
    {
        std::lock_guard<std::mutex> l(g_lock);
        LoadRememberLocked();
        for (auto& s : g_subs)
            if (s.first == hwnd) { s.second = msg; return; }
        g_subs.push_back({ hwnd, msg });
    }
    EnsureRunning();
}

void Unsubscribe(HWND hwnd) {
    {
        std::lock_guard<std::mutex> l(g_lock);
        for (size_t i = 0; i < g_subs.size(); i++)
            if (g_subs[i].first == hwnd) { g_subs.erase(g_subs.begin() + (long)i); break; }
    }
    StopIfIdle();
}

Snapshot Get() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_snap;
}

void SetVolume(const std::wstring& key, float scalar) { Queue({ kCmdVolume, key, std::min(1.0f, std::max(0.0f, scalar)), false }); }
void SetMute(const std::wstring& key, bool muted) { Queue({ kCmdMute, key, 0, muted }); }
void SetMasterVolume(float scalar) { Queue({ kCmdMasterVolume, L"", std::min(1.0f, std::max(0.0f, scalar)), false }); }
void SetMasterMute(bool muted) { Queue({ kCmdMasterMute, L"", 0, muted }); }

bool Remember() {
    std::lock_guard<std::mutex> l(g_lock);
    LoadRememberLocked();
    return g_remember;
}

void SetRemember(bool on) {
    {
        std::lock_guard<std::mutex> l(g_lock);
        LoadRememberLocked();
        g_remember = on;
    }
    DWORD v = on ? 1 : 0;
    RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"RememberAppVolumes", REG_DWORD, &v, sizeof(v));
    if (on) EnsureRunning();
    else StopIfIdle();
}

void Init() {
    if (Remember()) EnsureRunning();
}

void Shutdown() {
    if (!g_thread.joinable()) return;
    Wake(kStop);
    g_thread.join();
}

}  // namespace app_volume

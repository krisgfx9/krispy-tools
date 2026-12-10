#include "taskbar.h"

#include "i18n.h"
#include "krispy_sync.h"

#include <uiautomation.h>
#include <algorithm>

// Moved out of BatteryHub's widget.cpp, so every Krispy app with a taskbar strip reads the taskbars the same way.

using namespace taskbar;

namespace {

// Windows 11 puts the Widgets (weather) button right next to the tray when the taskbar is
// left-aligned (start-aligned on right-to-left Windows). It is XAML, so only UI Automation knows
// where it is. The element is looked up once per taskbar; its rectangle is re-read every few
// seconds because the weather text changes its width.
//
// UI Automation calls go to Explorer and wait for its UI thread, while a strip is a child window
// of the taskbar, so Explorer in turn waits for the strip's UI thread whenever it lays out or sends input to
// it. Making those calls from the UI thread deadlocks both: Explorer is reported hung
// ("Cross-process", waiting on BatteryHub.exe) and restarted, again and again. So the lookup
// runs on its own thread, which owns no windows, and the UI thread only reads the last rectangle.
SRWLOCK g_wbLock = SRWLOCK_INIT;
RECT g_wbRect{};             // last Widgets button rectangle (screen), empty when unknown
HWND g_wbRectBar;            // taskbar g_wbRect was found in (guarded by g_wbLock)
HWND g_wbTaskbar;            // taskbar to search, null while there is no widget (guarded by g_wbLock)
HANDLE g_wbWake;             // auto-reset: wakes the lookup thread early

std::vector<Span> g_spans;   // guarded by g_wbLock
bool g_wbMirrors;            // guarded by g_wbLock: measure secondary taskbars too
bool g_wbFarLeft;            // guarded by g_wbLock: measure the primary taskbar too (far-left spot)
std::vector<HWND> g_wbExtra; // guarded by g_wbLock: taskbars another strip sits on (MeasureTaskbars)

IUIAutomationCondition* StringCondition(IUIAutomation* uia, PROPERTYID prop, const wchar_t* value) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(value);
    IUIAutomationCondition* c = nullptr;
    if (v.bstrVal) uia->CreatePropertyCondition(prop, v, &c);
    VariantClear(&v);
    return c;
}

Span MeasureSpan(IUIAutomation* uia, HWND bar) {
    Span s;
    s.bar = bar;
    RECT br{};
    IUIAutomationElement* root = nullptr;
    if (!GetWindowRect(bar, &br) || FAILED(uia->ElementFromHandle(bar, &root)) || !root) return s;
    s.measured = true;
    s.rtl = (GetWindowLongW(bar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0;
    bool v = IsVertical(br);
    auto inBar = [&](const RECT& r) {
        return Hi(r, v) > Lo(r, v) && Lo(r, v) >= Lo(br, v) && Hi(r, v) <= Hi(br, v);
    };
    if (IUIAutomationCondition* clock = StringCondition(uia, UIA_AutomationIdPropertyId, L"SystemTrayIcon")) {
        IUIAutomationElementArray* all = nullptr;
        int n = 0;
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, clock, &all)) && all && SUCCEEDED(all->get_Length(&n)))
            for (int i = 0; i < n; i++) {  // leftmost of the clock area's buttons
                IUIAutomationElement* el = nullptr;
                RECT r{};
                if (SUCCEEDED(all->GetElement(i, &el)) && el && SUCCEEDED(el->get_CurrentBoundingRectangle(&r)) && inBar(r)) {
                    if (!s.hasClock || Lo(r, v) < s.clockLeft) s.clockLeft = Lo(r, v);
                    if (!s.hasClock || r.right > s.clockRight) s.clockRight = r.right;
                    s.hasClock = true;
                }
                if (el) el->Release();
            }
        if (all) all->Release();
        clock->Release();
    }
    if (IUIAutomationCondition* wbCond = StringCondition(uia, UIA_AutomationIdPropertyId, L"WidgetsButton")) {
        IUIAutomationElement* wbEl = nullptr;
        RECT r{};
        if (SUCCEEDED(root->FindFirst(TreeScope_Descendants, wbCond, &wbEl)) && wbEl &&
            SUCCEEDED(wbEl->get_CurrentBoundingRectangle(&r)) && inBar(r)) {
            s.widgets = r;
            s.hasWidgets = true;
        }
        if (wbEl) wbEl->Release();
        wbCond->Release();
    }
    if (IUIAutomationCondition* task = StringCondition(uia, UIA_ClassNamePropertyId, L"Taskbar.TaskListButtonAutomationPeer")) {
        IUIAutomationElementArray* all = nullptr;
        int n = 0;
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, task, &all)) && all && SUCCEEDED(all->get_Length(&n)))
            for (int i = 0; i < n; i++) {
                IUIAutomationElement* el = nullptr;
                RECT r{};
                if (SUCCEEDED(all->GetElement(i, &el)) && el && SUCCEEDED(el->get_CurrentBoundingRectangle(&r)) && inBar(r)) {
                    if (!s.hasFirst || r.left < s.firstLeft) {
                        s.firstLeft = r.left;
                        s.hasFirst = true;
                    }
                    s.appsLo = s.hasApps ? std::min(s.appsLo, Lo(r, v)) : Lo(r, v);
                    s.appsHi = s.hasApps ? std::max(s.appsHi, Hi(r, v)) : Hi(r, v);
                    s.hasApps = true;
                    if ((!s.hasClock || Hi(r, v) <= s.clockLeft) && (!s.hasWidgets || Hi(r, v) <= Lo(s.widgets, v)) &&
                        (!s.hasTasks || Hi(r, v) > s.tasksRight)) {
                        s.tasksRight = Hi(r, v);
                        s.hasTasks = true;
                    }
                    if (s.rtl && !v && (!s.hasClock || r.left >= s.clockRight) &&
                        (!s.hasWidgets || r.left >= s.widgets.right) && (!s.hasRtlTasks || r.left < s.rtlTasksLeft)) {
                        s.rtlTasksLeft = r.left;
                        s.hasRtlTasks = true;
                    }
                }
                if (el) el->Release();
            }
        if (all) all->Release();
        task->Release();
    }
    if (IUIAutomationCondition* start = StringCondition(uia, UIA_AutomationIdPropertyId, L"StartButton")) {
        IUIAutomationElement* el = nullptr;
        RECT r{};
        if (SUCCEEDED(root->FindFirst(TreeScope_Descendants, start, &el)) && el &&
            SUCCEEDED(el->get_CurrentBoundingRectangle(&r)) && inBar(r)) {
            if (!s.hasFirst || r.left < s.firstLeft) {
                s.firstLeft = r.left;
                s.hasFirst = true;
            }
            s.appsLo = s.hasApps ? std::min(s.appsLo, Lo(r, v)) : Lo(r, v);
            s.appsHi = s.hasApps ? std::max(s.appsHi, Hi(r, v)) : Hi(r, v);
            s.hasApps = true;
        }
        if (el) el->Release();
        start->Release();
    }
    root->Release();
    return s;
}

Column g_column;  // guarded by g_wbLock

bool IsVerticalBar(HWND bar) {
    RECT r{};
    return GetWindowRect(bar, &r) && r.bottom - r.top > r.right - r.left;
}

Column MeasureColumn(IUIAutomation* uia, HWND bar) {
    Column c;
    c.bar = bar;
    RECT br{}, tr{};
    HWND tray = FindWindowExW(bar, nullptr, L"TrayNotifyWnd", nullptr);
    IUIAutomationElement* root = nullptr;
    if (!tray || !GetWindowRect(tray, &tr) || !GetWindowRect(bar, &br)) return c;
    if (FAILED(uia->ElementFromHandle(bar, &root)) || !root) return c;
    // XAML elements have no window of their own; this leaves out our strip and the taskbar's legacy
    // child windows (ReBarWindow32 and friends still exist on Windows 11, with stale rectangles).
    VARIANT none;
    VariantInit(&none);
    none.vt = VT_I4;
    none.lVal = 0;
    IUIAutomationCondition* xaml = nullptr;
    IUIAutomationCacheRequest* req = nullptr;
    IUIAutomationElementArray* all = nullptr;
    int n = 0;
    // One cross-process call for all rectangles.
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_NativeWindowHandlePropertyId, none, &xaml)) && xaml &&
        SUCCEEDED(uia->CreateCacheRequest(&req)) && req &&
        SUCCEEDED(req->AddProperty(UIA_BoundingRectanglePropertyId)) &&
        SUCCEEDED(root->FindAllBuildCache(TreeScope_Descendants, xaml, req, &all)) && all &&
        SUCCEEDED(all->get_Length(&n))) {
        c.measured = true;
        for (int i = 0; i < n; i++) {
            IUIAutomationElement* el = nullptr;
            RECT r{};
            // Elements reaching below the tray's top are the tray icons and the frame around everything.
            if (SUCCEEDED(all->GetElement(i, &el)) && el && SUCCEEDED(el->get_CachedBoundingRectangle(&r)) &&
                r.bottom > r.top && r.right > r.left && r.left >= br.left && r.right <= br.right && r.top >= br.top && r.bottom <= tr.top) {
                c.top = c.any ? std::min(c.top, (int)r.top) : (int)r.top;
                c.bottom = c.any ? std::max(c.bottom, (int)r.bottom) : (int)r.bottom;
                c.any = true;
            }
            if (el) el->Release();
        }
    }
    if (all) all->Release();
    if (req) req->Release();
    if (xaml) xaml->Release();
    root->Release();
    return c;
}

DWORD WINAPI WidgetsButtonThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IUIAutomation* uia = nullptr;
    IUIAutomationElement* btn = nullptr;
    HWND btnBar = nullptr;
    bool column = false;  // vertical XAML taskbar: its task buttons come and go, so look more often
    bool extra = false;   // another strip (Now Playing) wants taskbars measured
    for (;;) {
        // No main taskbar watched (tray-icon mode) and nothing else to measure: sleep until there is.
        DWORD wait = btnBar ? (column ? 1500 : 5000) : INFINITE;
        if (extra) wait = std::min<DWORD>(wait, 2000);  // its spot depends on task buttons that come and go
        WaitForSingleObject(g_wbWake, wait);
        AcquireSRWLockShared(&g_wbLock);
        HWND bar = g_wbTaskbar;
        ReleaseSRWLockShared(&g_wbLock);
        if (btn && bar != btnBar) { btn->Release(); btn = nullptr; }
        btnBar = bar;
        RECT r{};
        AcquireSRWLockShared(&g_wbLock);
        std::vector<HWND> extraBars = g_wbExtra;
        ReleaseSRWLockShared(&g_wbLock);
        extra = !extraBars.empty();
        if (!uia && extra)
            CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&uia);
        if (bar && IsWindow(bar)) {
            if (!uia)
                CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&uia);
            if (uia && !btn) {
                IUIAutomationElement* root = nullptr;
                IUIAutomationCondition* cond = nullptr;
                VARIANT id;
                VariantInit(&id);
                id.vt = VT_BSTR;
                id.bstrVal = SysAllocString(L"WidgetsButton");
                if (SUCCEEDED(uia->ElementFromHandle(bar, &root)) && root &&
                    SUCCEEDED(uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, id, &cond)) && cond)
                    root->FindFirst(TreeScope_Descendants, cond, &btn);
                VariantClear(&id);
                if (cond) cond->Release();
                if (root) root->Release();
            }
            if (btn && FAILED(btn->get_CurrentBoundingRectangle(&r))) {
                btn->Release();  // stale (Widgets turned off, Explorer restarted): look it up again next time
                btn = nullptr;
                r = {};
            }
        }
        AcquireSRWLockShared(&g_wbLock);
        bool mirrors = g_wbMirrors, farLeft = g_wbFarLeft;
        ReleaseSRWLockShared(&g_wbLock);
        std::vector<Span> spans;
        if (bar && farLeft && uia && IsWindow(bar) && IsXamlTaskbar(bar)) spans.push_back(MeasureSpan(uia, bar));
        if (bar && mirrors && uia)
            for (HWND t = FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr); t;
                 t = FindWindowExW(nullptr, t, L"Shell_SecondaryTrayWnd", nullptr))
                if (IsXamlTaskbar(t)) spans.push_back(MeasureSpan(uia, t));  // Windows 10 bars have real child windows
        for (HWND t : extraBars)
            if (uia && IsWindow(t) && IsXamlTaskbar(t) &&
                std::none_of(spans.begin(), spans.end(), [t](const Span& s) { return s.bar == t; }))
                spans.push_back(MeasureSpan(uia, t));
        Column col;
        column = bar && uia && IsWindow(bar) && IsVerticalBar(bar) && IsXamlTaskbar(bar);
        if (column) col = MeasureColumn(uia, bar);
        AcquireSRWLockExclusive(&g_wbLock);
        g_column = col;
        if (bar && g_wbTaskbar == bar) {  // drop a result for a taskbar we no longer sit on
            g_wbRect = r;
            g_wbRectBar = bar;
        }
        g_spans = std::move(spans);
        ReleaseSRWLockExclusive(&g_wbLock);
    }
}


// Starts the lookup thread on first use.
void StartLookupThreadImpl() {
    if (g_wbWake) return;
    g_wbWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE t = g_wbWake ? CreateThread(nullptr, 0, WidgetsButtonThread, nullptr, 0, nullptr) : nullptr;
    if (t) CloseHandle(t);
}

bool g_makeRoom = true;  // "Make room for other taskbar widgets"
bool g_displayFusion = false;

// The model part of a monitor id: "AUO7EAD" in \\?\DISPLAY#AUO7EAD#4&300ab7d&0&UID8388688#{...}.
// A laptop panel gets a different instance path when a MUX / Advanced Optimus switch moves it between the
// integrated and the NVIDIA GPU, so its full id changes from one boot to the next; this part does not.
std::wstring MonitorModel(const std::wstring& id) {
    size_t a = id.find(L"DISPLAY#");
    if (a == std::wstring::npos) return L"";
    a += 8;
    size_t b = id.find(L'#', a);
    return b == std::wstring::npos ? L"" : id.substr(a, b - a);
}

HWND WatchedBar() {
    AcquireSRWLockShared(&g_wbLock);
    HWND b = g_wbTaskbar;
    ReleaseSRWLockShared(&g_wbLock);
    return b;
}

bool IsOwnClass(HWND w, const wchar_t* cls) {
    wchar_t name[64] = {};
    return cls && GetClassNameW(w, name, ARRAYSIZE(name)) && !wcscmp(name, cls);
}

}  // namespace

namespace taskbar {

bool IsXamlTaskbar(HWND bar) {
    return FindWindowExW(bar, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr) != nullptr;
}

void MarkStrip(HWND strip) {
    if (strip) SetPropW(strip, krispy::kStripProp, reinterpret_cast<HANDLE>(1));
}

void UnmarkStrip(HWND strip) {
    if (strip) RemovePropW(strip, krispy::kStripProp);
}

// Points the lookup thread at `taskbar` (null to idle it), starting the thread on first use.
// The last rectangle is kept for its taskbar, so switching from tray-icon back to taskbar mode on the
// same taskbar steps past the Widgets button straight away instead of after the next lookup.
void WatchMainTaskbar(HWND taskbar) {
    AcquireSRWLockExclusive(&g_wbLock);
    g_wbTaskbar = taskbar;
    ReleaseSRWLockExclusive(&g_wbLock);
    if (taskbar) StartLookupThreadImpl();  // idling a thread that never ran needs no thread
    if (g_wbWake) SetEvent(g_wbWake);
}

// Never blocks: returns what the lookup thread last found on the current taskbar.
RECT WidgetsButtonRect() {
    AcquireSRWLockShared(&g_wbLock);
    RECT r = g_wbRectBar && g_wbRectBar == g_wbTaskbar ? g_wbRect : RECT{};
    ReleaseSRWLockShared(&g_wbLock);
    return r;
}

void SetMeasureMain(bool on) {
    AcquireSRWLockExclusive(&g_wbLock);
    g_wbFarLeft = on;
    ReleaseSRWLockExclusive(&g_wbLock);
    if (on && g_wbWake) SetEvent(g_wbWake);  // measure the taskbar now, not in 5 s
}

void SetMeasureSecondary(bool on) {
    AcquireSRWLockExclusive(&g_wbLock);
    bool changed = g_wbMirrors != on;
    g_wbMirrors = on;
    ReleaseSRWLockExclusive(&g_wbLock);
    if (changed && on && g_wbWake) SetEvent(g_wbWake);  // measure the new taskbar now, not in 5 s
}

bool SpanOf(HWND bar, Span& out) {
    bool found = false;
    AcquireSRWLockShared(&g_wbLock);
    for (const auto& s : g_spans)
        if (s.bar == bar) {
            out = s;
            found = true;
            break;
        }
    ReleaseSRWLockShared(&g_wbLock);
    return found;
}

Column MainColumn() {
    AcquireSRWLockShared(&g_wbLock);
    Column c = g_column;
    ReleaseSRWLockShared(&g_wbLock);
    return c;
}

void SetMakeRoom(bool on) { g_makeRoom = on; }
bool MakeRoom() { return g_makeRoom; }

std::vector<RECT> OtherAppWidgets(HWND taskbar, const RECT& bar, bool vertical) {
    DWORD explorer = 0, pid = 0;
    GetWindowThreadProcessId(taskbar, &explorer);
    const DWORD self = GetCurrentProcessId();
    const LONG span = vertical ? bar.bottom - bar.top : bar.right - bar.left;
    std::vector<RECT> others;
    auto consider = [&](HWND c, bool topLevel) {
        if (!IsWindowVisible(c)) return;
        GetWindowThreadProcessId(c, &pid);
        RECT r;
        if (pid == explorer || pid == self || krispy::IsKrispyStrip(c) || !GetWindowRect(c, &r) || r.right <= r.left || r.bottom <= r.top) return;
        // A window docked over the taskbar has to be topmost to show there; anything else is just behind it.
        if (topLevel && (!(GetWindowLongW(c, GWL_EXSTYLE) & WS_EX_TOPMOST) || r.left < bar.left || r.right > bar.right ||
                         r.top < bar.top || r.bottom > bar.bottom))
            return;
        if ((vertical ? r.bottom - r.top : r.right - r.left) > span / 3) return;  // not a small widget
        others.push_back(r);
    };
    for (HWND c = GetWindow(taskbar, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) consider(c, false);
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) consider(w, true);
    return others;
}

void MeasureTaskbars(const std::vector<HWND>& bars) {
    AcquireSRWLockExclusive(&g_wbLock);
    bool changed = g_wbExtra != bars;
    g_wbExtra = bars;
    ReleaseSRWLockExclusive(&g_wbLock);
    if (!bars.empty()) StartLookupThreadImpl();
    if (changed && g_wbWake) SetEvent(g_wbWake);  // measure the new taskbars now, not in a few seconds
}

bool CoveredByOthers(HWND w) {
    const DWORD self = GetCurrentProcessId();
    for (HWND above = GetWindow(w, GW_HWNDPREV); above; above = GetWindow(above, GW_HWNDPREV)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(above, &pid);
        if (pid != self && !krispy::IsKrispyStrip(above)) return true;
    }
    return false;
}

bool ReadTaskbar(HWND bar, strip_place::Taskbar& out, bool withStrips, const wchar_t* ownClass) {
    RECT br{};
    if (!bar || !IsWindow(bar) || !IsWindowVisible(bar) || !GetWindowRect(bar, &br) || br.right <= br.left || br.bottom <= br.top)
        return false;
    auto conv = [](const RECT& r) { return strip_place::Rect{ r.left, r.top, r.right, r.bottom }; };
    out = strip_place::Taskbar{};
    out.bar = conv(br);
    const bool v = out.vertical = IsVertical(br);
    out.rtl = !v && (GetWindowLongW(bar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0;
    // The far end of the bar from `at` on (the clock / notification area and everything after it).
    auto trayFrom = [&](int at) {
        out.hasTray = true;
        out.tray = v ? strip_place::Rect{ br.left, at, br.right, br.bottom }
                 : out.rtl ? strip_place::Rect{ br.left, br.top, at, br.bottom } : strip_place::Rect{ at, br.top, br.right, br.bottom };
    };
    const UINT dpi = GetDpiForWindow(bar);
    const int endInset = MulDiv(8, dpi ? (int)dpi : 96, 96);
    const int barEnd = v ? br.bottom - endInset : out.rtl ? br.left + endInset : br.right - endInset;
    // The notification area: a real window on the main taskbar (and on StartAllBack's secondary ones).
    HWND tray = FindWindowExW(bar, nullptr, L"TrayNotifyWnd", nullptr);
    RECT tr{};
    if (tray && IsWindowVisible(tray) && GetWindowRect(tray, &tr) && tr.right > tr.left && tr.bottom > tr.top) {
        out.hasTray = true;
        out.tray = conv(tr);
    } else if (!IsXamlTaskbar(bar)) {  // Windows 10 secondary taskbar: the clock is a child window (absent when off)
        HWND clock = FindWindowExW(bar, nullptr, L"ClockButton", nullptr);
        RECT cr{};
        trayFrom(clock && IsWindowVisible(clock) && GetWindowRect(clock, &cr) ? (v ? cr.top : out.rtl ? cr.right : cr.left) : barEnd);
    }
    // Windows 11 keeps its buttons in XAML: the lookup thread's last UI Automation reading (none on Windows 10,
    // where the task buttons are not known and "after the apps" falls back to next to the levels).
    AcquireSRWLockShared(&g_wbLock);
    for (const auto& s : g_spans)
        if (s.bar == bar && s.measured) {
            if (!out.hasTray) trayFrom(!s.hasClock ? barEnd : out.rtl ? s.clockRight : s.clockLeft);
            if (s.hasApps) {
                out.hasApps = true;
                out.apps = v ? strip_place::Rect{ br.left, s.appsLo, br.right, s.appsHi } : strip_place::Rect{ s.appsLo, br.top, s.appsHi, br.bottom };
            }
            if (s.hasWidgets) out.others.push_back(conv(s.widgets));
        }
    ReleaseSRWLockShared(&g_wbLock);
    if (bar == WatchedBar()) {
        RECT wb = WidgetsButtonRect();
        if (wb.right > wb.left) out.others.push_back(conv(wb));
    }
    // Windows 10 News and Interests / weather, next to the tray.
    for (const wchar_t* cls : { L"ShellFeedsTaskbarViewWindow", L"DynamicContent2" }) {
        HWND feeds = FindWindowExW(bar, nullptr, cls, nullptr);
        RECT fr{};
        if (feeds && IsWindowVisible(feeds) && GetWindowRect(feeds, &fr) && fr.right > fr.left) out.others.push_back(conv(fr));
    }
    // Windows 10's Start button is a window of its own (Windows 11's is in the apps measured above).
    if (!IsXamlTaskbar(bar)) {
        HWND start = FindWindowExW(bar, nullptr, L"Start", nullptr);
        RECT sr{};
        if (start && IsWindowVisible(start) && GetWindowRect(start, &sr) && sr.right > sr.left) out.others.push_back(conv(sr));
    }
    // The strips of every Krispy app on this taskbar (any process) but the caller's own, and other apps' widgets
    // while "Make room" is on.
    for (HWND c = withStrips ? GetWindow(bar, GW_CHILD) : nullptr; c; c = GetWindow(c, GW_HWNDNEXT)) {
        RECT r{};
        if (!krispy::IsKrispyStrip(c) || IsOwnClass(c, ownClass)) continue;
        if (IsWindowVisible(c) && GetWindowRect(c, &r) && r.right > r.left) out.others.push_back(conv(r));
    }
    if (g_makeRoom)
        for (const RECT& r : OtherAppWidgets(bar, br, v)) out.others.push_back(conv(r));
    return true;
}

void SetDisplayFusionTaskbars(bool on) { g_displayFusion = on; }
bool DisplayFusionTaskbarsOn() { return g_displayFusion; }

// DisplayFusion (opt-in, untested without DisplayFusion): its own taskbars on the other monitors are top-level
// windows of class "DFTaskbar:<GUID>" (a new GUID each time DisplayFusion starts; its start button is
// "DFTaskbarStartButtonV2:<GUID>") in DisplayFusion.exe, docked to the monitor's edge as app bars.
bool IsDisplayFusionTaskbar(HWND w) {
    wchar_t cls[64] = {};
    if (!GetClassNameW(w, cls, ARRAYSIZE(cls)) || wcsncmp(cls, L"DFTaskbar:", 10)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!p) return false;
    wchar_t path[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    bool ok = QueryFullProcessImageNameW(p, 0, path, &n);
    CloseHandle(p);
    if (!ok) return false;
    const wchar_t* exe = wcsrchr(path, L'\\');
    return !_wcsicmp(exe ? exe + 1 : path, L"DisplayFusion.exe");
}

// DisplayFusion's visible taskbars. Only looked for while that option is on (or `always`, for the menu).
std::vector<HWND> DisplayFusionTaskbars(bool always) {
    std::vector<HWND> out;
    if (!g_displayFusion && !always) return out;
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        if (IsWindowVisible(w) && IsDisplayFusionTaskbar(w)) reinterpret_cast<std::vector<HWND>*>(lp)->push_back(w);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;
}

std::vector<HWND> OtherTaskbars(HWND mainBar) {
    if (!mainBar) mainBar = FindWindowW(L"Shell_TrayWnd", nullptr);
    std::vector<HWND> out;
    for (HWND t = FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr); t;
         t = FindWindowExW(nullptr, t, L"Shell_SecondaryTrayWnd", nullptr)) {
        if (IsWindowVisible(t)) out.push_back(t);  // horizontal or vertical: PositionMirror handles both
    }
    // DisplayFusion's taskbars count as secondary ones, except on a monitor that already has a Windows taskbar
    // (the main one, or Windows' own secondary taskbar left on), so no monitor gets two strips.
    for (HWND d : DisplayFusionTaskbars()) {
        HMONITOR mon = MonitorFromWindow(d, MONITOR_DEFAULTTONULL);
        bool taken = !mon || (mainBar && MonitorFromWindow(mainBar, MONITOR_DEFAULTTONULL) == mon);
        for (HWND t : out) taken |= MonitorFromWindow(t, MONITOR_DEFAULTTONULL) == mon;
        if (!taken) out.push_back(d);
    }
    return out;
}

bool DisplayFusionRunning() { return !DisplayFusionTaskbars(true).empty(); }

// A monitor's lasting identity: its device interface name, which survives reboots, Explorer restarts and
// Windows renumbering the displays (falls back to "\\.\DISPLAYn").
std::wstring MonitorIdOf(HMONITOR mon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return L"";
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME) && dd.DeviceID[0]) return dd.DeviceID;
    return mi.szDevice;
}
std::wstring TaskbarMonitorId(HWND bar) { return MonitorIdOf(MonitorFromWindow(bar, MONITOR_DEFAULTTONULL)); }

// "Display 3 (right)": the number Windows gives the display and where it sits next to the main one.
std::wstring MonitorLabel(HWND bar) {
    MONITORINFOEXW mi{}, pm{};
    mi.cbSize = pm.cbSize = sizeof(MONITORINFOEXW);
    HMONITOR mon = MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(mon, &mi)) return T(L"Other monitor");
    std::wstring dev = mi.szDevice;
    size_t d = dev.find(L"DISPLAY");
    std::wstring label = d != std::wstring::npos ? TF(L"Display {number}", { { L"number", dev.substr(d + 7) } }) : T(L"Other monitor");
    POINT origin{ 0, 0 };
    if (GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &pm)) {
        int dx = (mi.rcMonitor.left + mi.rcMonitor.right - pm.rcMonitor.left - pm.rcMonitor.right) / 2;
        int dy = (mi.rcMonitor.top + mi.rcMonitor.bottom - pm.rcMonitor.top - pm.rcMonitor.bottom) / 2;
        label += std::wstring(L" (") + T(abs(dx) >= abs(dy) ? (dx < 0 ? L"left" : L"right") : (dy < 0 ? L"above" : L"below")) + L")";
    }
    return label;
}

int FindMonitor(const std::vector<std::wstring>& ids, const std::wstring& choice) {
    for (size_t i = 0; i < ids.size(); i++)
        if (ids[i] == choice) return (int)i;
    std::wstring model = MonitorModel(choice);
    int found = -1;
    if (!model.empty())
        for (size_t i = 0; i < ids.size(); i++)
            if (MonitorModel(ids[i]) == model) {
                if (found >= 0) return -1;  // two monitors of that model: can't tell which one was chosen
                found = (int)i;
            }
    return found;
}

std::vector<MonitorOption> OtherMonitors(HWND mainBar) {
    std::vector<MonitorOption> out;
    for (HWND b : OtherTaskbars(mainBar)) out.push_back({ TaskbarMonitorId(b), MonitorLabel(b) });
    std::sort(out.begin(), out.end(), [](const MonitorOption& a, const MonitorOption& b) { return a.label < b.label; });
    return out;
}

// The taskbar's colour while "Show accent colour on Start and taskbar" is on (false when it is off): the
// shade Windows keeps for Start and the taskbar, so hover cards and tooltips can match the bar like the
// notification area's flyouts do. Read on use, so it follows the setting without a restart.
bool AccentColor(COLORREF& c) {
    DWORD v = 0, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"ColorPrevalence", RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS || !v)
        return false;
    const wchar_t* accent = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";
    sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, accent, L"StartColorMenu", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS) {
        c = RGB(GetRValue(v), GetGValue(v), GetBValue(v));  // stored as 0xAABBGGRR
        return true;
    }
    BYTE pal[32]{};
    sz = sizeof(pal);
    if (RegGetValueW(HKEY_CURRENT_USER, accent, L"AccentPalette", RRF_RT_REG_BINARY, nullptr, pal, &sz) == ERROR_SUCCESS && sz >= 20) {
        c = RGB(pal[16], pal[17], pal[18]);  // the first dark shade of the accent
        return true;
    }
    return false;
}

}  // namespace taskbar

// See taskbar_widget.h. The placing, dragging and floating follow the Now Playing strip (apps/nowplaying/src/
// now_playing.cpp), for one simple strip per taskbar.
#include "taskbar_widget.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "i18n.h"
#include "krispy_sync.h"
#include "strip_place.h"
#include "taskbar.h"

namespace taskbar_widget {
namespace {

constexpr UINT_PTR kFollowTimer = 1, kCardTimer = 2, kNeighbourTimer = 3;
constexpr UINT WM_REPLACE = WM_APP + 1;  // to the host: re-create / re-place the strips (not inside their messages)
constexpr const wchar_t* kHostClass = L"KrispyTaskbarWidgetHost";
constexpr const wchar_t* kCardClass = L"KrispyTaskbarWidgetCard";
constexpr const wchar_t* kKey = L"Software\\WirelessBattery";

// Where it shows: the first four are strip_place::Spot.
enum Mode : int { kNextToTray = 0, kFarLeft, kAfterApps, kCentre, kFloat, kDragged, kModes };
constexpr int kSizes[] = { 85, 100, 120 };  // percent: small, normal, large

struct Settings {
    int mode = kNextToTray;
    int along = -1;                 // dragged: where on the bar (strip_place::AlongFraction)
    std::wstring monitor = L"main"; // "main", "all" or one other monitor's id
    int fx = 10000, fy = 10000;     // floating: place in the work area (strip_place::FloatRect), bottom right
    std::wstring floatMonitor;
    bool locked = false, plate = false, card = true;
    int size = 1;
} g_set;

struct Strip {
    HWND wnd = nullptr, bar = nullptr;  // bar: the taskbar it is a child of; null when floating
    SIZE size{};
    int dpi = 0;                        // the taskbar's (or monitor's) DPI, before the size setting
    bool vertical = false;
    int thick = 0;
    RECT shown{};                       // where it was put (parent coordinates)
    bool placed = false, painted = false, tracking = false;
    POINT hot{ -1, -1 };
};

HINSTANCE g_inst;
const wchar_t* g_cls = nullptr;
std::wstring g_prefix;
Callbacks g_cb;
HWND g_host;
bool g_on = false;
std::vector<Strip> g_strips;
Strip g_ghost;                // the copy under the mouse while a taskbar strip is dragged
HWND g_card = nullptr;
HWND g_cardFor = nullptr;     // the strip the card belongs to
bool g_armed = false, g_dragging = false;
POINT g_downAt{}, g_grab{};
double g_grabFrac = 0.5;

// ---- settings ----

std::wstring Name(const wchar_t* what) { return g_prefix + what; }

int ReadInt(const wchar_t* what, int def) {
    DWORD v = 0, sz = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, kKey, Name(what).c_str(), RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS ? (int)v : def;
}
void WriteInt(const wchar_t* what, int v) {
    DWORD d = (DWORD)v;
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, Name(what).c_str(), REG_DWORD, &d, sizeof(d));
}
std::wstring ReadText(const wchar_t* what, const wchar_t* def) {
    wchar_t buf[512] = {};
    DWORD sz = sizeof(buf);
    return RegGetValueW(HKEY_CURRENT_USER, kKey, Name(what).c_str(), RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS ? buf : def;
}
void WriteText(const wchar_t* what, const std::wstring& v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, Name(what).c_str(), REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

void Load() {
    g_set = Settings{};
    g_set.mode = std::clamp(ReadInt(L"Spot", kNextToTray), 0, kModes - 1);
    g_set.along = ReadInt(L"Along", -1);
    if (g_set.mode == kDragged && g_set.along < 0) g_set.mode = kNextToTray;
    g_set.monitor = ReadText(L"Monitor", L"main");
    g_set.fx = std::clamp(ReadInt(L"FloatX", 10000), 0, 10000);
    g_set.fy = std::clamp(ReadInt(L"FloatY", 10000), 0, 10000);
    g_set.floatMonitor = ReadText(L"FloatMonitor", L"");
    g_set.locked = ReadInt(L"Locked", 0) != 0;
    g_set.plate = ReadInt(L"Plate", 0) != 0;
    g_set.card = ReadInt(L"Card", 1) != 0;
    g_set.size = std::clamp(ReadInt(L"Size", 1), 0, 2);
}

// ---- helpers ----

int Scale(int v, int dpi) { return MulDiv(v, dpi, 96); }
int Eff(int dpi) { return MulDiv(dpi ? dpi : 96, kSizes[g_set.size], 100); }

int MonitorDpi(HMONITOR mon) {
    using Fn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static Fn fn = [] {
        HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return shcore ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(shcore, "GetDpiForMonitor"))) : nullptr;
    }();
    UINT x = 0, y = 0;
    return fn && SUCCEEDED(fn(mon, 0, &x, &y)) && x ? (int)x : 96;
}

strip_place::Rect WorkArea(HMONITOR mon) {
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    return { mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom };
}

HMONITOR FloatMonitor() {
    if (!g_set.floatMonitor.empty()) {
        struct Entry { HMONITOR m; std::wstring id; };
        std::vector<Entry> mons;
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            reinterpret_cast<std::vector<Entry>*>(lp)->push_back({ m, taskbar::MonitorIdOf(m) });
            return TRUE;
        }, reinterpret_cast<LPARAM>(&mons));
        std::vector<std::wstring> ids;
        for (const auto& e : mons) ids.push_back(e.id);
        int i = taskbar::FindMonitor(ids, g_set.floatMonitor);
        if (i >= 0) return mons[i].m;
    }
    return MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
}

Strip* Find(HWND w) {
    if (g_ghost.wnd == w) return &g_ghost;
    for (auto& s : g_strips)
        if (s.wnd == w) return &s;
    return nullptr;
}

void HideCard();

// ---- painting ----

// Paints a strip at its size: the plate (always when floating), the hover plate, then the app's content.
// Draws the strip at its size. `at` (screen, or the taskbar's client area for a strip on it): where it goes, set in the same step, so a strip that
// changes width does not show for a moment at its old left edge before Move() puts it in place.
void Paint(Strip& s, const POINT* at = nullptr) {
    if (!s.wnd || s.size.cx <= 0 || s.size.cy <= 0) return;
    const int W = s.size.cx, H = s.size.cy, dpi = Eff(s.dpi);
    const bool light = LightTaskbar(), floating = !s.bar;
    tray_draw::Image img(W, H);
    const float rad = (float)Scale(floating ? 8 : 5, dpi);
    if (g_set.plate || floating) {
        img.FillRound(0, 0, (float)W, (float)H, rad, light ? tray_draw::Rgb{ 243, 243, 243 } : tray_draw::Rgb{ 36, 36, 36 }, floating ? 0.96f : 0.82f);
        img.StrokeRound(0, 0, (float)W, (float)H, rad, 1, light ? tray_draw::Rgb{ 0, 0, 0 } : tray_draw::Rgb{ 255, 255, 255 }, floating ? 0.12f : 0.07f);
    }
    if (s.hot.x >= 0 && !g_dragging)  // the taskbar buttons' hover plate
        img.FillRound(0, 0, (float)W, (float)H, rad, light ? tray_draw::Rgb{ 0, 0, 0 } : tray_draw::Rgb{ 255, 255, 255 }, light ? 0.06f : 0.08f);
    if (g_cb.paint) g_cb.paint(img, dpi, &s == &g_ghost ? POINT{ -1, -1 } : s.hot);

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB };
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp) {
        auto* p = static_cast<DWORD*>(bits);
        img.Premultiplied(p);
        for (int i = 0; i < W * H; ++i)
            if (!(p[i] >> 24)) p[i] = 0x01000000;  // all of it takes the mouse, not only the ink
        HGDIOBJ ob = SelectObject(mem, bmp);
        SIZE sz{ W, H };
        POINT src{ 0, 0 };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        POINT dst = at ? *at : POINT{};
        UpdateLayeredWindow(s.wnd, screen, at ? &dst : nullptr, &sz, mem, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mem, ob);
        DeleteObject(bmp);
        s.painted = true;
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

void Hide(Strip& s) {
    if (s.wnd && IsWindowVisible(s.wnd)) ShowWindow(s.wnd, SW_HIDE);
    s.placed = false;
    s.shown = {};
}

// Sent to the other Krispy strips on a taskbar (any app) when one moves or changes size, so they make room or close
// up now rather than at their next once-a-second look.
UINT StripMovedMsg() {
    static const UINT m = RegisterWindowMessageW(L"KrispyTools.StripMoved");
    return m;
}
void TellNeighbours(const Strip& s) {
    for (HWND c = GetWindow(s.bar, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        if (c != s.wnd && krispy::IsKrispyStrip(c) && IsWindowVisible(c)) PostMessageW(c, StripMovedMsg(), 0, 0);
}

// Puts the painted strip at (x, y) in its parent and shows it: above the taskbar's own content, or topmost floating.
void Move(Strip& s, int x, int y) {
    RECT want{ x, y, x + s.size.cx, y + s.size.cy };
    const bool covered = s.bar && taskbar::CoveredByOthers(s.wnd);
    if (covered || !IsWindowVisible(s.wnd) || !EqualRect(&want, &s.shown)) {
        const bool moved = !EqualRect(&want, &s.shown);
        SetWindowPos(s.wnd, s.bar ? HWND_TOP : HWND_TOPMOST, x, y, s.size.cx, s.size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        s.shown = want;
        if (moved && s.bar) TellNeighbours(s);
    }
    s.placed = true;
}

// Next to the tray, strips keep their order: one that grows pushes the strips on its far side (from the tray) along
// instead of jumping over them, which made two strips swap places with a jump. So those strips are not obstacles
// here; they see this one as theirs and move away.
void KeepOrder(const Strip& s, strip_place::Taskbar& t) {
    RECT me{};
    if (!s.placed || !IsWindowVisible(s.wnd) || !GetWindowRect(s.wnd, &me)) return;
    for (HWND c = GetWindow(s.bar, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        RECT r{};
        if (c == s.wnd || !krispy::IsKrispyStrip(c) || !IsWindowVisible(c) || !GetWindowRect(c, &r)) continue;
        const bool beyond = t.vertical ? r.top + r.bottom < me.top + me.bottom
                       : t.rtl      ? r.left + r.right > me.left + me.right
                                    : r.left + r.right < me.left + me.right;
        if (!beyond) continue;
        for (auto o = t.others.begin(); o != t.others.end(); ++o)
            if (o->left == r.left && o->top == r.top && o->right == r.right && o->bottom == r.bottom) { t.others.erase(o); break; }
    }
}

// Asks the app for the strip's size; true when it changed.
bool Measure(Strip& s, int dpi, bool vertical, int thick) {
    SIZE sz = g_cb.size ? g_cb.size(Eff(dpi), vertical, thick) : SIZE{ 0, 0 };
    bool changed = sz.cx != s.size.cx || sz.cy != s.size.cy || dpi != s.dpi || vertical != s.vertical;
    s.size = sz;
    s.dpi = dpi;
    s.vertical = vertical;
    s.thick = thick;
    return changed;
}

int FloatMargin(int dpi) { return Scale(12, dpi); }

// Lays out, paints (when something changed or `repaint`) and places one strip, or hides it.
void Update(Strip& s, bool repaint) {
    if (!s.wnd || !IsWindow(s.wnd)) return;
    if (!s.bar) {
        if (g_dragging && g_armed) {  // the mouse places it; only redraw
            if (repaint) Paint(s);
            return;
        }
        HMONITOR mon = FloatMonitor();
        const int dpi = MonitorDpi(mon);
        const bool changed = Measure(s, dpi, false, Scale(48, Eff(dpi)));
        if (s.size.cx <= 0) { Hide(s); return; }
        strip_place::Rect r = strip_place::FloatRect(WorkArea(mon), s.size.cx, s.size.cy, FloatMargin(dpi), g_set.fx, g_set.fy);
        POINT at{ r.left, r.top };
        if (changed || repaint || !s.painted) Paint(s, &at);
        Move(s, r.left, r.top);
        return;
    }
    strip_place::Taskbar t;
    RECT client{};
    if (!taskbar::ReadTaskbar(s.bar, t, true, g_cls) || !GetClientRect(s.bar, &client) || client.right <= 0 || client.bottom <= 0) {
        Hide(s);
        return;
    }
    UINT d = GetDpiForWindow(s.bar);
    const int dpi = d ? (int)d : 96, thick = t.vertical ? client.right : client.bottom;
    if (Measure(s, dpi, t.vertical, thick)) repaint = true;
    if (s.size.cx <= 0 || s.size.cy <= 0) { Hide(s); return; }
    const int length = t.vertical ? s.size.cy : s.size.cx, thickness = t.vertical ? s.size.cx : s.size.cy, gap = Scale(4, dpi);
    if (g_set.mode == kNextToTray) KeepOrder(s, t);
    strip_place::Rect r;
    const bool ok = g_set.mode == kDragged && g_set.along >= 0
                        ? strip_place::PlaceNear(t, strip_place::AlongCentre(t, g_set.along), length, thickness, gap, r)
                        : strip_place::Place(t, (strip_place::Spot)std::min(g_set.mode, (int)kCentre), length, thickness, gap, r);
    if (!ok) { Hide(s); return; }  // no room: never cover a task button or another widget
    POINT p{ t.rtl ? r.right : r.left, r.top };
    ScreenToClient(s.bar, &p);
    if (repaint || !s.painted) Paint(s, &p);  // a child window: in the taskbar's client coordinates
    Move(s, p.x, p.y);
}

// The taskbars that should show it ({ nullptr } = floating).
std::vector<HWND> WantedBars() {
    if (g_set.mode == kFloat) return { nullptr };
    std::vector<HWND> out;
    HWND main = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (g_set.monitor == L"all") {
        if (main) out.push_back(main);
        for (HWND b : taskbar::OtherTaskbars()) out.push_back(b);
        return out;
    }
    if (g_set.monitor != L"main") {
        std::vector<HWND> others = taskbar::OtherTaskbars();
        std::vector<std::wstring> ids;
        for (HWND b : others) ids.push_back(taskbar::TaskbarMonitorId(b));
        int i = taskbar::FindMonitor(ids, g_set.monitor);
        if (i >= 0) return { others[i] };
    }
    if (main) out.push_back(main);  // also while the chosen monitor is unplugged
    return out;
}

void DestroyStrip(Strip& s) {
    if (s.wnd == g_cardFor) HideCard();
    if (s.wnd && IsWindow(s.wnd)) DestroyWindow(s.wnd);
    s.wnd = nullptr;
}

// Keeps one strip per wanted taskbar: creates them (again after an Explorer restart, which takes the old ones with
// it) and removes the others. Windows 11 task buttons are measured (UI Automation) only for spots that need them.
void Sync() {
    std::vector<HWND> bars = WantedBars();
    for (auto it = g_strips.begin(); it != g_strips.end();) {
        bool keep = std::find(bars.begin(), bars.end(), it->bar) != bars.end() && it->wnd && IsWindow(it->wnd) &&
                    (!it->bar || (IsWindow(it->bar) && GetParent(it->wnd) == it->bar));
        if (keep) { ++it; continue; }
        DestroyStrip(*it);
        it = g_strips.erase(it);
    }
    std::vector<HWND> measured;
    const bool needApps = g_set.mode != kNextToTray && g_set.mode != kFloat;
    for (HWND b : bars) {
        if (b && needApps && taskbar::IsXamlTaskbar(b)) measured.push_back(b);
        if (std::any_of(g_strips.begin(), g_strips.end(), [b](const Strip& s) { return s.bar == b; })) continue;
        Strip s;
        s.bar = b;
        s.wnd = b ? CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE, g_cls, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1, b, nullptr, g_inst, nullptr)
                  : CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, g_cls, L"", WS_POPUP, 0, 0, 1, 1, nullptr,
                                    nullptr, g_inst, nullptr);
        if (!s.wnd) continue;
        taskbar::MarkStrip(s.wnd);  // the other Krispy strips leave it room and never fight it over z-order
        g_strips.push_back(s);
    }
    taskbar::MeasureTaskbars(measured);
}

void UpdateAll(bool repaint) {
    if (!g_on) return;
    Sync();
    for (auto& s : g_strips) Update(s, repaint);
}

void DestroyAll() {
    HideCard();
    std::vector<Strip> strips;
    strips.swap(g_strips);
    for (auto& s : strips) DestroyStrip(s);
    DestroyStrip(g_ghost);
    g_ghost = Strip{};
    taskbar::MeasureTaskbars({});
    g_armed = g_dragging = false;
}

// ---- the hover card ----
// A layered tool window above (or beside) the strip, with a soft shadow; the app paints its content.

RECT g_cardBox{};  // the content box inside the card image

void PaintCard() {
    if (!g_card || !g_cardFor) return;
    Strip* s = Find(g_cardFor);
    if (!s || !g_cb.cardSize || !g_cb.cardPaint) return;
    RECT sr{};
    GetWindowRect(s->wnd, &sr);
    HMONITOR mon = MonitorFromRect(&sr, MONITOR_DEFAULTTONEAREST);
    const int dpi = MonitorDpi(mon);
    SIZE content = g_cb.cardSize(dpi);
    const int pad = Scale(14, dpi), shadow = Scale(12, dpi), rad = Scale(8, dpi);
    const int cw = content.cx + 2 * pad, ch = content.cy + 2 * pad, W = cw + 2 * shadow, H = ch + 2 * shadow;
    const bool light = LightTaskbar();
    tray_draw::Image img(W, H);
    // The shadow: falls off with the distance to the card (one pass, no sampling).
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            float d = tray_draw::Image::RoundDist(x + 0.5f, y + 0.5f - Scale(2, dpi), (float)shadow, (float)shadow, (float)(W - shadow), (float)(H - shadow),
                                                  (float)rad);
            if (d > 0 && d < shadow) {
                float f = 1 - d / shadow;
                img.Put(x, y, { 0, 0, 0 }, (light ? 0.16f : 0.32f) * f * f);
            }
        }
    const float x0 = (float)shadow, y0 = (float)shadow, x1 = (float)(W - shadow), y1 = (float)(H - shadow);
    img.FillRound(x0, y0, x1, y1, (float)rad, light ? tray_draw::Rgb{ 249, 249, 249 } : tray_draw::Rgb{ 44, 44, 44 });
    img.StrokeRound(x0, y0, x1, y1, (float)rad, 1, light ? tray_draw::Rgb{ 0, 0, 0 } : tray_draw::Rgb{ 255, 255, 255 }, light ? 0.10f : 0.09f);
    g_cardBox = { shadow + pad, shadow + pad, shadow + pad + content.cx, shadow + pad + content.cy };
    g_cb.cardPaint(img, dpi, g_cardBox);

    // Above the strip, else below it; beside it on a left / right taskbar; inside the monitor's work area.
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    const RECT work = mi.rcWork;
    const int gap = Scale(6, dpi) - shadow;
    int x = (sr.left + sr.right) / 2 - W / 2, y = sr.top - H - gap;
    if (s->bar && s->vertical) {
        y = (sr.top + sr.bottom) / 2 - H / 2;
        x = sr.left >= (work.left + work.right) / 2 ? sr.left - W - gap : sr.right + gap;
    } else if (y < work.top - shadow) {
        y = sr.bottom + gap;
    }
    x = std::max((int)work.left - shadow, std::min(x, (int)work.right - W + shadow));
    y = std::max((int)work.top - shadow, std::min(y, (int)mi.rcMonitor.bottom - H + shadow));

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB };
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp) {
        img.Premultiplied(static_cast<DWORD*>(bits));
        HGDIOBJ ob = SelectObject(mem, bmp);
        SIZE sz{ W, H };
        POINT src{ 0, 0 }, dst{ x, y };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_card, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mem, ob);
        DeleteObject(bmp);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    SetWindowPos(g_card, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void ShowCard(HWND strip) {
    if (!g_set.card || !g_cb.cardPaint || g_dragging) return;
    if (!g_card)
        g_card = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kCardClass, L"", WS_POPUP, 0, 0, 1,
                                 1, nullptr, nullptr, g_inst, nullptr);
    if (!g_card) return;
    g_cardFor = strip;
    PaintCard();
}

void HideCard() {
    KillTimer(g_host, kCardTimer);
    g_cardFor = nullptr;
    if (g_card) {
        DestroyWindow(g_card);  // nothing kept while it is not shown
        g_card = nullptr;
    }
}

// ---- dragging ----

HWND TaskbarAt(POINT pt) {
    std::vector<HWND> bars = taskbar::OtherTaskbars();
    bars.insert(bars.begin(), FindWindowW(L"Shell_TrayWnd", nullptr));
    for (HWND b : bars) {
        RECT r{};
        if (b && IsWindowVisible(b) && GetWindowRect(b, &r) && PtInRect(&r, pt)) return b;
    }
    return nullptr;
}

// The floating copy under the mouse while a taskbar strip is dragged, at the DPI of the monitor it is over.
void MoveGhost(POINT c) {
    if (!g_ghost.wnd) return;
    const int dpi = MonitorDpi(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST));
    if (Measure(g_ghost, dpi, false, Scale(48, Eff(dpi))) || !g_ghost.painted) Paint(g_ghost);
    int x = c.x - (int)std::lround(g_grabFrac * g_ghost.size.cx), y = c.y - g_ghost.size.cy / 2;
    SetWindowPos(g_ghost.wnd, HWND_TOPMOST, x, y, g_ghost.size.cx, g_ghost.size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void BeginDrag(Strip& s) {
    g_dragging = true;
    HideCard();
    const int len = s.vertical ? s.size.cy : s.size.cx;
    g_grabFrac = len > 0 ? std::clamp((double)(s.vertical ? g_grab.y : g_grab.x) / len, 0.0, 1.0) : 0.5;
    if (!s.bar) return;
    DestroyStrip(g_ghost);
    g_ghost = Strip{};
    g_ghost.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, g_cls, L"", WS_POPUP, 0, 0, 1, 1,
                                  nullptr, nullptr, g_inst, nullptr);
    if (s.wnd) ShowWindow(s.wnd, SW_HIDE);  // it is the ghost now
    POINT c;
    GetCursorPos(&c);
    MoveGhost(c);
}

void DragTo(Strip& s, POINT c) {
    if (s.bar) { MoveGhost(c); return; }
    strip_place::Rect work = WorkArea(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST));
    int x = std::clamp((int)(c.x - g_grab.x), work.left, std::max(work.left, work.right - (int)s.size.cx));
    int y = std::clamp((int)(c.y - g_grab.y), work.top, std::max(work.top, work.bottom - (int)s.size.cy));
    SetWindowPos(s.wnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    s.shown = RECT{ x, y, x + s.size.cx, y + s.size.cy };
}

// Dropped on taskbar `bar` at `c`: the spot it snaps to there is saved (kDragged); on another monitor's taskbar the
// widget moves to that monitor.
void DropOnTaskbar(const Strip& s, HWND bar, POINT c) {
    strip_place::Taskbar t;
    RECT client{};
    if (!taskbar::ReadTaskbar(bar, t, true, g_cls) || !GetClientRect(bar, &client)) return;
    UINT d = GetDpiForWindow(bar);
    const int dpi = d ? (int)d : 96;
    SIZE sz = g_cb.size ? g_cb.size(Eff(dpi), t.vertical, t.vertical ? client.right : client.bottom) : SIZE{ 0, 0 };
    const int len = s.vertical ? s.size.cy : s.size.cx, along = t.vertical ? c.y : c.x;
    int centre = t.vertical == s.vertical ? along + (int)std::lround((0.5 - g_grabFrac) * len) : along;
    int snapped = 0;
    if (strip_place::DropCentre(t, {}, 0, centre, t.vertical ? sz.cy : sz.cx, t.vertical ? sz.cx : sz.cy, Scale(4, dpi), snapped)) centre = snapped;
    g_set.along = strip_place::AlongFraction(t, centre);
    g_set.mode = kDragged;
    WriteInt(L"Along", g_set.along);
    WriteInt(L"Spot", g_set.mode);
    if (bar != s.bar && g_set.monitor != L"all") {
        g_set.monitor = bar == FindWindowW(L"Shell_TrayWnd", nullptr) ? L"main" : taskbar::TaskbarMonitorId(bar);
        WriteText(L"Monitor", g_set.monitor);
    }
}

void SaveFloat(const RECT& r, int dpi) {
    HMONITOR mon = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    strip_place::FloatFractions(WorkArea(mon), r.right - r.left, r.bottom - r.top, FloatMargin(dpi), r.left, r.top, g_set.fx, g_set.fy);
    g_set.floatMonitor = taskbar::MonitorIdOf(mon);
    WriteInt(L"FloatX", g_set.fx);
    WriteInt(L"FloatY", g_set.fy);
    WriteText(L"FloatMonitor", g_set.floatMonitor);
}

// Ends a drag: over a taskbar the widget goes into it; let go over the desktop it floats there. `commit`: the button
// was let go (else the capture was taken away: it stays where it was).
void EndDrag(Strip& s, bool commit) {
    const bool moved = g_dragging;
    g_armed = g_dragging = false;
    if (!moved) return;
    POINT c{};
    HWND bar = commit && GetCursorPos(&c) ? TaskbarAt(c) : nullptr;
    if (bar) {
        DropOnTaskbar(s, bar, c);  // a floating strip dropped on a taskbar goes into it too
    } else if (!s.bar) {
        RECT r{};
        GetWindowRect(s.wnd, &r);
        SaveFloat(r, s.dpi);
    } else if (commit && g_ghost.wnd) {
        RECT r{};
        GetWindowRect(g_ghost.wnd, &r);
        SaveFloat(r, g_ghost.dpi);
        g_set.mode = kFloat;
        WriteInt(L"Spot", g_set.mode);
    }
    DestroyStrip(g_ghost);
    g_ghost = Strip{};
    PostMessageW(g_host, WM_REPLACE, 0, 0);  // re-create the strips from the host, not inside their own messages
}

// ---- windows ----

LRESULT CALLBACK StripProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCDESTROY) taskbar::UnmarkStrip(h);
    Strip* s = Find(h);
    if (!s || s == &g_ghost) return DefWindowProcW(h, msg, wp, lp);
    if (msg == StripMovedMsg()) {  // a neighbour moved: look again (outside this message)
        if (!g_dragging) SetTimer(g_host, kNeighbourTimer, 15, nullptr);
        return 0;
    }
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, g_dragging ? IDC_SIZEALL : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_MOUSEMOVE: {
            POINT p{ (short)LOWORD(lp), (short)HIWORD(lp) };
            if (g_armed) {
                POINT c;
                GetCursorPos(&c);
                if (!g_dragging && !g_set.locked && (abs(c.x - g_downAt.x) > GetSystemMetrics(SM_CXDRAG) || abs(c.y - g_downAt.y) > GetSystemMetrics(SM_CYDRAG)))
                    BeginDrag(*s);
                if (g_dragging) DragTo(*s, c);
                return 0;
            }
            if (!s->tracking) {
                TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, h, 0 };
                s->tracking = TrackMouseEvent(&t) != FALSE;
            }
            const bool entered = s->hot.x < 0;
            s->hot = p;
            Paint(*s);  // the app may show what is under the mouse
            if (entered && !g_cardFor) SetTimer(g_host, kCardTimer, 450, nullptr);
            return 0;
        }
        case WM_MOUSELEAVE:
            s->tracking = false;
            s->hot = { -1, -1 };
            Paint(*s);
            HideCard();
            return 0;
        case WM_LBUTTONDOWN: {
            RECT r{};
            GetWindowRect(h, &r);
            GetCursorPos(&g_downAt);
            g_grab = POINT{ g_downAt.x - r.left, g_downAt.y - r.top };
            g_armed = true;
            SetCapture(h);
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT p{ (short)LOWORD(lp), (short)HIWORD(lp) };
            const bool wasDrag = g_dragging;
            if (g_armed) EndDrag(*s, true);
            ReleaseCapture();
            if (!wasDrag && g_cb.click) {
                HideCard();
                RECT r{};
                GetWindowRect(h, &r);
                g_cb.click(p, r);
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (g_armed && g_dragging) EndDrag(*s, false);
            g_armed = false;
            return 0;
        case WM_RBUTTONUP:
            HideCard();
            if (g_cb.menu) g_cb.menu();
            return 0;
        case WM_MOUSEWHEEL:
            if (g_cb.wheel) {
                static int rest = 0;
                rest += GET_WHEEL_DELTA_WPARAM(wp);
                const int notches = rest / WHEEL_DELTA;
                rest -= notches * WHEEL_DELTA;
                if (notches) g_cb.wheel(notches);
            }
            return 0;
        case WM_DPICHANGED:  // the floating strip reached a monitor with another scale
            if (!s->bar && !g_dragging) Update(*s, true);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK HostProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TIMER && wp == kNeighbourTimer) {
        KillTimer(h, kNeighbourTimer);
        if (!g_dragging) UpdateAll(false);
        return 0;
    }
    if (msg == WM_TIMER && wp == kFollowTimer) {
        if (!g_dragging) UpdateAll(false);
        return 0;
    }
    if (msg == WM_TIMER && wp == kCardTimer) {
        KillTimer(h, kCardTimer);
        for (auto& s : g_strips)
            if (s.hot.x >= 0) { ShowCard(s.wnd); break; }
        return 0;
    }
    if (msg == WM_REPLACE) {
        UpdateAll(true);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK CardProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, msg, wp, lp);
}

// ---- menu ----

enum MenuCmd : UINT {
    kCmdMode = 0,                     // + Mode
    kCmdMain = 8, kCmdAll, kCmdGone,  // which taskbars
    kCmdMonitor = 16,                 // + index into g_menuMonitors (up to 32)
    kCmdLock = 50, kCmdReset, kCmdPlate, kCmdCard,
    kCmdSize = 56,                    // + size
    kMenuIds = 64,
};
UINT g_menuFirst = 0;
std::vector<taskbar::MonitorOption> g_menuMonitors;

}  // namespace

void Init(HINSTANCE inst, const wchar_t* cls, const wchar_t* prefix, const Callbacks& cb) {
    g_inst = inst;
    g_cls = cls;
    g_prefix = prefix;
    g_cb = cb;
    Load();
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = StripProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpszClassName = cls;
    RegisterClassExW(&wc);
    WNDCLASSEXW hc{ sizeof(hc) };
    hc.lpfnWndProc = HostProc;
    hc.hInstance = inst;
    hc.lpszClassName = kHostClass;
    RegisterClassExW(&hc);
    WNDCLASSEXW cc{ sizeof(cc) };
    cc.lpfnWndProc = CardProc;
    cc.hInstance = inst;
    cc.lpszClassName = kCardClass;
    RegisterClassExW(&cc);
    g_host = CreateWindowExW(0, kHostClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
}

void Show(bool on) {
    if (on == g_on) {
        if (on) UpdateAll(true);
        return;
    }
    g_on = on;
    if (on) {
        UpdateAll(true);
        SetTimer(g_host, kFollowTimer, 1000, nullptr);
    } else {
        KillTimer(g_host, kFollowTimer);
        DestroyAll();
    }
}

bool On() { return g_on; }

void Refresh() {
    if (!g_on || g_dragging) return;
    UpdateAll(true);
    if (g_cardFor) PaintCard();
}

void ReloadSettings() {
    Load();
    if (g_on) {
        DestroyAll();
        UpdateAll(true);
    }
}

void AddMenu(HMENU menu, UINT firstId) {
    g_menuFirst = firstId;
    const UINT on = g_on ? 0 : MF_GRAYED;
    HMENU pos = CreatePopupMenu();
    const wchar_t* modes[kModes] = { L"Next to the tray icons", L"At the left end of the taskbar", L"After the taskbar apps",
                                     L"In the middle of the free space", L"Float on the desktop", L"Where you dragged it" };
    for (int i = 0; i < kModes; i++) {
        if (i == kFloat) AppendMenuW(pos, MF_SEPARATOR, 0, nullptr);
        if (i == kDragged && g_set.along < 0) continue;  // offered once it has been dragged onto a taskbar
        AppendMenuW(pos, MF_STRING | on, firstId + kCmdMode + i, T(modes[i]));
    }
    CheckMenuRadioItem(pos, firstId + kCmdMode, firstId + kCmdMode + kModes - 1, firstId + kCmdMode + g_set.mode, MF_BYCOMMAND);

    // Which taskbars, with more than one monitor (or a chosen one that is unplugged).
    g_menuMonitors = taskbar::OtherMonitors();
    if (g_menuMonitors.size() > 32) g_menuMonitors.resize(32);
    const bool specific = g_set.monitor != L"main" && g_set.monitor != L"all";
    if (!g_menuMonitors.empty() || specific) {
        const UINT f = MF_STRING | (g_on && g_set.mode != kFloat ? 0 : MF_GRAYED);
        AppendMenuW(pos, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(pos, f, firstId + kCmdMain, T(L"Main taskbar"));
        UINT checked = g_set.monitor == L"all" ? kCmdAll : kCmdMain;
        std::vector<std::wstring> ids;
        for (const auto& m : g_menuMonitors) ids.push_back(m.id);
        int chosen = specific ? taskbar::FindMonitor(ids, g_set.monitor) : -1;
        for (UINT i = 0; i < g_menuMonitors.size(); i++) {
            AppendMenuW(pos, f, firstId + kCmdMonitor + i, TF(L"{monitor} only", { { L"monitor", g_menuMonitors[i].label } }).c_str());
            if ((int)i == chosen) checked = kCmdMonitor + i;
        }
        if (specific && chosen < 0) {
            AppendMenuW(pos, MF_STRING | MF_GRAYED, firstId + kCmdGone, T(L"Chosen monitor (not connected, shown on main)"));
            checked = kCmdGone;
        }
        AppendMenuW(pos, f, firstId + kCmdAll, T(L"Every taskbar"));
        CheckMenuRadioItem(pos, firstId + kCmdMain, firstId + kCmdMonitor + 31, firstId + checked, MF_BYCOMMAND);
    }
    AppendMenuW(pos, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(pos, MF_STRING | on | (g_set.locked ? MF_CHECKED : 0), firstId + kCmdLock, T(L"Lock position"));
    const UINT moved = g_on && (g_set.mode == kFloat || g_set.mode == kDragged) ? 0 : MF_GRAYED;
    AppendMenuW(pos, MF_STRING | moved, firstId + kCmdReset, T(L"Reset position"));
    AppendMenuW(menu, MF_POPUP | on, (UINT_PTR)pos, T(L"Position (or drag it)"));

    HMENU size = CreatePopupMenu();
    const wchar_t* sizes[3] = { L"Small", L"Normal", L"Large" };
    for (int i = 0; i < 3; i++) AppendMenuW(size, MF_STRING | on, firstId + kCmdSize + i, T(sizes[i]));
    CheckMenuRadioItem(size, firstId + kCmdSize, firstId + kCmdSize + 2, firstId + kCmdSize + g_set.size, MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP | on, (UINT_PTR)size, T(L"Size"));
    AppendMenuW(menu, MF_STRING | on | (g_set.plate ? MF_CHECKED : 0), firstId + kCmdPlate, T(L"Background behind it (for see-through taskbars)"));
    if (g_cb.cardPaint) AppendMenuW(menu, MF_STRING | on | (g_set.card ? MF_CHECKED : 0), firstId + kCmdCard, T(L"Show details on hover"));
}

bool Command(UINT cmd) {
    if (!g_menuFirst || cmd < g_menuFirst || cmd >= g_menuFirst + kMenuIds) return false;
    const UINT c = cmd - g_menuFirst;
    if (c < kCmdMode + kModes) {
        if (c == kDragged && g_set.along < 0) return true;
        g_set.mode = (int)c;
        WriteInt(L"Spot", g_set.mode);
    } else if (c == kCmdMain || c == kCmdAll) {
        g_set.monitor = c == kCmdMain ? L"main" : L"all";
        WriteText(L"Monitor", g_set.monitor);
    } else if (c >= kCmdMonitor && c < kCmdMonitor + g_menuMonitors.size()) {
        g_set.monitor = g_menuMonitors[c - kCmdMonitor].id;
        WriteText(L"Monitor", g_set.monitor);
    } else if (c == kCmdLock) {
        g_set.locked = !g_set.locked;
        WriteInt(L"Locked", g_set.locked);
    } else if (c == kCmdReset) {  // floating: back to the bottom right of the main monitor; dragged: next to the tray
        if (g_set.mode == kDragged) {
            g_set.mode = kNextToTray;
            WriteInt(L"Spot", g_set.mode);
        } else {
            g_set.fx = g_set.fy = 10000;
            g_set.floatMonitor.clear();
            WriteInt(L"FloatX", g_set.fx);
            WriteInt(L"FloatY", g_set.fy);
            WriteText(L"FloatMonitor", g_set.floatMonitor);
        }
    } else if (c == kCmdPlate) {
        g_set.plate = !g_set.plate;
        WriteInt(L"Plate", g_set.plate);
    } else if (c == kCmdCard) {
        g_set.card = !g_set.card;
        WriteInt(L"Card", g_set.card);
    } else if (c >= kCmdSize && c < kCmdSize + 3) {
        g_set.size = (int)(c - kCmdSize);
        WriteInt(L"Size", g_set.size);
    }
    if (g_on) PostMessageW(g_host, WM_REPLACE, 0, 0);
    return true;
}

bool LightTaskbar() {
    DWORD v = 0, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v != 0;
}

}  // namespace taskbar_widget

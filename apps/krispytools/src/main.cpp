// Krispy Tools (KrispyTools.exe): the hub of the suite. One small window lists BatteryHub, Now Playing, Volume Mixer,
// Pomodoro and To-do with their installed and latest versions and buttons to install, update, start, reach the settings of,
// start with Windows and remove each one. It is not resident: it exits when its window closes.
//
// Command line (the setup uses --install on its first run):
//   --install <ids>     install (or update) apps: batteryhub,nowplaying,volumemixer,pomodoro,todo or "all"
//   --update-all        update every installed app that has a newer release
//   --uninstall <ids>   remove apps
// Hidden, for tests: --manifest <file> (read the manifest and assets from that folder), --silent (no window; exit
// code 0 = done, 1 = failed, 2 = another hub runs), --no-start (do not start freshly installed apps).
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

#include "app_version.h"
#include "i18n.h"
#include "install.h"
#include "krispy_sync.h"
#include "manifest.h"
#include "update_download.h"
#include "../../volumemixer/src/mixer_settings.h"

// libstdc++'s default terminate handler prints the demangled exception type: ~55 KB of demangler the hub does not
// need. Ending the same way without it keeps KrispyTools.exe small.
namespace __gnu_cxx {
void __verbose_terminate_handler() { std::abort(); }
}  // namespace __gnu_cxx

namespace {

using namespace hub;
constexpr krispy::AppId kSelf = krispy::AppId::Hub;
constexpr int kRows = 5;
enum : UINT { WM_APP_STATUS = WM_APP + 1, WM_APP_DONE };
enum { kPrimary, kMore, kButtons };
constexpr int kUpdateAllId = 200, kRetryId = 201;
constexpr UINT_PTR kRefreshTimer = 1, kAnimTimer = 3;

// --- work done on a worker thread --------------------------------------------------------------------------------
enum class OpKind { Fetch, Install, Uninstall, UpdateAll };
struct Op {
    OpKind kind;
    int app;
};

struct Row {
    int app = 0;
    AppState state;
    HWND buttons[kButtons]{};
    RECT rect{};
};

HINSTANCE g_inst;
HWND g_wnd, g_updateAll, g_retry;
Row g_rows[kRows];
UINT g_dpi = 96;
bool g_dark = false, g_silent = false, g_closeWhenDone = false, g_anyUpdate = false;
COLORREF g_bg, g_bgBottom, g_card, g_cardBorder, g_text, g_dim, g_tertiary, g_button, g_accent, g_accentText, g_danger, g_good;
bool g_baseDirty = true;
HBRUSH g_bgBrush;
HFONT g_font, g_bold, g_title, g_small, g_name;
HICON g_appIcons[kRows], g_hubIcon;

SRWLOCK g_lock = SRWLOCK_INIT;  // guards the fields below shared with the worker
Manifest g_manifest;
bool g_haveManifest = false;
std::wstring g_status, g_error;
Job* g_job = nullptr;
HANDLE g_worker = nullptr;
std::vector<Op> g_ops;
bool g_failed = false;
bool g_exitAfter = false;  // the hub's own setup started

int Px(int dip) { return MulDiv(dip, g_dpi, 96); }

void SetStatus(const std::wstring& text) {
    AcquireSRWLockExclusive(&g_lock);
    g_status = text;
    ReleaseSRWLockExclusive(&g_lock);
    if (g_wnd) PostMessageW(g_wnd, WM_APP_STATUS, 0, 0);
}

bool Busy() { return g_worker != nullptr; }

// --- motion -------------------------------------------------------------------------------------------------------
// Small animations in the manner of web UI kits (hover lift, press squash, loading to success, a burst, a shake), drawn
// with GDI. One timer runs only while something moves and stops once all has settled: an idle hub uses no CPU.
constexpr int kSlots = kRows * kButtons + 2;  // every button: each tile's main button and "...", then Update all, Try again
constexpr ULONGLONG kSuccessMs = 1500, kBurstMs = 750, kFailMs = 500;
struct Motion {
    float lift[kRows]{};  // tile hover, 0..1
    float hover[kSlots]{}, press[kSlots]{};
    float progress = 0;  // the progress shown, 0..1, eased toward the job's
    int hoverRow = -1, hotSlot = -1, pressSlot = -1;
    int activeRow = -1;  // the tile whose install or removal runs
    bool activeInstall = false;
    int successRow = -1, failRow = -1;
    ULONGLONG successAt = 0, failAt = 0, last = 0;
    bool running = false;
} g_mo;

int Slot(int id) {
    if (id == kUpdateAllId) return kRows * kButtons;
    if (id == kRetryId) return kRows * kButtons + 1;
    return (id - 100) / 10 * kButtons + (id - 100) % 10;
}

float EaseOut(float t) {
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return 1 - (1 - t) * (1 - t) * (1 - t);
}

void Kick() {
    if (g_mo.running || !g_wnd) return;
    g_mo.running = true;
    g_mo.last = GetTickCount64();
    SetTimer(g_wnd, kAnimTimer, 15, nullptr);
}

// --- settings pages: state ----------------------------------------------------------------------------------------
// Now Playing and Volume Mixer have their settings inside the hub: a page that slides over the store, painted rows in
// Apple's grouped-list manner (no child windows, so nothing flickers). BatteryHub keeps its own dashboard.
int g_page = -1;       // the row whose page shows (or slides in); -1: the store
int g_shownPage = -1;  // the page drawn, also while it slides out; -1 once the store is back
float g_pageT = 0;     // 0 the store .. 1 the page, eased
bool g_capture = false;  // waiting for Volume Mixer's new shortcut keys
constexpr int kMaxItems = 32;
enum class Kind { Back, Header, Choice, Switch, Value, Note };
struct Item {
    Kind kind;
    std::wstring label, value;
    int act = 0;
    bool on = false, enabled = true, first = false, last = false;
    RECT rect{};
};
std::vector<Item> g_items;
float g_itemHover[kMaxItems], g_itemPress[kMaxItems], g_itemOn[kMaxItems];
int g_hotItem = -1, g_pressItem = -1;
void BuildPage();
bool HasPage(int app) { return app == 2 || app == 3; }

// Runs the queued operations in order. Errors do not stop the others; the last one is shown.
bool RunOps(const std::vector<Op>& ops, Job& job) {
    AcquireSRWLockShared(&g_lock);
    Manifest m = g_manifest;
    bool have = g_haveManifest;
    ReleaseSRWLockShared(&g_lock);
    bool ok = true;
    std::wstring error;
    bool updateHub = false;
    for (const Op& op : ops) {
        if (job.cancelled) break;
        if (op.kind == OpKind::Fetch || (op.kind != OpKind::Uninstall && !have)) {
            std::wstring e;
            have = FetchManifest(m, e, job);
            AcquireSRWLockExclusive(&g_lock);
            if (have) { g_manifest = m; g_haveManifest = true; }
            ReleaseSRWLockExclusive(&g_lock);
            if (!have) { ok = false; error = e; break; }
            if (op.kind == OpKind::Fetch) continue;
        }
        std::wstring e;
        if (op.kind == OpKind::Install) {
            if (!InstallApp(op.app, m, job, e)) { ok = false; error = e; }
        } else if (op.kind == OpKind::Uninstall) {
            if (!UninstallApp(op.app, job, e)) { ok = false; error = e; }
        } else if (op.kind == OpKind::UpdateAll) {
            for (int app = kFirstApp; app <= kLastApp; ++app) {
                AppState s = Query(app);
                if (s.target.installed && UpdateAvailable(s.version, m.apps[app]) && !InstallApp(app, m, job, e)) {
                    ok = false;
                    error = e;
                }
            }
            // Only official builds replace themselves (a development build keeps local changes, like BatteryHub).
            updateHub = appversion::official && Env().localManifest.empty() && UpdateAvailable(appversion::text, m.apps[0]);
        }
    }
    // The hub last: its setup replaces this exe, so the hub exits once the setup runs.
    if (updateHub && !job.cancelled) {
        std::wstring e;
        if (UpdateHub(m, job, e)) g_exitAfter = true;
        else { ok = false; error = e; }
    }
    AcquireSRWLockExclusive(&g_lock);
    g_error = error;
    g_failed = !ok;
    g_status.clear();
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

DWORD WINAPI Worker(void* param) {
    auto* job = static_cast<Job*>(param);
    AcquireSRWLockShared(&g_lock);
    std::vector<Op> ops = g_ops;
    ReleaseSRWLockShared(&g_lock);
    RunOps(ops, *job);
    PostMessageW(g_wnd, WM_APP_DONE, 0, 0);
    return 0;
}

void Refresh();

void Start(std::vector<Op> ops) {
    if (Busy() || ops.empty()) return;
    g_ops = std::move(ops);
    g_job = new Job;
    g_job->status = [](const std::wstring& s) { SetStatus(s); };
    g_error.clear();
    g_worker = CreateThread(nullptr, 0, Worker, g_job, 0, nullptr);
    if (!g_worker) {
        delete g_job;
        g_job = nullptr;
        return;
    }
    g_mo.progress = 0;
    Kick();  // the progress bar and the busy button move while it works
    Refresh();
}

// --- look ---------------------------------------------------------------------------------------------------------
// Everything is drawn with GDI into 32-bit bitmaps; rounded shapes get anti-aliased edges from Canvas::Round, so the
// hub needs no GDI+, Direct2D or images beyond its icon.
DWORD RegDword(const wchar_t* key, const wchar_t* value, DWORD fallback) {
    DWORD v = fallback, size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, key, value, RRF_RT_REG_DWORD, nullptr, &v, &size);
    return v;
}

COLORREF Mix(COLORREF a, COLORREF b, int percentB) {
    auto c = [&](int sa, int sb) { return (sa * (100 - percentB) + sb * percentB) / 100; };
    return RGB(c(GetRValue(a), GetRValue(b)), c(GetGValue(a), GetGValue(b)), c(GetBValue(a), GetBValue(b)));
}

// Mix with a fraction 0..1, smooth enough for animation.
COLORREF MixF(COLORREF a, COLORREF b, float t) {
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    auto c = [&](int sa, int sb) { return (int)(sa + (sb - sa) * t + 0.5f); };
    return RGB(c(GetRValue(a), GetRValue(b)), c(GetGValue(a), GetGValue(b)), c(GetBValue(a), GetBValue(b)));
}

// The look follows Apple's App Store: soft greys, white (or graphite) cards with almost no shadow and no outlines,
// large type with a quiet hierarchy, grey pills with bold blue labels, a progress ring while downloading.
void LoadTheme() {
    g_dark = RegDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1) == 0;
    g_bg = g_dark ? RGB(28, 28, 30) : RGB(245, 245, 247);
    g_bgBottom = g_dark ? RGB(17, 17, 19) : RGB(234, 234, 239);
    g_card = g_dark ? RGB(44, 44, 46) : RGB(255, 255, 255);
    g_cardBorder = g_dark ? RGB(56, 56, 58) : RGB(255, 255, 255);  // a hairline on dark; none on light
    g_text = g_dark ? RGB(245, 245, 247) : RGB(29, 29, 31);
    g_dim = g_dark ? RGB(152, 152, 157) : RGB(110, 110, 115);
    g_tertiary = g_dark ? RGB(99, 99, 102) : RGB(174, 174, 178);
    g_button = g_dark ? RGB(58, 58, 60) : RGB(239, 239, 241);  // the App Store's grey pill
    g_accent = g_dark ? RGB(10, 132, 255) : RGB(0, 113, 227);
    g_accentText = RGB(255, 255, 255);
    g_danger = g_dark ? RGB(255, 69, 58) : RGB(215, 0, 21);
    g_good = g_dark ? RGB(48, 209, 88) : RGB(36, 138, 61);
    if (g_bgBrush) DeleteObject(g_bgBrush);
    g_bgBrush = CreateSolidBrush(g_bg);
    g_baseDirty = true;
    if (g_wnd) {
        BOOL dark = g_dark;
        DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
        COLORREF caption = g_bg;  // Windows 11: the title bar in the window's colour (ignored on Windows 10)
        DwmSetWindowAttribute(g_wnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    }
}

// Windows 11's Segoe UI Variable (Display for large type, Text for small), else Segoe UI.
HFONT MakeFont(bool display, int dip, int weight) {
    const wchar_t* faces[] = { display ? L"Segoe UI Variable Display" : L"Segoe UI Variable Text", L"Segoe UI" };
    for (const wchar_t* face : faces) {
        HFONT f = CreateFontW(-Px(dip), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ old = SelectObject(dc, f);
        wchar_t got[LF_FACESIZE] = {};
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, old);
        DeleteDC(dc);
        if (!lstrcmpiW(got, face)) return f;
        DeleteObject(f);
    }
    return CreateFontW(-Px(dip), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

void LoadFonts() {
    for (HFONT f : { g_font, g_bold, g_title, g_small, g_name })
        if (f) DeleteObject(f);
    g_title = MakeFont(true, 30, FW_SEMIBOLD);
    g_name = MakeFont(true, 18, FW_SEMIBOLD);
    g_font = MakeFont(false, 14, FW_NORMAL);
    g_small = MakeFont(false, 12, FW_NORMAL);
    g_bold = MakeFont(false, 13, FW_BOLD);
}

const wchar_t* Description(int app) {
    switch (app) {
        case 1: return T(L"Battery levels of your wireless devices on the taskbar");
        case 2: return T(L"Cover art, title and media buttons for what is playing");
        case 3: return T(L"Volume of each app from the tray");
        case 4: return T(L"A focus timer in the tray: work, break, repeat");
        case 5: return T(L"A to-do list you tick off from the tray");
    }
    return L"";
}

// A 32-bit bitmap to draw into, then copy to the screen in one go (no flicker).
struct Canvas {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    DWORD* px = nullptr;
    int w, h;
    Canvas(HDC ref, int width, int height) : w(width > 0 ? width : 1), h(height > 0 ? height : 1) {
        BITMAPINFO bi{};
        bi.bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB };
        dc = CreateCompatibleDC(ref);
        bmp = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0);
        old = SelectObject(dc, bmp);
        SetBkMode(dc, TRANSPARENT);
    }
    ~Canvas() {
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
    }
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;
    void Blit(HDC to, int x, int y) {
        GdiFlush();
        BitBlt(to, x, y, w, h, dc, 0, 0, SRCCOPY);
    }
    // A rounded rectangle with anti-aliased edges, filled with `a` (or a diagonal gradient from `a` to `to`), at
    // `alpha` opacity.
    void Round(float l, float t, float r, float b, float radius, COLORREF a, COLORREF to = CLR_INVALID, float alpha = 1) {
        if (!px || r <= l || b <= t) return;
        GdiFlush();
        float half = ((r - l) < (b - t) ? (r - l) : (b - t)) / 2;
        if (radius > half) radius = half;
        int x0 = l < 0 ? 0 : (int)l, x1 = r > w ? w : (int)(r + 1), y0 = t < 0 ? 0 : (int)t, y1 = b > h ? h : (int)(b + 1);
        float span = (r - l) + (b - t);
        for (int y = y0; y < y1; ++y) {
            float py = y + 0.5f;
            float dy = t + radius - py > py - (b - radius) ? t + radius - py : py - (b - radius);
            if (dy < 0) dy = 0;
            for (int x = x0; x < x1; ++x) {
                float pxf = x + 0.5f;
                float dx = l + radius - pxf > pxf - (r - radius) ? l + radius - pxf : pxf - (r - radius);
                if (dx < 0) dx = 0;
                float d = (dx > 0 || dy > 0 ? sqrtf(dx * dx + dy * dy) : 0) - radius;
                float cover = 0.5f - d;
                if (cover <= 0) continue;
                if (cover > 1) cover = 1;
                COLORREF c = a;
                if (to != CLR_INVALID) c = Mix(a, to, (int)(((pxf - l) + (py - t)) * 100 / span));
                int k = (int)(cover * alpha * 256);
                DWORD& p = px[y * w + x];
                int pr = (p >> 16) & 0xFF, pg = (p >> 8) & 0xFF, pb = p & 0xFF;
                pr += ((GetRValue(c) - pr) * k) >> 8;
                pg += ((GetGValue(c) - pg) * k) >> 8;
                pb += ((GetBValue(c) - pb) * k) >> 8;
                p = (DWORD)(pr << 16 | pg << 8 | pb);
            }
        }
    }
    // A plain rectangle, square corners, whole pixels.
    void Fill(int l, int t, int r, int b, COLORREF col) {
        if (!px) return;
        GdiFlush();
        DWORD v = (DWORD)(GetRValue(col) << 16 | GetGValue(col) << 8 | GetBValue(col));
        for (int y = t < 0 ? 0 : t; y < b && y < h; ++y)
            for (int x = l < 0 ? 0 : l; x < r && x < w; ++x) px[y * w + x] = v;
    }
    // The same with a 1 px border.
    void Framed(float l, float t, float r, float b, float radius, COLORREF fill, COLORREF border) {
        Round(l, t, r, b, radius, border);
        Round(l + 1, t + 1, r - 1, b - 1, radius - 1, fill);
    }
    // A soft shadow: layers of faint rounded rectangles, growing outward.
    void Shadow(const RECT& r, float radius, int spread, int dy, float strength) {
        int layers = 8;
        for (int k = layers; k >= 1; --k) {
            float e = spread * k / (float)layers;
            Round(r.left - e, r.top - e + dy, r.right + e, r.bottom + e + dy, radius + e, RGB(0, 0, 0), CLR_INVALID,
                  strength / layers);
        }
    }
    // A ring or arc of `thick` width: round dots stamped along it. Angles in radians, 0 = top, clockwise.
    void Arc(float cx, float cy, float radius, float from, float sweep, float thick, COLORREF color) {
        float step = 0.6f / radius, rr = thick / 2;
        for (float a = 0; a <= sweep; a += step) {
            float x = cx + sinf(from + a) * radius, y = cy - cosf(from + a) * radius;
            Round(x - rr, y - rr, x + rr, y + rr, rr, color);
        }
    }
    void Text(const std::wstring& s, RECT rc, HFONT font, COLORREF color, UINT flags) {
        SelectObject(dc, font);
        SetTextColor(dc, color);
        DrawTextW(dc, s.c_str(), (int)s.size(), &rc, flags | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    int Width(const std::wstring& s, HFONT font) {
        SelectObject(dc, font);
        SIZE size{};
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &size);
        return size.cx;
    }
};

// The parts that only change with the size, DPI or theme (the background and the tiles' shadows), drawn once.
Canvas* g_base = nullptr;

// --- layout -------------------------------------------------------------------------------------------------------
// In DIPs: a large title, the apps as cards side by side (five in one row: wider rather than taller, so the window
// still fits a 1080p screen at 125%), a quiet footer for progress and messages.
constexpr int kWidth = 1040, kHeader = 124, kTileHeight = 338, kGap = 16, kMargin = 32, kFooter = 64;
constexpr int kContentHeight = kHeader + kTileHeight, kIcon = 88, kPrimaryWidth = 100, kMoreWidth = 30, kButtonHeight = 30;

RECT TileRect(int i, int width) {
    int w = (width - Px(kMargin) * 2 - Px(kGap) * (kRows - 1)) / kRows;
    int left = Px(kMargin) + i * (w + Px(kGap));
    return { left, Px(kHeader), left + w, Px(kHeader + kTileHeight) };
}

int TextWidth(HWND button) {
    wchar_t text[128];
    GetWindowTextW(button, text, ARRAYSIZE(text));
    HDC dc = GetDC(button);
    HGDIOBJ old = SelectObject(dc, g_bold);
    SIZE size{};
    GetTextExtentPoint32W(dc, text, lstrlenW(text), &size);
    SelectObject(dc, old);
    ReleaseDC(button, dc);
    return size.cx;
}

void Layout() {
    RECT client;
    GetClientRect(g_wnd, &client);
    int h = Px(kButtonHeight);
    for (int i = 0; i < kRows; ++i) {
        Row& r = g_rows[i];
        r.rect = TileRect(i, client.right);
        bool more = IsWindowVisible(r.buttons[kMore]);
        int pw = (std::max)(Px(kPrimaryWidth), TextWidth(r.buttons[kPrimary]) + Px(32)), mw = Px(kMoreWidth);
        int total = pw + (more ? Px(8) + mw : 0);
        int x = (r.rect.left + r.rect.right - total) / 2, y = r.rect.bottom - Px(26) - h;
        SetWindowPos(r.buttons[kPrimary], nullptr, x, y, pw, h, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(r.buttons[kMore], nullptr, x + pw + Px(8), y, mw, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    int w = TextWidth(g_updateAll) + Px(28);
    SetWindowPos(g_updateAll, nullptr, client.right - Px(kMargin) - w + Px(10), Px(44), w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    w = TextWidth(g_retry) + Px(28);
    SetWindowPos(g_retry, nullptr, client.right - Px(kMargin) - w + Px(10), Px(kContentHeight) + (Px(kFooter) - h) / 2, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

void SizeWindow(const RECT* suggested) {
    RECT r{ 0, 0, Px(kWidth), Px(kContentHeight + kFooter) };
    AdjustWindowRectExForDpi(&r, GetWindowLongW(g_wnd, GWL_STYLE), FALSE, 0, g_dpi);
    if (suggested)
        SetWindowPos(g_wnd, nullptr, suggested->left, suggested->top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    else
        SetWindowPos(g_wnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    g_baseDirty = true;
}

// The hub's icon (resource 1) for the header and the apps' own icons (2..6, the same files the apps use) for the tiles,
// scaled down smoothly.
void LoadIcons() {
    if (g_hubIcon) DestroyIcon(g_hubIcon);
    g_hubIcon = nullptr;
    LoadIconWithScaleDown(g_inst, MAKEINTRESOURCEW(1), Px(56), Px(56), &g_hubIcon);
    for (int i = 0; i < kRows; ++i) {
        if (g_appIcons[i]) DestroyIcon(g_appIcons[i]);
        g_appIcons[i] = nullptr;
        LoadIconWithScaleDown(g_inst, MAKEINTRESOURCEW(2 + i), Px(kIcon), Px(kIcon), &g_appIcons[i]);
    }
}

bool HasUpdate(const Row& r, const Manifest& m, bool have) {
    return r.state.target.installed && have && UpdateAvailable(r.state.version, m.apps[r.app]);
}

// Button labels in capitals, as the App Store writes GET and OPEN.
void SetLabel(HWND b, const wchar_t* text) {
    wchar_t up[64];
    lstrcpynW(up, text, ARRAYSIZE(up));
    CharUpperW(up);
    SetWindowTextW(b, up);
}

// Re-reads every app's state and sets each tile's button: Install, Update, Open, or Settings while it runs.
void Refresh() {
    AcquireSRWLockShared(&g_lock);
    Manifest m = g_manifest;
    bool have = g_haveManifest, failed = !g_error.empty();
    ReleaseSRWLockShared(&g_lock);
    bool anyUpdate = false, busy = Busy();
    for (Row& r : g_rows) {
        r.state = Query(r.app);
        const AppState& s = r.state;
        bool update = HasUpdate(r, m, have);
        anyUpdate |= update;
        SetLabel(r.buttons[kPrimary], !s.target.installed ? T(L"Install") : update ? T(L"Update")
                                      : s.running        ? T(L"Settings")
                                                         : T(L"Open"));
        ShowWindow(r.buttons[kPrimary], SW_SHOWNA);
        ShowWindow(r.buttons[kMore], s.target.installed ? SW_SHOWNA : SW_HIDE);
        EnableWindow(r.buttons[kPrimary], !busy && (s.target.installed || (have && m.apps[r.app].present)));
        EnableWindow(r.buttons[kMore], !busy);
    }
    g_anyUpdate = anyUpdate;
    ShowWindow(g_updateAll, anyUpdate ? SW_SHOWNA : SW_HIDE);
    EnableWindow(g_updateAll, !busy);
    ShowWindow(g_retry, !busy && !have && failed ? SW_SHOWNA : SW_HIDE);
    if (g_shownPage >= 0) {  // a settings page: the store's buttons wait hidden until it slides away
        for (Row& r : g_rows)
            for (HWND b : r.buttons) ShowWindow(b, SW_HIDE);
        ShowWindow(g_updateAll, SW_HIDE);
        ShowWindow(g_retry, SW_HIDE);
    }
    if (g_page >= 0) BuildPage();
    Layout();
    InvalidateRect(g_wnd, nullptr, FALSE);
    for (Row& r : g_rows)
        for (HWND b : r.buttons) InvalidateRect(b, nullptr, FALSE);
}

// --- painting -----------------------------------------------------------------------------------------------------
// A tile's colour: a touch lighter (dark) or greyer (light) while the mouse is over it; its buttons paint on the same
// colour.
COLORREF CardFill(int row) { return MixF(g_card, g_dark ? g_text : g_bg, (g_dark ? 0.04f : 0.35f) * g_mo.lift[row]); }

void BuildBase(HDC screen, int w, int h) {
    delete g_base;
    g_base = new Canvas(screen, w, h);
    Canvas& c = *g_base;
    for (int y = 0; y < c.h; ++y) {  // the window: a soft vertical gradient
        COLORREF col = MixF(g_bg, g_bgBottom, y / (float)c.h);
        DWORD v = (DWORD)(GetRValue(col) << 16 | GetGValue(col) << 8 | GetBValue(col));
        for (int x = 0; x < c.w; ++x) c.px[y * c.w + x] = v;
    }
    // Almost no shadow, as Apple does: on light just a hint where the card meets the background.
    if (!g_dark)
        for (const Row& r : g_rows) c.Shadow(r.rect, (float)Px(20), Px(1), Px(1), 0.05f);
    g_baseDirty = false;
}

// Confetti from the icon when an install finishes.
void Burst(Canvas& c, float cx, float cy) {
    float t = (GetTickCount64() - g_mo.successAt) / (float)kBurstMs;
    if (t >= 1) return;
    float e = EaseOut(t), size = Px(5) * (1 - t * t);
    const COLORREF colors[] = { g_accent, g_good, RGB(255, 204, 0), RGB(255, 55, 95), RGB(175, 82, 222) };
    for (int k = 0; k < 20; ++k) {
        float a = k * 6.2832f / 20 + (k % 2) * 0.16f, dist = Px(k % 2 ? 62 : 82) * e;
        float x = cx + cosf(a) * dist, y = cy + sinf(a) * dist + Px(12) * t * t;  // and a little gravity
        c.Round(x - size / 2, y - size / 2, x + size / 2, y + size / 2, size / 2, colors[k % 5]);
    }
}

void PaintTile(Canvas& c, int i, const Manifest& m, bool have) {
    const Row& row = g_rows[i];
    const AppState& s = row.state;
    RECT r = row.rect;
    int cx = (r.left + r.right) / 2;
    float lift = g_mo.lift[i], rad = (float)Px(20);
    c.Framed((float)r.left, (float)r.top, (float)r.right, (float)r.bottom, rad, CardFill(i),
             g_dark ? MixF(g_cardBorder, g_tertiary, 0.5f * lift) : CardFill(i));

    int is = Px(kIcon), iy = r.top + Px(30) - (int)(Px(5) * lift);
    if (g_appIcons[i]) DrawIconEx(c.dc, cx - is / 2, iy, g_appIcons[i], is, is, 0, nullptr, DI_NORMAL);
    if (g_mo.successRow == i && g_mo.activeInstall) Burst(c, (float)cx, (float)(iy + is / 2));

    int y = r.top + Px(30) + is + Px(16);
    RECT nr{ r.left + Px(12), y, r.right - Px(12), y + Px(26) };
    c.Text(DisplayName(row.app), nr, g_name, g_text, DT_CENTER | DT_VCENTER);

    // Up to three lines of description, centred (the tiles are narrow).
    RECT dr{ r.left + Px(12), y + Px(30), r.right - Px(12), y + Px(30) + Px(50) };
    std::wstring desc = Description(row.app);
    SelectObject(c.dc, g_small);
    SetTextColor(c.dc, g_dim);
    DrawTextW(c.dc, desc.c_str(), (int)desc.size(), &dr, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);

    // One quiet line of state: a coloured dot where it matters, the version.
    bool update = HasUpdate(row, m, have);
    std::wstring latest = have && m.apps[row.app].present ? updates::Widen(updates::VersionText(m.apps[row.app].version)) : L"";
    std::wstring mine = s.version.empty() ? L"" : L"v" + updates::Widen(s.version), line;
    COLORREF color = g_tertiary, dot = CLR_INVALID;
    if (!s.target.installed) line = latest.empty() ? T(L"Not installed") : TF(L"Latest: {version}", { { L"version", latest } });
    else if (update) line = mine + L"  \x2192  v" + latest, color = g_accent, dot = g_accent;
    else if (s.running) line = std::wstring(T(L"Running")) + (mine.empty() ? L"" : L"  \x00B7  " + mine), dot = g_good;
    else line = std::wstring(T(L"Installed")) + (mine.empty() ? L"" : L"  \x00B7  " + mine);
    int ly = y + Px(86), lw = c.Width(line, g_small), dw = dot != CLR_INVALID ? Px(12) : 0, lx = cx - (lw + dw) / 2;
    if (dot != CLR_INVALID) {
        float d = (float)Px(6), dy = ly + Px(9) - d / 2;
        c.Round((float)lx, dy, lx + d, dy + d, d / 2, dot);
    }
    RECT lr{ lx + dw, ly, lx + dw + lw + 1, ly + Px(18) };
    c.Text(line, lr, g_small, color, DT_LEFT | DT_VCENTER);
}

void PaintStore(Canvas& c) {
    RECT client{ 0, 0, c.w, c.h };
    AcquireSRWLockShared(&g_lock);
    Manifest m = g_manifest;
    bool have = g_haveManifest;
    std::wstring status = g_status, error = g_error;
    ReleaseSRWLockShared(&g_lock);

    // Header: the hub's icon, a large title, one line under it.
    int x = Px(kMargin), top = Px(34);
    if (g_hubIcon) {
        DrawIconEx(c.dc, x, top, g_hubIcon, Px(56), Px(56), 0, nullptr, DI_NORMAL);
        x += Px(56) + Px(16);
    }
    RECT title{ x, top - Px(4), client.right - Px(200), top + Px(36) };
    c.Text(L"Krispy Tools", title, g_title, g_text, DT_LEFT | DT_VCENTER);
    bool hubUpdate = have && appversion::official && UpdateAvailable(appversion::text, m.apps[0]);
    std::wstring sub = hubUpdate ? TF(L"Krispy Tools {version} is available.", { { L"version", updates::Widen(updates::VersionText(m.apps[0].version)) } })
                                 : std::wstring(T(L"Small apps that work together.")) + L"  \x00B7  v" + appversion::wide;
    RECT subRect{ x, top + Px(36), client.right - Px(200), top + Px(58) };
    c.Text(sub, subRect, g_font, hubUpdate ? g_accent : g_dim, DT_LEFT | DT_VCENTER);

    for (int i = 0; i < kRows; ++i) PaintTile(c, i, m, have);

    // Footer: progress while busy, else the last error, else whether everything is current; centred and quiet.
    int ft = Px(kContentHeight), retry = IsWindowVisible(g_retry) ? Px(130) : 0;
    RECT f{ Px(kMargin) + retry, ft + Px(8), client.right - Px(kMargin) - retry, ft + Px(kFooter) - Px(8) };
    if (Busy()) {
        unsigned pct = g_job ? g_job->percent.load() : 0;
        std::wstring text = status.empty() ? std::wstring(T(L"Checking for updates...")) : status;
        RECT tr{ f.left, ft + Px(12), f.right, ft + Px(32) };
        c.Text(text, tr, g_small, g_dim, DT_CENTER | DT_VCENTER);
        float bw = (float)Px(220), bl = (client.right - bw) / 2, br = bl + bw, bt = (float)(ft + Px(38)), bb = bt + Px(4);
        c.Round(bl, bt, br, bb, (float)Px(2), MixF(g_bgBottom, g_text, 0.12f));
        if (pct > 0 && pct < 100) {
            c.Round(bl, bt, bl + (br - bl) * g_mo.progress, bb, (float)Px(2), g_accent);
        } else {  // not known yet: a segment sliding along
            float span = br - bl, seg = span / 3, pos = (float)((GetTickCount() / 3) % (unsigned)(span + seg)) - seg;
            float a = bl + (pos < 0 ? 0 : pos), b = bl + pos + seg > br ? br : bl + pos + seg;
            if (b > a) c.Round(a, bt, b, bb, (float)Px(2), g_accent);
        }
    } else {
        std::wstring text = error;
        COLORREF color = g_dim, dot = error.empty() ? CLR_INVALID : g_danger;  // an error: grey text, a red dot
        if (text.empty() && have) {
            text = g_anyUpdate ? T(L"Updates are available.") : T(L"Everything is up to date.");
            color = g_anyUpdate ? g_accent : g_tertiary;
        }
        int room = retry ? client.right - Px(kMargin) * 2 - retry : f.right - f.left;
        int tw = (std::min)(c.Width(text, g_small), room - Px(14)), dw = dot != CLR_INVALID ? Px(14) : 0;
        int tx = retry ? Px(kMargin) : (client.right - tw - dw) / 2, mid = (f.top + f.bottom) / 2;
        if (dot != CLR_INVALID) c.Round((float)tx, mid - Px(7) / 2.0f, tx + (float)Px(7), mid + Px(7) / 2.0f, Px(7) / 2.0f, dot);
        RECT tr{ tx + dw, f.top, tx + dw + tw + 1, f.bottom };
        c.Text(text, tr, g_small, color, DT_LEFT | DT_VCENTER);
    }
}

void PaintPage(Canvas& c, int row);

// The store or a settings page; while one slides over the other, both are drawn and cross-faded with a short slide.
void Paint(HDC screen) {
    RECT client;
    GetClientRect(g_wnd, &client);
    if (!g_base || g_baseDirty || g_base->w != client.right || g_base->h != client.bottom)
        BuildBase(screen, client.right, client.bottom);
    size_t bytes = (size_t)client.right * client.bottom * 4;
    Canvas a(screen, client.right, client.bottom);
    GdiFlush();
    memcpy(a.px, g_base->px, bytes);
    float t = g_pageT;
    if (g_shownPage < 0 || t <= 0) {
        PaintStore(a);
    } else if (t >= 1) {
        PaintPage(a, g_shownPage);
    } else {
        Canvas b(screen, client.right, client.bottom);
        GdiFlush();
        memcpy(b.px, g_base->px, bytes);
        PaintStore(a);
        PaintPage(b, g_shownPage);
        GdiFlush();
        // The background only changes top to bottom, so a sideways shift may clamp at the edges.
        int w = a.w, shiftA = (int)(t * Px(24)), shiftB = (int)((1 - t) * Px(40)), k = (int)(t * 256);
        for (int y = 0; y < a.h; ++y) {
            DWORD* ra = a.px + (size_t)y * w;
            const DWORD* rb = b.px + (size_t)y * w;
            for (int x = 0; x < w; ++x) {
                int xa = x + shiftA, xb = x - shiftB;
                DWORD pa = ra[xa < w ? xa : w - 1], pb = rb[xb > 0 ? xb : 0];
                int r = (int)((pa >> 16) & 0xFF), g = (int)((pa >> 8) & 0xFF), bl = (int)(pa & 0xFF);
                r += ((int)((pb >> 16) & 0xFF) - r) * k >> 8;
                g += ((int)((pb >> 8) & 0xFF) - g) * k >> 8;
                bl += ((int)(pb & 0xFF) - bl) * k >> 8;
                ra[x] = (DWORD)(r << 16 | g << 8 | bl);
            }
        }
    }
    a.Blit(screen, 0, 0);
}

enum class Look { Primary, Link, More };

Look LookOf(int id) {
    if (id == kUpdateAllId || id == kRetryId) return Look::Link;
    return (id - 100) % 10 == kMore ? Look::More : Look::Primary;
}

// A check mark drawn along its stroke up to `amount` (0..1), centred on (cx, cy): round dots stamped along the path.
void Check(Canvas& c, float cx, float cy, float k, float amount, COLORREF color) {
    float px[] = { cx - k * 0.95f, cx - k * 0.25f, cx + k * 1.05f }, py[] = { cy + k * 0.05f, cy + k * 0.72f, cy - k * 0.70f };
    float len[2], total = 0;
    for (int i = 0; i < 2; ++i) total += len[i] = hypotf(px[i + 1] - px[i], py[i + 1] - py[i]);
    float todo = total * (amount < 0 ? 0 : amount > 1 ? 1 : amount), r = Px(2) * 1.05f;
    for (int i = 0; i < 2 && todo > 0; ++i) {
        float part = todo < len[i] ? todo : len[i];
        for (float d = 0; d <= part; d += 0.75f) {
            float x = px[i] + (px[i + 1] - px[i]) * d / len[i], y = py[i] + (py[i + 1] - py[i]) * d / len[i];
            c.Round(x - r, y - r, x + r, y + r, r, color);
        }
        todo -= part;
    }
}

// App Store buttons: grey pills with bold blue capitals, blue text links, a grey circle for "...". Hover and press ease
// in and out; while its app downloads a tile's button becomes a progress ring with a stop square, then a green check.
void DrawButton(const DRAWITEMSTRUCT* d) {
    int id = (int)d->CtlID, slot = Slot(id), row = id >= 100 && id < kUpdateAllId ? (id - 100) / 10 : -1;
    RECT rc = d->rcItem;
    Canvas c(d->hDC, rc.right - rc.left, rc.bottom - rc.top);
    COLORREF under = row >= 0 ? CardFill(row) : g_bg;
    if (row < 0) {  // on the window's gradient: take the colour at the button's middle
        POINT mid{ (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
        MapWindowPoints(d->hwndItem, g_wnd, &mid, 1);
        RECT client;
        GetClientRect(g_wnd, &client);
        under = MixF(g_bg, g_bgBottom, mid.y / (float)(client.bottom ? client.bottom : 1));
    }
    HBRUSH ub = CreateSolidBrush(under);
    RECT all{ 0, 0, c.w, c.h };
    FillRect(c.dc, &all, ub);
    DeleteObject(ub);

    Look look = LookOf(id);
    bool disabled = d->itemState & ODS_DISABLED;
    bool focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);
    float hv = disabled ? 0 : g_mo.hover[slot], pr = g_mo.press[slot];
    float sx = Px(3) * pr, sy = Px(2) * pr;  // squash when pressed
    float l = sx, t = sy, w = c.w - sx, h = c.h - sy, rad = (h - t) / 2;
    float cx = c.w / 2.0f, cy = c.h / 2.0f;
    bool mainOfTile = row >= 0 && look == Look::Primary;
    ULONGLONG now = GetTickCount64();

    if (mainOfTile && g_mo.successRow == row && now - g_mo.successAt < kSuccessMs) {  // done: a green check
        float st = (now - g_mo.successAt) / (float)kSuccessMs, grow = EaseOut(st * 5), r = c.h / 2.0f * grow;
        c.Round(cx - r, cy - r, cx + r, cy + r, r, g_good);
        Check(c, cx, cy, c.h * 0.22f, EaseOut((st - 0.1f) * 3.5f), RGB(255, 255, 255));
        c.Blit(d->hDC, rc.left, rc.top);
        return;
    }
    if (mainOfTile && Busy() && g_mo.activeRow == row) {  // working: the App Store's progress ring
        unsigned pct = g_job ? g_job->percent.load() : 0;
        float r = c.h / 2.0f - Px(3), thick = (float)Px(3);
        c.Arc(cx, cy, r, 0, 6.2832f, thick, MixF(under, g_text, 0.14f));
        if (pct > 0 && pct < 100) {
            c.Arc(cx, cy, r, 0, 6.2832f * g_mo.progress, thick, g_accent);
        } else {
            float spin = (now % 1000) / 1000.0f * 6.2832f;
            c.Arc(cx, cy, r, spin, 1.6f, thick, g_accent);
        }
        float sq = (float)Px(8);
        c.Round(cx - sq / 2, cy - sq / 2, cx + sq / 2, cy + sq / 2, (float)Px(2), g_accent);
        c.Blit(d->hDC, rc.left, rc.top);
        return;
    }

    COLORREF text = g_accent, fill = g_button;
    if (look == Look::Link) {
        if (hv > 0 || pr > 0) c.Round(l, t, w, h, rad, MixF(under, g_button, 0.9f * hv + 0.3f * pr));
        if (disabled) text = g_tertiary;
    } else {
        fill = MixF(g_button, g_text, (g_dark ? 0.10f : 0.05f) * hv + 0.08f * pr);
        if (disabled) text = g_tertiary;
        c.Round(l, t, w, h, rad, fill);
    }
    if (focus) {  // keyboard focus: an accent ring around the edge
        c.Round(l, t, w, h, rad, g_accent);
        c.Round(l + 2, t + 2, w - 2, h - 2, rad - 2, look == Look::Link ? under : fill);
    }
    if (look == Look::More) {  // three blue dots
        float d3 = (float)Px(4), gap = (float)Px(3), x = cx - d3 * 1.5f - gap, y = cy - d3 / 2;
        for (int k = 0; k < 3; ++k, x += d3 + gap) c.Round(x, y, x + d3, y + d3, d3 / 2, text);
    } else {
        wchar_t label[128];
        GetWindowTextW(d->hwndItem, label, ARRAYSIZE(label));
        c.Text(label, all, look == Look::Link ? g_font : g_bold, text, DT_CENTER | DT_VCENTER);
    }
    c.Blit(d->hDC, rc.left, rc.top);
}

// Buttons tell the motion which one is under the mouse or held down.
LRESULT CALLBACK ButtonProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    int slot = Slot(GetDlgCtrlID(h));
    switch (msg) {
        case WM_ERASEBKGND: return 1;  // DrawButton paints every pixel: erasing first only makes it flash
        case WM_MOUSEMOVE:
            if (g_mo.hotSlot != slot) {
                g_mo.hotSlot = slot;
                g_mo.hoverRow = slot < kRows * kButtons ? slot / kButtons : -1;
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
                TrackMouseEvent(&tme);
                Kick();
            }
            break;
        case WM_MOUSELEAVE:
            if (g_mo.hotSlot == slot) g_mo.hotSlot = -1, g_mo.hoverRow = -1, Kick();
            break;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: g_mo.pressSlot = slot; Kick(); break;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (g_mo.pressSlot == slot) g_mo.pressSlot = -1, Kick();
            break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// --- actions ------------------------------------------------------------------------------------------------------
void Uninstall(int app) {
    std::wstring q = TF(L"Remove {app}? Its settings are kept.", { { L"app", DisplayName(app) } });
    if (MessageBoxW(g_wnd, q.c_str(), L"Krispy Tools", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    g_mo.activeRow = app - kFirstApp;
    g_mo.activeInstall = false;
    Start({ { OpKind::Uninstall, app } });
}

void OpenPage(int row);

// The tile's "..." menu: what is used less often than Open.
void MoreMenu(int row) {
    const Row& r = g_rows[row];
    enum { kMenuOpen = 1, kMenuSettings, kMenuStartup, kMenuUninstall };
    HMENU menu = CreatePopupMenu();
    if (!r.state.running) AppendMenuW(menu, MF_STRING, kMenuOpen, T(L"Open"));
    AppendMenuW(menu, MF_STRING, kMenuSettings, T(L"Settings"));
    AppendMenuW(menu, MF_STRING | (r.state.startup ? MF_CHECKED : 0), kMenuStartup, T(L"Start with Windows"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuUninstall, T(L"Uninstall"));
    RECT b;
    GetWindowRect(r.buttons[kMore], &b);
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_RIGHTALIGN | TPM_TOPALIGN, b.right, b.bottom + Px(4), 0,
                             g_wnd, nullptr);
    DestroyMenu(menu);
    switch (cmd) {
        case kMenuOpen: StartApp(r.app); SetTimer(g_wnd, kRefreshTimer, 300, nullptr); break;
        case kMenuSettings:
            if (HasPage(r.app)) OpenPage(row);
            else OpenSettings(r.app), SetTimer(g_wnd, kRefreshTimer, 300, nullptr);
            break;
        case kMenuStartup: SetStartup(r.app, !r.state.startup); Refresh(); break;
        case kMenuUninstall: Uninstall(r.app); break;
    }
}

void OnButton(int id) {
    g_mo.activeRow = -1;
    if (id == kUpdateAllId) {
        Start({ { OpKind::UpdateAll, 0 } });
        return;
    }
    if (id == kRetryId) {
        Start({ { OpKind::Fetch, 0 } });
        return;
    }
    int row = (id - 100) / 10, kind = (id - 100) % 10;
    if (row < 0 || row >= kRows) return;
    const Row& r = g_rows[row];
    if (kind == kMore) {
        MoreMenu(row);
        return;
    }
    AcquireSRWLockShared(&g_lock);
    bool update = HasUpdate(r, g_manifest, g_haveManifest);
    ReleaseSRWLockShared(&g_lock);
    if (!r.state.target.installed || update) {
        g_mo.activeRow = row;
        g_mo.activeInstall = true;
        Start({ { OpKind::Install, r.app } });
    }
    else if (r.state.running && HasPage(r.app)) OpenPage(row);
    else if (r.state.running) OpenSettings(r.app), SetTimer(g_wnd, kRefreshTimer, 300, nullptr);
    else StartApp(r.app), SetTimer(g_wnd, kRefreshTimer, 300, nullptr);
}

void Finished() {
    WaitForSingleObject(g_worker, INFINITE);
    CloseHandle(g_worker);
    g_worker = nullptr;
    delete g_job;
    g_job = nullptr;
    if (g_closeWhenDone || g_exitAfter) {
        DestroyWindow(g_wnd);
        return;
    }
    // The tile that worked: a check (and confetti for an install), or a shake when it failed.
    if (g_mo.activeRow >= 0) {
        if (!g_failed) g_mo.successRow = g_mo.activeRow, g_mo.successAt = GetTickCount64();
        else g_mo.failRow = g_mo.activeRow, g_mo.failAt = GetTickCount64();
    }
    g_mo.activeRow = -1;
    Refresh();
    Kick();
}

void Repaint(HWND h);

// One frame: ease every value toward where it is going; stop the timer once nothing moves.
void Tick() {
    ULONGLONG now = GetTickCount64();
    float dt = (now - g_mo.last) / 1000.0f;
    g_mo.last = now;
    if (dt > 0.1f) dt = 0.1f;
    float k = 1 - expf(-dt / 0.07f);
    bool moving = false;
    auto ease = [&](float& v, float target) {
        float d = target - v;
        if (fabsf(d) < 0.004f) v = target;
        else v += d * k, moving = true;
    };
    for (int i = 0; i < kRows; ++i) ease(g_mo.lift[i], g_mo.hoverRow == i && g_shownPage < 0 ? 1.0f : 0.0f);
    {  // the page slides a little slower than a hover
        float target = g_page >= 0 ? 1.0f : 0.0f, d = target - g_pageT, kp = 1 - expf(-dt / 0.085f);
        if (fabsf(d) < 0.003f) g_pageT = target;
        else g_pageT += d * kp, moving = true;
        if (g_page < 0 && g_shownPage >= 0 && g_pageT <= 0) {  // back on the store: its buttons return
            g_shownPage = -1;
            g_items.clear();
            Refresh();
        }
    }
    for (int i = 0; i < (int)g_items.size() && i < kMaxItems; ++i) {
        ease(g_itemHover[i], g_hotItem == i ? 1.0f : 0.0f);
        ease(g_itemPress[i], g_pressItem == i && g_hotItem == i ? 1.0f : 0.0f);
        ease(g_itemOn[i], g_items[i].on ? 1.0f : 0.0f);
    }
    for (int s = 0; s < kSlots; ++s) {
        ease(g_mo.hover[s], g_mo.hotSlot == s ? 1.0f : 0.0f);
        ease(g_mo.press[s], g_mo.pressSlot == s ? 1.0f : 0.0f);
    }
    if (Busy()) {  // the progress eases on its own: it alone does not need a full repaint
        unsigned pct = g_job ? g_job->percent.load() : 0;
        float d = (pct > 0 && pct < 100 ? pct / 100.0f : g_mo.progress) - g_mo.progress;
        g_mo.progress += fabsf(d) < 0.004f ? d : d * k;
    }
    if (g_mo.successRow >= 0) {
        if (now - g_mo.successAt < kSuccessMs) moving = true;
        else g_mo.successRow = -1;
    }
    if (g_mo.failRow >= 0) {
        Layout();
        if (now - g_mo.failAt < kFailMs) {
            float t = (now - g_mo.failAt) / (float)kFailMs;
            HWND b = g_rows[g_mo.failRow].buttons[kPrimary];
            RECT r;
            GetWindowRect(b, &r);
            MapWindowPoints(nullptr, g_wnd, reinterpret_cast<POINT*>(&r), 2);
            SetWindowPos(b, nullptr, r.left + (int)(sinf(t * 25.13f) * Px(7) * (1 - t)), r.top, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            moving = true;
        } else {
            g_mo.failRow = -1;
        }
    }
    if (moving) {
        Repaint(g_wnd);
    } else if (Busy()) {  // only the progress moves: repaint just the footer and the busy button
        RECT f;
        GetClientRect(g_wnd, &f);
        f.top = Px(kContentHeight);
        InvalidateRect(g_wnd, &f, FALSE);
        if (g_mo.activeRow >= 0) InvalidateRect(g_rows[g_mo.activeRow].buttons[kPrimary], nullptr, FALSE);
    } else {
        Repaint(g_wnd);
        KillTimer(g_wnd, kAnimTimer);
        g_mo.running = false;
    }
}

void Repaint(HWND h) {
    InvalidateRect(h, nullptr, FALSE);
    for (Row& r : g_rows)
        for (HWND b : r.buttons) InvalidateRect(b, nullptr, FALSE);
    InvalidateRect(g_updateAll, nullptr, FALSE);
    InvalidateRect(g_retry, nullptr, FALSE);
}

// --- settings pages -----------------------------------------------------------------------------------------------
// The values are the apps' own (Software\WirelessBattery); after each change the app is told to read them again.
enum Act {
    kActNone, kActBack, kActMode = 10, kActMonitorMain = 20, kActMonitorAll, kActLock, kActMakeRoom, kActTray, kActStartup,
    kActRemember, kActShortcutOn, kActShortcutChange
};
constexpr int kModeCount = 6;  // Now Playing's spots; the last ("where you dragged it") only once it was dragged
const wchar_t* const kModeNames[kModeCount] = { L"Next to the battery levels", L"At the left end of the taskbar",
                                                L"Next to the taskbar apps", L"Centred in the free space",
                                                L"Float on the desktop", L"Where you dragged it" };

int GetInt(const wchar_t* name, int fallback) { return (int)RegDword(krispy::kSettingsKey, name, (DWORD)fallback); }
void SetInt(const wchar_t* name, int v) {
    DWORD d = (DWORD)v;
    RegSetKeyValueW(HKEY_CURRENT_USER, krispy::kSettingsKey, name, REG_DWORD, &d, sizeof(d));
}
std::wstring GetText(const wchar_t* name) {
    wchar_t buf[512] = {};
    DWORD size = sizeof(buf) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, krispy::kSettingsKey, name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return L"";
    return buf;
}
void SetText(const wchar_t* name, const std::wstring& v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, krispy::kSettingsKey, name, REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

// Volume Mixer's shortcut as it reads it; before its first start, the default it would take.
mixer_settings::Shortcut LoadShortcut() {
    mixer_settings::Shortcut s = mixer_settings::Default();
    DWORD v = 0, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, krispy::kSettingsKey, L"VolumeMixerHotkey", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS)
        mixer_settings::Decode(v, s);
    return s;
}

std::wstring KeyName(unsigned vk) {  // as Volume Mixer names keys
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, (wchar_t)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    switch (vk) {
        case VK_PRIOR: case VK_NEXT: case VK_END: case VK_HOME: case VK_LEFT: case VK_UP: case VK_RIGHT: case VK_DOWN:
        case VK_INSERT: case VK_DELETE: case VK_DIVIDE: case VK_NUMLOCK: sc |= 0x100; break;
    }
    wchar_t buf[64] = {};
    if (sc && GetKeyNameTextW((LONG)(sc << 16), buf, ARRAYSIZE(buf)) > 0) return buf;
    wchar_t hex[16];
    wsprintfW(hex, L"Key %02X", vk);
    return hex;
}

unsigned HeldMods() {
    unsigned m = 0;
    if (GetKeyState(VK_CONTROL) < 0) m |= mixer_settings::kCtrl;
    if (GetKeyState(VK_MENU) < 0) m |= mixer_settings::kAlt;
    if (GetKeyState(VK_SHIFT) < 0) m |= mixer_settings::kShift;
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) m |= mixer_settings::kWin;
    return m;
}

constexpr int kPageTop = 124, kRowHeight = 40, kHeaderRow = 26, kGroupGap = 16;

// The page's rows and where they go, read fresh from the registry.
void BuildPage() {
    std::vector<Item> items;
    if (g_page < 0) { g_items.clear(); return; }
    const Row& row = g_rows[g_page];
    RECT client;
    GetClientRect(g_wnd, &client);
    int colW = (client.right - Px(kMargin) * 2 - Px(24)) / 2, x = Px(kMargin), y = Px(kPageTop), group = -1;
    auto add = [&](Kind k, std::wstring label, int act = kActNone, bool on = false, bool enabled = true, std::wstring value = L"") {
        Item it{ k, std::move(label), std::move(value), act, on, enabled };
        int h = k == Kind::Header ? kHeaderRow : k == Kind::Note ? 40 : kRowHeight;
        it.rect = { x, y, x + colW, y + Px(h) };
        y += Px(h);
        if (k == Kind::Header) {
            wchar_t up[128];
            lstrcpynW(up, it.label.c_str(), ARRAYSIZE(up));
            CharUpperW(up);
            it.label = up;
        }
        bool inGroup = k != Kind::Header && k != Kind::Note;
        if (inGroup && group < 0) group = (int)items.size(), it.first = true;
        items.push_back(it);
    };
    auto end = [&]() {  // closes a group of rows
        if (group >= 0) items.back().last = true;
        group = -1;
        y += Px(kGroupGap);
    };
    auto column = [&](int c) { x = Px(kMargin) + c * (colW + Px(24)), y = Px(kPageTop); };

    Item back{ Kind::Back, L"Krispy Tools" };
    back.act = kActBack;
    back.rect = { Px(kMargin) - Px(10), Px(14), Px(kMargin) + Px(130), Px(42) };
    items.push_back(back);

    bool startup = row.state.startup;
    if (row.app == 2) {  // Now Playing
        int mode = GetInt(L"NowPlayingSpot", 0), along = GetInt(L"NowPlayingAlong", -1);
        if (mode < 0 || mode >= kModeCount || (mode == kModeCount - 1 && along < 0)) mode = 0;
        std::wstring monitor = GetText(L"NowPlayingMonitor");
        if (monitor.empty()) monitor = L"main";
        column(0);
        add(Kind::Header, T(L"Position"));
        for (int i = 0; i < kModeCount; ++i)
            if (i < kModeCount - 1 || along >= 0) add(Kind::Choice, T(kModeNames[i]), kActMode + i, mode == i);
        end();
        column(1);
        bool floating = mode == 4;
        add(Kind::Header, T(L"Taskbars"));
        add(Kind::Choice, T(L"Main taskbar"), kActMonitorMain, monitor == L"main", !floating);
        add(Kind::Choice, T(L"Every taskbar"), kActMonitorAll, monitor == L"all", !floating);
        if (monitor != L"main" && monitor != L"all")  // one other monitor, chosen in Now Playing's own menu
            add(Kind::Choice, T(L"A chosen monitor only"), kActNone, true, !floating);
        end();
        add(Kind::Header, T(L"Options"));
        add(Kind::Switch, T(L"Lock position"), kActLock, GetInt(L"NowPlayingLocked", 0) != 0);
        add(Kind::Switch, T(L"Make room for other taskbar widgets"), kActMakeRoom, GetInt(L"MakeRoomForOtherWidgets", 1) != 0);
        add(Kind::Switch, T(L"Show a tray icon"), kActTray, GetInt(L"NowPlayingTrayIcon", 0) != 0);
        add(Kind::Switch, T(L"Start with Windows"), kActStartup, startup);
        end();
    } else {  // Volume Mixer
        mixer_settings::Shortcut sc = LoadShortcut();
        column(0);
        add(Kind::Header, T(L"App volumes"));
        add(Kind::Switch, T(L"Remember app volumes"), kActRemember, GetInt(L"RememberAppVolumes", 0) != 0);
        end();
        y -= Px(kGroupGap) - Px(6);
        add(Kind::Note, T(L"Each app gets back the volume you last gave it."));
        y += Px(kGroupGap) - Px(6);
        add(Kind::Header, T(L"General"));
        add(Kind::Switch, T(L"Start with Windows"), kActStartup, startup);
        end();
        column(1);
        add(Kind::Header, T(L"Shortcut"));
        add(Kind::Switch, T(L"Open with a shortcut"), kActShortcutOn, sc.enabled);
        std::wstring keys = mixer_settings::ComboText(sc.mods, KeyName(sc.vk));
        if (g_capture) {
            std::wstring held = mixer_settings::ComboText(HeldMods(), L"");
            keys = held.empty() ? T(L"Press the new keys...") : held + L"...";
        }
        add(Kind::Value, T(L"Keys"), kActShortcutChange, g_capture, sc.enabled, keys);
        end();
        y -= Px(kGroupGap) - Px(6);
        add(Kind::Note, g_capture ? T(L"Hold Ctrl, Alt, Shift or Win and press a key. Esc cancels.")
                                  : T(L"Click the keys to change them."));
    }
    if (items.size() > kMaxItems) items.resize(kMaxItems);
    bool same = items.size() == g_items.size();
    for (size_t i = 0; same && i < items.size(); ++i) same = items[i].kind == g_items[i].kind && items[i].act == g_items[i].act;
    if (!same) {  // a different list (another page, or a row came or went): start its motion from rest
        g_hotItem = g_pressItem = -1;
        for (size_t i = 0; i < items.size(); ++i) g_itemHover[i] = g_itemPress[i] = 0, g_itemOn[i] = items[i].on ? 1.0f : 0.0f;
    }
    g_items = std::move(items);
}

int HitItem(POINT pt) {
    for (int i = 0; i < (int)g_items.size(); ++i) {
        const Item& it = g_items[i];
        if (it.act != kActNone && it.enabled && PtInRect(&it.rect, pt)) return i;
    }
    return -1;
}

// A stroke from (x0, y0) to (x1, y1): round dots stamped along it.
void Stroke(Canvas& c, float x0, float y0, float x1, float y1, float thick, COLORREF color) {
    float len = hypotf(x1 - x0, y1 - y0), r = thick / 2;
    for (float d = 0; d <= len; d += 0.75f) {
        float x = x0 + (x1 - x0) * d / len, y = y0 + (y1 - y0) * d / len;
        c.Round(x - r, y - r, x + r, y + r, r, color);
    }
}

// Apple's switch: a green track and a white knob that stretches a little while pressed.
void Switch(Canvas& c, float right, float cy, float on, float press, bool enabled, COLORREF under) {
    float w = (float)Px(42), h = (float)Px(25), l = right - w, t = cy - h / 2, pad = (float)Px(2);
    COLORREF off = g_dark ? RGB(57, 57, 61) : RGB(229, 229, 234), green = g_dark ? RGB(48, 209, 88) : RGB(52, 199, 89);
    COLORREF track = MixF(off, green, on);
    if (!enabled) track = MixF(track, under, 0.5f);
    c.Round(l, t, l + w, t + h, h / 2, track);
    float k = h - pad * 2, kw = k + Px(5) * press, kx = l + pad + (w - pad * 2 - kw) * on;
    if (!g_dark) c.Round(kx, t + pad + Px(1), kx + kw, t + pad + k + Px(1), k / 2, RGB(0, 0, 0), CLR_INVALID, 0.10f);
    c.Round(kx, t + pad, kx + kw, t + pad + k, k / 2, enabled ? RGB(255, 255, 255) : MixF(RGB(255, 255, 255), under, 0.4f));
}

void PaintPage(Canvas& c, int rowIndex) {
    const Row& row = g_rows[rowIndex];
    const AppState& s = row.state;
    COLORREF sep = MixF(g_card, g_text, g_dark ? 0.12f : 0.09f);

    // Header: the app's icon, its name large, one line of state.
    int top = Px(52), is = Px(56), x = Px(kMargin);
    if (g_appIcons[rowIndex]) DrawIconEx(c.dc, x, top, g_appIcons[rowIndex], is, is, 0, nullptr, DI_NORMAL);
    RECT name{ x + is + Px(16), top - Px(2), c.w - Px(kMargin), top + Px(36) };
    c.Text(DisplayName(row.app), name, g_title, g_text, DT_LEFT | DT_VCENTER);
    std::wstring mine = s.version.empty() ? L"" : L"  \x00B7  v" + updates::Widen(s.version);
    std::wstring line = std::wstring(s.running ? T(L"Running") : T(L"Not running")) + mine;
    int ly = top + Px(36), lx = name.left;
    if (s.running) {
        float d = (float)Px(6), dy = ly + Px(11) - d / 2;
        c.Round((float)lx, dy, lx + d, dy + d, d / 2, g_good);
        lx += Px(12);
    }
    RECT lr{ lx, ly, c.w - Px(kMargin), ly + Px(22) };
    c.Text(line, lr, g_font, g_dim, DT_LEFT | DT_VCENTER);

    for (int i = 0; i < (int)g_items.size(); ++i) {
        const Item& it = g_items[i];
        RECT r = it.rect;
        float hv = g_itemHover[i], pr = g_itemPress[i], on = g_itemOn[i];
        float l = (float)r.left, t = (float)r.top, rr = (float)r.right, b = (float)r.bottom, rad = (float)Px(12);
        if (it.kind == Kind::Back) {  // "< Krispy Tools" in blue, a soft pill on hover
            if (hv > 0 || pr > 0) c.Round(l, t, rr, b, (b - t) / 2, MixF(MixF(g_bg, g_bgBottom, t / c.h), g_button, 0.9f * hv + 0.3f * pr));
            float cy = (t + b) / 2, cx = l + Px(16), k = (float)Px(5);
            Stroke(c, cx + k * 0.55f, cy - k, cx - k * 0.45f, cy, (float)Px(2), g_accent);
            Stroke(c, cx - k * 0.45f, cy, cx + k * 0.55f, cy + k, (float)Px(2), g_accent);
            RECT tr{ r.left + Px(28), r.top, r.right - Px(8), r.bottom };
            c.Text(it.label, tr, g_font, g_accent, DT_LEFT | DT_VCENTER);
            continue;
        }
        if (it.kind == Kind::Header) {
            RECT tr{ r.left + Px(16), r.top, r.right, r.bottom - Px(6) };
            c.Text(it.label, tr, g_small, g_dim, DT_LEFT | DT_BOTTOM);
            continue;
        }
        if (it.kind == Kind::Note) {
            RECT tr{ r.left + Px(16), r.top, r.right - Px(16), r.bottom };
            SelectObject(c.dc, g_small);
            SetTextColor(c.dc, g_tertiary);
            DrawTextW(c.dc, it.label.c_str(), (int)it.label.size(), &tr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            continue;
        }
        // A row of a group: the group's card, round only at its ends, with a hairline between rows.
        COLORREF fill = MixF(g_card, g_text, (g_dark ? 0.06f : 0.035f) * hv + 0.05f * pr);
        auto band = [&](COLORREF col) {
            int mid = (r.top + r.bottom) / 2;
            if (it.first || it.last) c.Round(l, t, rr, b, rad, col);
            if (!it.first) c.Fill(r.left, r.top, r.right, mid, col);
            if (!it.last) c.Fill(r.left, mid, r.right, r.bottom, col);
        };
        band(g_dark ? MixF(g_card, g_cardBorder, 0.5f) : g_card);
        if (hv > 0 || pr > 0) band(fill);
        else fill = g_card;
        if (!it.first) c.Fill(r.left + Px(16), r.top, r.right, r.top + 1, sep);
        COLORREF text = it.enabled ? g_text : g_tertiary;
        int right = r.right - Px(14);
        if (it.kind == Kind::Switch) {
            Switch(c, (float)right, (t + b) / 2, on, pr, it.enabled, fill);
            right -= Px(54);
        } else if (it.kind == Kind::Choice) {
            if (on > 0.01f) Check(c, (float)right - Px(8), (t + b) / 2, (float)Px(6), on, it.enabled ? g_accent : g_tertiary);
            right -= Px(28);
        } else if (it.kind == Kind::Value) {  // the keys in a small pill; blue while waiting for new ones
            int vw = c.Width(it.value, g_font) + Px(22), vh = Px(26);
            float pl = (float)(right - vw), pt = (t + b) / 2 - vh / 2.0f;
            COLORREF pill = MixF(g_button, g_accent, 0.16f * on), vt = it.enabled ? MixF(g_text, g_accent, on) : g_tertiary;
            c.Round(pl, pt, (float)right, pt + vh, vh / 2.0f, pill);
            RECT vr{ (int)pl, (int)pt, right, (int)pt + vh };
            c.Text(it.value, vr, g_font, vt, DT_CENTER | DT_VCENTER);
            right = (int)pl - Px(10);
        }
        RECT tr{ r.left + Px(16), r.top, right, r.bottom };
        c.Text(it.label, tr, g_font, text, DT_LEFT | DT_VCENTER);
    }

    // Footer: when the changes take effect.
    int ft = Px(kContentHeight);
    std::wstring note = s.running ? std::wstring(T(L"Changes apply right away."))
                                  : TF(L"Changes apply when {app} starts.", { { L"app", DisplayName(row.app) } });
    RECT f{ Px(kMargin), ft + Px(8), c.w - Px(kMargin), ft + Px(kFooter) - Px(8) };
    c.Text(note, f, g_small, g_tertiary, DT_CENTER | DT_VCENTER);
}

void OpenPage(int row) {
    g_page = g_shownPage = row;
    g_capture = false;
    g_items.clear();
    Refresh();  // hides the store's buttons and builds the page
    SetFocus(g_wnd);
    Kick();
}

void ClosePage() {
    if (g_page < 0) return;
    g_page = -1;
    g_capture = false;
    g_hotItem = g_pressItem = -1;
    Kick();
}

void Changed(int app, bool everyone = false) {
    if (everyone) krispy::PostAll(krispy::Event::SettingsChanged, kSelf);
    else krispy::Post(static_cast<krispy::AppId>(app), krispy::Event::SettingsChanged, kSelf);
}

void DoItem(int i) {
    if (i < 0 || i >= (int)g_items.size() || g_page < 0) return;
    const Item& it = g_items[i];
    int app = g_rows[g_page].app;
    if (it.act != kActShortcutChange) g_capture = false;
    switch (it.act) {
        case kActBack: ClosePage(); return;
        case kActMonitorMain: SetText(L"NowPlayingMonitor", L"main"); Changed(app); break;
        case kActMonitorAll: SetText(L"NowPlayingMonitor", L"all"); Changed(app); break;
        case kActLock: SetInt(L"NowPlayingLocked", !it.on); Changed(app); break;
        case kActMakeRoom: SetInt(L"MakeRoomForOtherWidgets", !it.on); Changed(app, true); break;  // BatteryHub's too
        case kActTray: SetInt(L"NowPlayingTrayIcon", !it.on); Changed(app); break;
        case kActStartup: SetStartup(app, !it.on); g_rows[g_page].state = Query(app); break;
        case kActRemember: SetInt(L"RememberAppVolumes", !it.on); Changed(app); break;
        case kActShortcutOn: {
            mixer_settings::Shortcut s = LoadShortcut();
            s.enabled = !s.enabled;
            SetInt(L"VolumeMixerHotkey", (int)mixer_settings::Encode(s));
            Changed(app);
            break;
        }
        case kActShortcutChange: g_capture = !g_capture; break;
        default:
            if (it.act >= kActMode && it.act < kActMode + kModeCount) SetInt(L"NowPlayingSpot", it.act - kActMode), Changed(app);
    }
    BuildPage();
    Kick();
}

// While waiting for the shortcut: modifiers show as they are held; a valid combination is saved, Esc cancels.
void CaptureKey(UINT vk) {
    if (vk == VK_ESCAPE) {
        g_capture = false;
    } else if (mixer_settings::Acceptable(HeldMods(), vk)) {
        mixer_settings::Shortcut s{ true, HeldMods(), vk };
        SetInt(L"VolumeMixerHotkey", (int)mixer_settings::Encode(s));
        Changed(g_rows[g_page].app);
        g_capture = false;
    }
    BuildPage();
    Kick();
}

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == krispy::SyncMessage()) {
        auto e = static_cast<krispy::Event>(wp);
        if (e == krispy::Event::Quit) PostMessageW(h, WM_CLOSE, 0, 0);
        else if (!Busy()) SetTimer(h, kRefreshTimer, 300, nullptr);  // another app started, exited or changed
        return 0;
    }
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            Paint(dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_CTLCOLORBTN: return (LRESULT)g_bgBrush;
        case WM_DRAWITEM: DrawButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); return TRUE;
        case WM_COMMAND:
            if (HIWORD(wp) == BN_CLICKED && !Busy() && g_shownPage < 0) OnButton(LOWORD(wp));
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (g_page >= 0 && g_capture) {
                CaptureKey((UINT)wp);
                return 0;
            }
            if (g_page >= 0 && (wp == VK_ESCAPE || wp == VK_BACK || (msg == WM_SYSKEYDOWN && wp == VK_LEFT))) {
                ClosePage();
                return 0;
            }
            break;
        case WM_KEYUP:
        case WM_SYSKEYUP:
        case WM_SYSCHAR:
            if (g_page >= 0 && g_capture) {  // a modifier let go: show what is still held; no menu on Alt
                if (msg != WM_SYSCHAR) BuildPage(), Kick();
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            if (g_page >= 0) {
                POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
                g_pressItem = HitItem(pt);
                if (g_pressItem >= 0) SetCapture(h), Kick();
                else if (g_capture) g_capture = false, BuildPage(), Kick();  // a click elsewhere cancels
            }
            return 0;
        case WM_LBUTTONUP:
            if (g_page >= 0 && g_pressItem >= 0) {
                POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
                int was = g_pressItem;
                g_pressItem = -1;
                ReleaseCapture();
                if (HitItem(pt) == was) DoItem(was);
                Kick();
            }
            return 0;
        case WM_XBUTTONUP:  // the mouse's back button
            if (g_page >= 0 && GET_XBUTTON_WPARAM(wp) == XBUTTON1) ClosePage();
            return TRUE;
        case WM_APP_STATUS: {
            RECT f;
            GetClientRect(h, &f);
            f.top = Px(kContentHeight);
            InvalidateRect(h, &f, FALSE);
            return 0;
        }
        case WM_APP_DONE: Finished(); return 0;
        case WM_TIMER:
            if (wp == kRefreshTimer) {
                KillTimer(h, kRefreshTimer);
                if (!Busy()) Refresh();
            } else if (wp == kAnimTimer) {
                Tick();
            }
            return 0;
        case WM_MOUSEMOVE: {  // which tile (or page row) the mouse is over (buttons report their own tile)
            POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
            TrackMouseEvent(&tme);
            if (g_page >= 0) {
                int hot = HitItem(pt);
                if (hot != g_hotItem) g_hotItem = hot, Kick();
                return 0;
            }
            int over = -1;
            for (int i = 0; i < kRows; ++i)
                if (PtInRect(&g_rows[i].rect, pt)) over = i;
            if (over != g_mo.hoverRow) g_mo.hoverRow = over, Kick();
            return 0;
        }
        case WM_MOUSELEAVE:
            if (g_hotItem >= 0) g_hotItem = -1, Kick();
            if (g_mo.hotSlot < 0 && g_mo.hoverRow >= 0) g_mo.hoverRow = -1, Kick();
            return 0;
        case WM_ACTIVATEAPP:
            if (wp && !Busy()) SetTimer(h, kRefreshTimer, 100, nullptr);
            return 0;
        case WM_SETTINGCHANGE:
            if (lp && lstrcmpiW(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) {
                LoadTheme();
                Repaint(h);
            }
            return 0;
        case WM_DPICHANGED:
            g_dpi = HIWORD(wp);
            LoadFonts();
            for (Row& r : g_rows)
                for (HWND b : r.buttons) SendMessageW(b, WM_SETFONT, (WPARAM)g_font, FALSE);
            SendMessageW(g_updateAll, WM_SETFONT, (WPARAM)g_font, FALSE);
            SendMessageW(g_retry, WM_SETFONT, (WPARAM)g_font, FALSE);
            SizeWindow(reinterpret_cast<const RECT*>(lp));
            LoadIcons();
            BuildPage();
            Layout();
            Repaint(h);
            return 0;
        case WM_CLOSE:
            if (Busy()) {  // let the worker stop at its next check, then close
                if (g_job) g_job->cancelled = true;
                g_closeWhenDone = true;
                ShowWindow(h, SW_HIDE);
                return 0;
            }
            DestroyWindow(h);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

HWND MakeButton(int id, const wchar_t* text) {
    HWND b = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 10, 10, g_wnd,
                             (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(b, WM_SETFONT, (WPARAM)g_font, FALSE);
    SetWindowSubclass(b, ButtonProc, 0, 0);
    return b;
}

// --- command line -------------------------------------------------------------------------------------------------
struct Args {
    std::vector<Op> ops;
    std::wstring manifest;
    bool silent = false, noStart = false, bad = false;
};

std::string Ascii(const wchar_t* w) {
    std::string s;
    for (; *w; ++w) s += (*w < 128) ? (char)*w : '?';
    return s;
}

Args ParseArgs() {
    Args a;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        std::wstring arg = argv[i];
        bool hasValue = i + 1 < argc;
        std::vector<int> ids;
        if ((arg == L"--install" || arg == L"--uninstall") && hasValue && ParseIdList(Ascii(argv[++i]), ids)) {
            for (int app : ids) a.ops.push_back({ arg == L"--install" ? OpKind::Install : OpKind::Uninstall, app });
        } else if (arg == L"--update-all") {
            a.ops.push_back({ OpKind::UpdateAll, 0 });
        } else if (arg == L"--manifest" && hasValue) {
            wchar_t full[MAX_PATH];
            a.manifest = GetFullPathNameW(argv[++i], MAX_PATH, full, nullptr) ? full : argv[i];
        } else if (arg == L"--silent") {
            a.silent = true;
        } else if (arg == L"--no-start") {
            a.noStart = true;
        } else {
            a.bad = true;
        }
    }
    if (argv) LocalFree(argv);
    return a;
}

// Download folders of earlier runs (a hub setup still running from one is never older than a day).
void CleanDownloads() {
    std::wstring root = Env().data + L"\\downloads";
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER n{ { now.dwLowDateTime, now.dwHighDateTime } };
    do {
        ULARGE_INTEGER t{ { fd.ftLastWriteTime.dwLowDateTime, fd.ftLastWriteTime.dwHighDateTime } };
        std::wstring name = fd.cFileName;
        if (name.size() != 32 || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n.QuadPart - t.QuadPart < 864000000000ULL) continue;
        std::wstring dir = root + L"\\" + name;
        for (const wchar_t* sub : { L"\\files", L"" }) {
            WIN32_FIND_DATAW inner;
            HANDLE g = FindFirstFileW((dir + sub + L"\\*").c_str(), &inner);
            if (g != INVALID_HANDLE_VALUE) {
                do
                    if (!(inner.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + sub + L"\\" + inner.cFileName).c_str());
                while (FindNextFileW(g, &inner));
                FindClose(g);
            }
            RemoveDirectoryW((dir + sub).c_str());
        }
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_inst = inst;
    Args args = ParseArgs();
    g_silent = args.silent;
    if (args.bad) {
        if (!g_silent)
            MessageBoxW(nullptr,
                        L"KrispyTools.exe [--install <ids>] [--update-all] [--uninstall <ids>]\n\n"
                        L"ids: batteryhub,nowplaying,volumemixer,pomodoro,todo or all",
                        L"Krispy Tools", MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    // One hub at a time: a second start brings the open one forward.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\KrispyTools.KrispyTools");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = krispy::FindApp(kSelf); other && !g_silent) {
            ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        if (mutex) CloseHandle(mutex);
        return 2;
    }
    i18n::Init();
    InitEnvironment(args.manifest, !args.noStart);
    CleanDownloads();

    if (g_silent) {
        Job job;
        std::vector<Op> ops = args.ops;
        if (ops.empty()) ops.push_back({ OpKind::Fetch, 0 });
        bool ok = RunOps(ops, job);
        CloseHandle(mutex);
        return ok ? 0 : 1;
    }

    LoadTheme();
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = krispy::MainClass(kSelf);
    if (!RegisterClassW(&wc)) return 1;
    // The main window of krispy::MainClass(Hub): the other apps find it, and Quit closes it. WS_CLIPCHILDREN: its
    // painting leaves the buttons alone, so they do not flicker.
    g_wnd = CreateWindowExW(0, wc.lpszClassName, L"Krispy Tools",
                            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, nullptr, nullptr, inst, nullptr);
    if (!g_wnd) return 1;
    g_dpi = GetDpiForWindow(g_wnd);
    LoadTheme();
    LoadFonts();
    const wchar_t* labels[kButtons] = { T(L"Install"), L"" };
    for (int i = 0; i < kRows; ++i) {
        g_rows[i].app = kFirstApp + i;
        for (int b = 0; b < kButtons; ++b) g_rows[i].buttons[b] = MakeButton(100 + i * 10 + b, labels[b]);
    }
    g_updateAll = MakeButton(kUpdateAllId, T(L"Update all"));
    g_retry = MakeButton(kRetryId, T(L"Try again"));
    SizeWindow(nullptr);
    LoadIcons();
    Refresh();
    ShowWindow(g_wnd, show == SW_HIDE ? SW_SHOWNORMAL : show);
    krispy::PostAll(krispy::Event::Started, kSelf);
    // Always learn the latest versions first; the command line's work follows in the same run.
    std::vector<Op> ops{ { OpKind::Fetch, 0 } };
    ops.insert(ops.end(), args.ops.begin(), args.ops.end());
    Start(ops);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (g_page < 0 && IsDialogMessageW(g_wnd, &msg)) continue;  // a settings page takes its own keys
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    krispy::PostAll(krispy::Event::Exiting, kSelf);
    CloseHandle(mutex);
    return 0;
}

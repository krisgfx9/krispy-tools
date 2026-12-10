// settings_page.h: an app's settings on one page, applied as they change (no Save button), painted with tray_draw
// in the Windows app theme: cards of rows with (-) value (+) steppers and switches, segmented choices, headings and
// buttons. Pomodoro and To-do use it; each app has at most one such window.
//
// The app gives a Page: build() lays out every control (Add) and, while Painting(), draws it with the helpers
// below; it returns the page's height. act() applies a control that was used. A stepper's (-)/(+) repeats while
// held and the wheel over its row steps it once (act's `fine`). A page taller than the screen's work area (a high
// scale on a small screen) scrolls: the wheel away from the steppers, PgUp / PgDn / Home / End.
#pragma once

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <string>
#include <vector>

#include "tray_draw.h"

namespace settings_page {

using tray_draw::Rgb;

enum Kind { kNone, kMinus, kPlus, kStepRow, kSwitch, kSegment, kButton };
struct Ctl {
    Kind kind;
    int id, sub;
    RECT r;
    bool enabled;
};
struct Theme { Rgb bg, card, border, text, dim, hover, accent, onAccent; };

struct Page {
    const wchar_t* cls = nullptr;  // the window class
    std::wstring title;
    int width = 720;  // in dip
    HINSTANCE inst = nullptr;
    HICON icon = nullptr;
    bool rtl = false;
    int (*build)() = nullptr;                    // lays out (and paints, while Painting()) the page; its height in px
    void (*act)(const Ctl&, bool fine) = nullptr;  // a control was used; `fine`: by the wheel
};

inline const wchar_t* kFace = L"Segoe UI";
inline constexpr UINT_PTR kRepeatTimer = 1;

inline Page g_page;
inline HWND g_wnd = nullptr;
inline int g_dpi = 96;
inline bool g_light = false;
inline Theme g_t;
inline std::vector<Ctl> g_ctls;
inline int g_hot = -1, g_pressed = -1;
inline tray_draw::Image* g_img = nullptr;  // set while painting
inline int g_scroll = 0;   // px of the page scrolled out at the top
inline int g_content = 0;  // the page's height in px, as build() last returned it

inline int Px(int v) { return MulDiv(v, g_dpi, 96); }
inline bool Painting() { return g_img != nullptr; }
inline int Width() { return Px(g_page.width); }

// ---- theme ----

inline bool AppsLight() {
    DWORD v = 1, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD,
                 nullptr, &v, &sz);
    return v != 0;
}
inline Rgb Accent(bool light) {
    BYTE pal[32]{};
    DWORD sz = sizeof(pal);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentPalette", RRF_RT_REG_BINARY,
                     nullptr, pal, &sz) == ERROR_SUCCESS && sz >= 32) {
        int i = light ? 4 : 1;
        return { pal[i * 4], pal[i * 4 + 1], pal[i * 4 + 2] };
    }
    return light ? Rgb{ 0, 95, 184 } : Rgb{ 153, 235, 255 };
}
inline void LoadTheme() {
    g_light = AppsLight();
    if (g_light) g_t = { { 243, 243, 243 }, { 255, 255, 255 }, { 229, 229, 229 }, { 26, 26, 26 }, { 96, 96, 96 }, { 240, 240, 240 }, Accent(true), { 255, 255, 255 } };
    else g_t = { { 32, 32, 32 }, { 43, 43, 43 }, { 58, 58, 58 }, { 240, 240, 240 }, { 160, 160, 160 }, { 52, 52, 52 }, Accent(false), { 0, 0, 0 } };
}

// ---- controls and drawing (drawing does nothing unless Painting()) ----

inline int Add(Kind k, int id, int sub, RECT r, bool enabled = true) {
    g_ctls.push_back({ k, id, sub, r, enabled });
    return (int)g_ctls.size() - 1;
}
inline bool Hot(int i) { return i == g_hot; }

inline void Label(const std::wstring& s, int weight, int px, RECT r, Rgb c, UINT align = DT_LEFT, float a = 1) {
    if (g_img) g_img->Label(s.c_str(), kFace, weight, Px(px), r.left, r.top, r.right - r.left, r.bottom - r.top, c, align, a);
}
inline void Round(RECT r, int rad, Rgb c, float a = 1) {
    if (g_img) g_img->FillRound((float)r.left, (float)r.top, (float)r.right, (float)r.bottom, (float)rad, c, a);
}
inline void Outline(RECT r, int rad, Rgb c, float a = 1) {
    if (g_img) g_img->StrokeRound((float)r.left, (float)r.top, (float)r.right, (float)r.bottom, (float)rad, std::max(1.0f, (float)Px(1)), c, a);
}
inline void Card(RECT r) {
    Round(r, Px(8), g_t.border);
    Round({ r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 }, Px(8) - 1, g_t.card);
}
inline void Divider(RECT card, int y) { Round({ card.left + Px(14), y, card.right - Px(14), y + 1 }, 0, g_t.border); }
inline void Heading(const std::wstring& s, int x, int y, int w) { Label(s, FW_SEMIBOLD, 14, { x, y, x + w, y + Px(22) }, g_t.text); }
inline void Note(const std::wstring& s, RECT r, UINT align = DT_LEFT) { Label(s, FW_NORMAL, 12, r, g_t.dim, align); }

// A round button with a minus or a plus drawn as bars.
inline void SignButton(RECT r, bool plus, bool hot, bool enabled) {
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, s = Px(5), t = std::max(1, Px(1));
    Round(r, (r.bottom - r.top) / 2, hot && enabled ? g_t.hover : g_t.card);
    Outline(r, (r.bottom - r.top) / 2, g_t.border);
    Rgb c = enabled ? g_t.text : g_t.dim;
    float a = enabled ? 1.0f : 0.4f;
    Round({ cx - s, cy - t, cx + s, cy + t }, t, c, a);
    if (plus) Round({ cx - t, cy - s, cx + t, cy + s }, t, c, a);
}

// "label ......... (-) value (+)" as a row of a card; `dot`: a coloured dot before the label.
inline void Stepper(RECT row, int id, const std::wstring& label, const std::wstring& value, bool canMinus, bool canPlus, const Rgb* dot = nullptr) {
    Add(kStepRow, id, 0, row);
    int x = row.left + Px(14);
    if (dot) {
        if (g_img) g_img->FillCircle((float)(x + Px(4)), (float)(row.top + row.bottom) / 2, (float)Px(4), *dot);
        x += Px(16);
    }
    Label(label, FW_NORMAL, 13, { x, row.top, row.right - Px(150), row.bottom }, g_t.text);
    const int b = Px(28), cy = (row.top + row.bottom) / 2;
    RECT plus{ row.right - Px(12) - b, cy - b / 2, row.right - Px(12), cy + b / 2 };
    RECT minus{ plus.left - Px(84) - b, plus.top, plus.left - Px(84), plus.bottom };
    int mi = Add(kMinus, id, 0, minus, canMinus), pi = Add(kPlus, id, 0, plus, canPlus);
    SignButton(minus, false, Hot(mi), canMinus);
    SignButton(plus, true, Hot(pi), canPlus);
    Label(value, FW_SEMIBOLD, 13, { minus.right, row.top, plus.left, row.bottom }, g_t.text, DT_CENTER);
}

// "label ............ (o)" as a row of a card.
inline void Switch(RECT row, int id, const std::wstring& label, bool on, bool enabled = true) {
    int i = Add(kSwitch, id, 0, row, enabled);
    if (Hot(i) && enabled) Round({ row.left + 2, row.top + 2, row.right - 2, row.bottom - 2 }, Px(6), g_t.hover);
    Label(label, FW_NORMAL, 13, { row.left + Px(14), row.top, row.right - Px(70), row.bottom }, g_t.text, DT_LEFT, enabled ? 1.0f : 0.45f);
    const int w = Px(40), h = Px(20), cy = (row.top + row.bottom) / 2;
    RECT t{ row.right - Px(14) - w, cy - h / 2, row.right - Px(14), cy + h / 2 };
    float a = enabled ? 1.0f : 0.45f;
    if (on) Round(t, h / 2, g_t.accent, a);
    else Outline(t, h / 2, g_t.dim, a);
    const float kr = on ? h * 0.32f : h * 0.24f, kx = on ? t.right - h / 2.0f : t.left + h / 2.0f;
    if (g_img) g_img->FillCircle(kx, (float)cy, kr, on ? g_t.onAccent : g_t.dim, a);
}

// Choices side by side; `current` is on (-1: none).
inline void Segments(RECT r, int id, const std::vector<std::wstring>& labels, int current, bool enabled = true) {
    Round(r, Px(6), g_t.border);
    Round({ r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 }, Px(6) - 1, g_t.card);
    const int n = (int)labels.size(), w = (r.right - r.left - Px(4)) / std::max(1, n);
    for (int k = 0; k < n; ++k) {
        RECT s{ r.left + Px(2) + k * w, r.top + Px(2), r.left + Px(2) + (k + 1) * w, r.bottom - Px(2) };
        int i = Add(kSegment, id, k, s, enabled);
        if (k == current) Round(s, Px(5), g_t.accent, enabled ? 1.0f : 0.5f);
        else if (Hot(i) && enabled) Round(s, Px(5), g_t.hover);
        Label(labels[k], k == current ? FW_SEMIBOLD : FW_NORMAL, 12, s, k == current ? g_t.onAccent : g_t.text, DT_CENTER, enabled ? 1.0f : 0.5f);
    }
}

// A label (in a row of a card) with segments at the right.
inline void SegmentRow(RECT row, const std::wstring& label, int segW, int id, const std::vector<std::wstring>& labels, int current, bool enabled = true) {
    Label(label, FW_NORMAL, 13, { row.left + Px(14), row.top, row.right - segW - Px(20), row.bottom }, g_t.text, DT_LEFT, enabled ? 1.0f : 0.45f);
    Segments({ row.right - Px(14) - segW, row.top + Px(6), row.right - Px(14), row.bottom - Px(6) }, id, labels, current, enabled);
}

// A button: filled in the accent colour (`primary`), or a rounded outline that is lit while `on`.
inline void Button(RECT r, int id, int sub, const std::wstring& label, bool primary, bool on = false) {
    int i = Add(kButton, id, sub, r);
    const int rad = primary ? Px(6) : (r.bottom - r.top) / 2;
    if (primary || on) Round(r, rad, g_t.accent, Hot(i) && primary ? 0.85f : 1.0f);
    else {
        Round(r, rad, Hot(i) ? g_t.dim : g_t.border);
        Round({ r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 }, rad - 1, Hot(i) ? g_t.hover : g_t.bg);
    }
    Label(label, primary || on ? FW_SEMIBOLD : FW_NORMAL, primary ? 13 : 12, r, primary || on ? g_t.onAccent : g_t.text, DT_CENTER);
}

// ---- the window ----

inline void Repaint() {
    if (g_wnd) InvalidateRect(g_wnd, nullptr, FALSE);
}
inline bool IsOpen() { return g_wnd != nullptr; }
inline void Close() {
    if (g_wnd) DestroyWindow(g_wnd);
}

inline int Layout() {
    g_ctls.clear();
    g_content = g_page.build ? g_page.build() : 0;
    return g_content;
}

inline int ClientH() {
    RECT c{};
    if (g_wnd) GetClientRect(g_wnd, &c);
    return c.bottom;
}
inline int MaxScroll() { return std::max(0, g_content - ClientH()); }

// `pt` is in client coordinates; the controls are laid out in page coordinates.
inline int HitTest(POINT pt) {
    pt.y += g_scroll;
    for (int pass = 0; pass < 2; ++pass)  // buttons and segments sit inside rows: those first
        for (size_t i = 0; i < g_ctls.size(); ++i) {
            const Ctl& c = g_ctls[i];
            if ((pass == 0) == (c.kind == kStepRow)) continue;
            if (PtInRect(&c.r, pt)) return (int)i;
        }
    return -1;
}

inline void Paint(HDC dc) {
    RECT c;
    GetClientRect(g_wnd, &c);
    if (c.right <= 0 || c.bottom <= 0) return;
    // The whole page is drawn (taller than the window only while it scrolls) and the visible part copied.
    const int H = std::max<int>(c.bottom, g_content);
    tray_draw::Image img(c.right, H);
    img.FillRound(0, 0, (float)c.right, (float)H, 0, g_t.bg);
    g_img = &img;
    Layout();
    g_img = nullptr;
    g_scroll = std::max(0, std::min(g_scroll, std::max(0, std::min(H, g_content) - (int)c.bottom)));
    if (g_content > c.bottom) {  // a thin scroll thumb at the right edge
        const int track = c.bottom - Px(8), thumb = std::max(Px(24), (int)((long long)track * c.bottom / g_content));
        const int top = g_scroll + Px(4) + (int)((long long)(track - thumb) * g_scroll / std::max(1, g_content - (int)c.bottom));
        img.FillRound((float)(c.right - Px(6)), (float)top, (float)(c.right - Px(3)), (float)(top + thumb), (float)Px(2), g_t.dim, 0.6f);
    }
    std::vector<DWORD> px((size_t)c.right * H);
    img.Premultiplied(px.data());
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), c.right, -c.bottom, 1, 32, BI_RGB };
    SetDIBitsToDevice(dc, 0, 0, c.right, c.bottom, 0, 0, 0, c.bottom, px.data() + (size_t)g_scroll * c.right, &bi, DIB_RGB_COLORS);
}

// The window fits the page, but no taller than its monitor's work area (the rest scrolls); it moves up to stay on it.
inline void SizeToContent() {
    RECT r{ 0, 0, Width(), Layout() };
    DWORD style = (DWORD)GetWindowLongW(g_wnd, GWL_STYLE), ex = (DWORD)GetWindowLongW(g_wnd, GWL_EXSTYLE);
    using Fn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    static Fn adjust = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi")));
    if (adjust) adjust(&r, style, FALSE, ex, (UINT)g_dpi);
    else AdjustWindowRectEx(&r, style, FALSE, ex);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), &mi);
    const int workH = mi.rcWork.bottom - mi.rcWork.top, w = r.right - r.left, h = std::min<int>(r.bottom - r.top, workH);
    RECT now;
    GetWindowRect(g_wnd, &now);
    int y = now.top;
    if (y + h > mi.rcWork.bottom) y = mi.rcWork.bottom - h;
    if (y < mi.rcWork.top) y = mi.rcWork.top;
    if (now.right - now.left != w || now.bottom - now.top != h || now.top != y)
        SetWindowPos(g_wnd, nullptr, now.left, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    g_scroll = std::max(0, std::min(g_scroll, MaxScroll()));
}

// Scrolls by `dy` px (kept within the page); the control under the mouse is found again.
inline void ScrollBy(int dy) {
    const int to = std::max(0, std::min(g_scroll + dy, MaxScroll()));
    if (to == g_scroll) return;
    g_scroll = to;
    POINT pt;
    GetCursorPos(&pt);
    ScreenToClient(g_wnd, &pt);
    g_hot = HitTest(pt);
    InvalidateRect(g_wnd, nullptr, FALSE);
}

// After a change (here or elsewhere): lay out again (the page may grow) and redraw.
inline void Changed() {
    if (!g_wnd) return;
    SizeToContent();
    Repaint();
}

inline void Use(const Ctl& c, bool fine) {
    if (!c.enabled || !g_page.act) return;
    g_page.act(c, fine);
    Changed();
}

inline LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            Paint(dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_MOUSEMOVE: {
            int i = HitTest({ (short)LOWORD(lp), (short)HIWORD(lp) });
            if (i != g_hot) { g_hot = i; Repaint(); }
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE: if (g_hot >= 0) { g_hot = -1; Repaint(); } return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && g_hot >= 0 && g_hot < (int)g_ctls.size() && g_ctls[g_hot].kind != kStepRow && g_ctls[g_hot].enabled) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            int i = HitTest({ (short)LOWORD(lp), (short)HIWORD(lp) });
            if (i >= 0 && (g_ctls[i].kind == kMinus || g_ctls[i].kind == kPlus)) {  // steps now, then again while held
                g_pressed = i;
                Ctl c = g_ctls[i];
                Use(c, false);
                SetCapture(h);
                SetTimer(h, kRepeatTimer, 400, nullptr);
            }
            return 0;
        }
        case WM_TIMER:
            if (wp == kRepeatTimer && g_pressed >= 0 && g_pressed < (int)g_ctls.size()) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(h, &pt);
                pt.y += g_scroll;
                Ctl c = g_ctls[g_pressed];
                if (PtInRect(&c.r, pt)) Use(c, false);
                SetTimer(h, kRepeatTimer, 70, nullptr);
            }
            return 0;
        case WM_LBUTTONUP: {
            if (g_pressed >= 0) {
                KillTimer(h, kRepeatTimer);
                ReleaseCapture();
                g_pressed = -1;
                return 0;
            }
            int i = HitTest({ (short)LOWORD(lp), (short)HIWORD(lp) });
            if (i >= 0 && g_ctls[i].kind != kStepRow) { Ctl c = g_ctls[i]; Use(c, false); }
            return 0;
        }
        case WM_MOUSEWHEEL: {  // over a stepper's row: one up or down; elsewhere it scrolls a page taller than the window
            POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(h, &pt);
            int i = HitTest(pt);
            if (!(i >= 0 && (g_ctls[i].kind == kStepRow || g_ctls[i].kind == kMinus || g_ctls[i].kind == kPlus))) {
                ScrollBy(-GET_WHEEL_DELTA_WPARAM(wp) * Px(60) / WHEEL_DELTA);
                return 0;
            }
            {
                Ctl c = g_ctls[i];
                c.kind = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? kPlus : kMinus;
                // only as far as the buttons allow
                for (const Ctl& o : g_ctls)
                    if (o.kind == c.kind && o.id == c.id) c.enabled = o.enabled;
                Use(c, true);
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE || wp == VK_RETURN) DestroyWindow(h);
            else if (wp == VK_PRIOR || wp == VK_NEXT) ScrollBy((wp == VK_NEXT ? 1 : -1) * std::max(Px(40), ClientH() - Px(60)));
            else if (wp == VK_HOME || wp == VK_END) ScrollBy(wp == VK_END ? g_content : -g_content);
            return 0;
        case WM_SETTINGCHANGE:
            if (lp && !lstrcmpW((LPCWSTR)lp, L"ImmersiveColorSet")) {
                LoadTheme();
                BOOL dark = !g_light;
                DwmSetWindowAttribute(h, 20, &dark, sizeof(dark));
                Repaint();
            }
            return 0;
        case WM_DPICHANGED: {
            g_dpi = HIWORD(wp);
            RECT* r = reinterpret_cast<RECT*>(lp);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            SizeToContent();
            Repaint();
            return 0;
        }
        case WM_DESTROY:
            g_wnd = nullptr;
            g_ctls.clear();
            g_ctls.shrink_to_fit();
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

inline int MonitorDpi(HMONITOR mon) {
    using Fn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static Fn fn = shcore ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(shcore, "GetDpiForMonitor"))) : nullptr;
    UINT dx = 96, dy = 96;
    if (!fn || FAILED(fn(mon, 0, &dx, &dy)) || !dx) dx = 96;
    return (int)dx;
}

// Opens the page (or brings it forward), centred on the screen with the mouse.
inline void Open(const Page& page) {
    if (g_wnd) { ShowWindow(g_wnd, SW_RESTORE); SetForegroundWindow(g_wnd); return; }
    g_page = page;
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = Proc;
        wc.hInstance = page.inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = page.icon;
        wc.lpszClassName = page.cls;
        registered = RegisterClassExW(&wc) != 0;
    }
    POINT at;
    GetCursorPos(&at);
    HMONITOR mon = MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    g_dpi = MonitorDpi(mon);
    LoadTheme();
    g_hot = g_pressed = -1;
    g_scroll = 0;
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    g_wnd = CreateWindowExW(page.rtl ? WS_EX_LAYOUTRTL : 0, page.cls, page.title.c_str(), style, mi.rcWork.left, mi.rcWork.top, 100, 100, nullptr,
                            nullptr, page.inst, nullptr);
    if (!g_wnd) return;
    BOOL dark = !g_light;
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    SizeToContent();
    RECT wr;
    GetWindowRect(g_wnd, &wr);
    const int w = wr.right - wr.left, h = wr.bottom - wr.top;
    const RECT& work = mi.rcWork;
    SetWindowPos(g_wnd, nullptr, work.left + (work.right - work.left - w) / 2, work.top + std::max(0L, (work.bottom - work.top - h) / 2), 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(g_wnd, SW_SHOW);
    SetForegroundWindow(g_wnd);
}

}  // namespace settings_page

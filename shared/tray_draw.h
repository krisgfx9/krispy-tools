#pragma once
// Drawing tray icons by hand: a square of straight-alpha pixels, smooth (4x4 supersampled) rounded rectangles and
// circles, text and Segoe Fluent Icons glyphs fitted into a box, and the result as an HICON or premultiplied pixels
// for a layered window (the taskbar widgets). GDI only, header-only. Used by Pomodoro and To-do.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace tray_draw {

struct Rgb { BYTE r, g, b; };

struct Image {
    int w, h;
    std::vector<float> a, r, g, b;  // straight alpha 0..1, colour 0..255
    explicit Image(int size) : Image(size, size) {}
    Image(int width, int height)
        : w(width), h(height), a((size_t)width * height), r((size_t)width * height), g((size_t)width * height), b((size_t)width * height) {}

    // Source-over with coverage `cov` (0..1).
    void Put(int x, int y, Rgb c, float cov) {
        if (x < 0 || y < 0 || x >= w || y >= h || cov <= 0) return;
        int i = y * w + x;
        float sa = std::min(cov, 1.0f), da = a[i], oa = sa + da * (1 - sa);
        if (oa <= 0) return;
        r[i] = (c.r * sa + r[i] * da * (1 - sa)) / oa;
        g[i] = (c.g * sa + g[i] * da * (1 - sa)) / oa;
        b[i] = (c.b * sa + b[i] * da * (1 - sa)) / oa;
        a[i] = oa;
    }
    // Takes alpha away (a ring cut around a badge).
    void Erase(int x, int y, float cov) {
        if (x < 0 || y < 0 || x >= w || y >= h || cov <= 0) return;
        a[y * w + x] *= 1 - std::min(cov, 1.0f);
    }

    // `inside(px, py)` sampled 4x4 per pixel; only pixels in the box [x0, x1) x [y0, y1) are looked at (all by default).
    template <class Inside>
    void Shape(Rgb c, float alpha, Inside inside, bool erase = false, float bx0 = -1e9f, float by0 = -1e9f, float bx1 = 1e9f, float by1 = 1e9f) {
        const int ys = std::max(0, (int)std::floor(by0)), ye = std::min(h, (int)std::ceil(by1) + 1);
        const int xs = std::max(0, (int)std::floor(bx0)), xe = std::min(w, (int)std::ceil(bx1) + 1);
        for (int y = ys; y < ye; ++y)
            for (int x = xs; x < xe; ++x) {
                int hits = 0;
                for (int sy = 0; sy < 4; ++sy)
                    for (int sx = 0; sx < 4; ++sx) hits += inside(x + (sx + 0.5f) / 4, y + (sy + 0.5f) / 4) ? 1 : 0;
                if (!hits) continue;
                if (erase) Erase(x, y, hits / 16.0f * alpha);
                else Put(x, y, c, hits / 16.0f * alpha);
            }
    }

    // Signed distance to a rounded rectangle, negative inside.
    static float RoundDist(float px, float py, float x0, float y0, float x1, float y1, float rad) {
        float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2 - rad, hy = (y1 - y0) / 2 - rad;
        float qx = std::fabs(px - cx) - hx, qy = std::fabs(py - cy) - hy;
        float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
        return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rad;
    }
    void FillRound(float x0, float y0, float x1, float y1, float rad, Rgb c, float alpha = 1) {
        Shape(c, alpha, [&](float px, float py) { return RoundDist(px, py, x0, y0, x1, y1, rad) <= 0; }, false, x0, y0, x1, y1);
    }
    void StrokeRound(float x0, float y0, float x1, float y1, float rad, float sw, Rgb c, float alpha = 1) {
        Shape(c, alpha, [&](float px, float py) {
            float d = RoundDist(px, py, x0 + sw / 2, y0 + sw / 2, x1 - sw / 2, y1 - sw / 2, std::max(0.0f, rad - sw / 2));
            return std::fabs(d) <= sw / 2;
        }, false, x0, y0, x1, y1);
    }
    void FillCircle(float cx, float cy, float rad, Rgb c, float alpha = 1) {
        Shape(c, alpha, [&](float px, float py) { return (px - cx) * (px - cx) + (py - cy) * (py - cy) <= rad * rad; }, false,
              cx - rad, cy - rad, cx + rad, cy + rad);
    }
    // A ring of width `t` round (cx, cy), drawn clockwise from 12 o'clock over `part` (0..1) of the circle.
    void Arc(float cx, float cy, float rad, float t, float part, Rgb c, float alpha = 1) {
        if (part <= 0) return;
        const float full = 6.2831853f;
        Shape(c, alpha, [&](float px, float py) {
            float dx = px - cx, dy = py - cy, d = std::sqrt(dx * dx + dy * dy);
            if (d > rad || d < rad - t) return false;
            if (part >= 1) return true;
            float ang = std::atan2(dx, -dy);  // 0 at the top, clockwise
            if (ang < 0) ang += full;
            return ang <= part * full;
        }, false, cx - rad, cy - rad, cx + rad, cy + rad);
    }
    void EraseCircle(float cx, float cy, float rad) {
        Shape({}, 1, [&](float px, float py) { return (px - cx) * (px - cx) + (py - cy) * (py - cy) <= rad * rad; }, true,
              cx - rad, cy - rad, cx + rad, cy + rad);
    }

    // `text` in `face` at the largest size whose ink fits the box, centred in it.
    void Text(const wchar_t* text, const wchar_t* face, int weight, float bx, float by, float bw, float bh, Rgb c, float alpha = 1) {
        const int n = lstrlenW(text);
        if (!n || bw < 1 || bh < 1) return;
        const int W = (int)(bw * 3) + 8, H = (int)(bh * 3) + 8;
        HDC dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bi{};
        bi.bmiHeader = { sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB };
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old = SelectObject(dc, bmp);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        auto* p = static_cast<DWORD*>(bits);
        int x0 = 0, y0 = 0, x1 = -1, y1 = -1;
        for (int fh = (int)(bh * 2); fh >= 5; --fh) {
            HFONT f = CreateFontW(-fh, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
            HGDIOBJ of = SelectObject(dc, f);
            memset(bits, 0, (size_t)W * H * 4);
            TextOutW(dc, 2, 0, text, n);
            GdiFlush();
            SelectObject(dc, of);
            DeleteObject(f);
            x0 = W, y0 = H, x1 = -1, y1 = -1;
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x)
                    if (p[y * W + x] & 0xFF) x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
            if (x1 < 0) break;
            if (x1 - x0 + 1 <= bw && y1 - y0 + 1 <= bh) break;
        }
        if (x1 >= 0) {
            int gw = x1 - x0 + 1, gh = y1 - y0 + 1;
            int ox = (int)std::lround(bx + (bw - gw) / 2), oy = (int)std::lround(by + (bh - gh) / 2);
            for (int y = 0; y < gh; ++y)
                for (int x = 0; x < gw; ++x) Put(ox + x, oy + y, c, (p[(y0 + y) * W + x0 + x] & 0xFF) / 255.0f * alpha);
        }
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
    }

    // A font of `px` pixels (cell height), for Label() and Measure().
    static HFONT Font(const wchar_t* face, int weight, int px) {
        return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                           DEFAULT_PITCH, face);
    }
    // The width of `text` in that font.
    static int Measure(const wchar_t* text, const wchar_t* face, int weight, int px) {
        HDC dc = CreateCompatibleDC(nullptr);
        HFONT f = Font(face, weight, px);
        HGDIOBJ of = SelectObject(dc, f);
        SIZE sz{};
        GetTextExtentPoint32W(dc, text, lstrlenW(text), &sz);
        SelectObject(dc, of);
        DeleteObject(f);
        DeleteDC(dc);
        return sz.cx;
    }
    // `text` at a fixed size, laid out in the box like DrawText (DT_LEFT / DT_CENTER / DT_RIGHT, vertically centred,
    // cut with an ellipsis when too long): unlike Text(), the size does not depend on the ink, so a countdown keeps
    // its place from one second to the next.
    void Label(const wchar_t* text, const wchar_t* face, int weight, int px, int bx, int by, int bw, int bh, Rgb c, UINT align = DT_LEFT,
               float alpha = 1) {
        if (!*text || bw < 1 || bh < 1) return;
        HDC dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bi{};
        bi.bmiHeader = { sizeof(BITMAPINFOHEADER), bw, -bh, 1, 32, BI_RGB };
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old = SelectObject(dc, bmp);
        HFONT f = Font(face, weight, px);
        HGDIOBJ of = SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT rc{ 0, 0, bw, bh };
        DrawTextW(dc, text, -1, &rc, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        GdiFlush();
        auto* p = static_cast<DWORD*>(bits);
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x) {
                DWORD v = p[y * bw + x];
                int m = std::max({ (int)(v & 0xFF), (int)((v >> 8) & 0xFF), (int)((v >> 16) & 0xFF) });
                if (m) Put(bx + x, by + y, c, m / 255.0f * alpha);
            }
        SelectObject(dc, of);
        DeleteObject(f);
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
    }

    // Premultiplied BGRA, top row first, as UpdateLayeredWindow wants it.
    void Premultiplied(DWORD* out) const {
        for (int i = 0; i < w * h; ++i) {
            auto ch = [](float v) { return (DWORD)std::clamp((int)std::lround(v), 0, 255); };
            float al = a[i];
            out[i] = (ch(al * 255) << 24) | (ch(r[i] * al) << 16) | (ch(g[i] * al) << 8) | ch(b[i] * al);
        }
    }

    HICON ToIcon() const {
        BITMAPINFO bi{};
        bi.bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB };
        void* bits = nullptr;
        HDC dc = GetDC(nullptr);
        HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, dc);
        auto* p = static_cast<DWORD*>(bits);
        for (int i = 0; i < w * h; ++i) {
            auto ch = [](float v) { return (DWORD)std::clamp((int)std::lround(v), 0, 255); };
            p[i] = (ch(a[i] * 255) << 24) | (ch(r[i]) << 16) | (ch(g[i]) << 8) | ch(b[i]);
        }
        HBITMAP mask = CreateBitmap(w, h, 1, 1, nullptr);
        HDC mdc = CreateCompatibleDC(nullptr);
        HGDIOBJ o = SelectObject(mdc, mask);
        PatBlt(mdc, 0, 0, w, h, BLACKNESS);
        SelectObject(mdc, o);
        DeleteDC(mdc);
        ICONINFO ii{ TRUE, 0, 0, mask, color };
        HICON icon = CreateIconIndirect(&ii);
        DeleteObject(mask);
        DeleteObject(color);
        return icon;
    }
};

// Segoe Fluent Icons on Windows 11, Segoe MDL2 Assets on Windows 10.
inline const wchar_t* IconFace() {
    static const wchar_t* face = [] {
        HDC dc = CreateCompatibleDC(nullptr);
        HFONT probe = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe Fluent Icons");
        HGDIOBJ old = SelectObject(dc, probe);
        wchar_t actual[LF_FACESIZE] = {};
        GetTextFaceW(dc, LF_FACESIZE, actual);
        SelectObject(dc, old);
        DeleteObject(probe);
        DeleteDC(dc);
        return _wcsicmp(actual, L"Segoe Fluent Icons") == 0 ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    }();
    return face;
}

}  // namespace tray_draw

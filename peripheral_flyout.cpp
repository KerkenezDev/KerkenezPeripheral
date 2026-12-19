#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "peripheral_flyout.h"
#include "peripheral_cli_installer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>
#include <algorithm>
#include <string>
#include <vector>

#ifdef DrawText
#undef DrawText
#endif

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")

#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#endif

#ifndef GET_WHEEL_DELTA_WPARAM
#define GET_WHEEL_DELTA_WPARAM(wp) ((short)HIWORD(wp))
#endif

#ifndef WM_APP_FLYOUT_REFRESH
#define WM_APP_FLYOUT_REFRESH  (WM_APP + 20)
#define WM_APP_FLYOUT_CLI_DONE (WM_APP + 21)
#endif

static const UINT_PTR TIMER_ANIM_ID = 101;
static const int FLYOUT_DIP_W = 368;
static const int FLYOUT_DIP_H = 492;
static const int TEXT_SUPERSAMPLE = 2;

// ===== Color & Theme (Windhawk TintedGlass, matching KerkenezVault/KerkenezMusic) =====

struct Rgba8 {
    BYTE r, g, b, a;
    static Rgba8 Rgba(BYTE r_, BYTE g_, BYTE b_, BYTE a_) { return { r_, g_, b_, a_ }; }
    static Rgba8 Rgb(BYTE r_, BYTE g_, BYTE b_) { return { r_, g_, b_, 255 }; }
    Rgba8 WithAlpha(BYTE a_) const { return { r, g, b, a_ }; }
    float Luminance() const { return (0.2126f * r + 0.7152f * g + 0.0722f * b) / 255.0f; }
    Rgba8 Lerp(Rgba8 o, float t) const {
        t = (t < 0.0f) ? 0.0f : (t > 1.0f ? 1.0f : t);
        auto ch = [&](BYTE a_, BYTE b_) -> BYTE { return (BYTE)lroundf(a_ + (b_ - a_) * t); };
        return { ch(r, o.r), ch(g, o.g), ch(b, o.b), ch(a, o.a) };
    }
    COLORREF ToColorRef() const { return RGB(r, g, b); }
};

struct TrayRect {
    int x, y, w, h;
    int Right() const { return x + w; }
    int Bottom() const { return y + h; }
    bool Contains(int px, int py) const {
        return w > 0 && h > 0 && px >= x && px < x + w && py >= y && py < y + h;
    }
};

struct FlyoutTheme {
    bool isLight;
    bool enableTransparency;
    DWORD acrylicGradientAbgr;
    Rgba8 bgBase;
    Rgba8 cardBg;
    Rgba8 drawerBg;
    Rgba8 rowHover;
    Rgba8 segmentTrack;
    Rgba8 segmentSelectedBorder;
    Rgba8 divider;
    Rgba8 switchOffBg;
    Rgba8 switchOffBorder;
    Rgba8 switchKnob;
    Rgba8 scrollbarThumb;
    Rgba8 accent;
    Rgba8 glassBtnTint;
    BYTE glassBtnEdgeAlpha;
    BYTE glassBtnCenterAlpha;
    BYTE glassBtnHoverEdgeAlpha;
    BYTE glassBtnHoverCenterAlpha;
    Rgba8 glassBtnBorder;
    Rgba8 dangerTint;
    Rgba8 dangerHoverBg;
    Rgba8 dangerText;
    Rgba8 topSheen;
    Rgba8 textPrimary;
    Rgba8 textSecondary;
    Rgba8 textMuted;
    Rgba8 statusGood;
    Rgba8 statusWarn;
    Rgba8 statusAlert;
    COLORREF dwmBorderRef;
};

static bool ReadHkcuDword(const WCHAR* subKey, const WCHAR* valueName, DWORD* outVal) {
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) return false;
    DWORD type = 0, size = sizeof(DWORD), val = 0;
    LSTATUS st = RegQueryValueExW(hKey, valueName, NULL, &type, (LPBYTE)&val, &size);
    RegCloseKey(hKey);
    if (st == ERROR_SUCCESS && type == REG_DWORD) {
        *outVal = val;
        return true;
    }
    return false;
}

static FlyoutTheme ResolveTheme() {
    DWORD val = 0;
    bool isLight = false;
    if (ReadHkcuDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme", &val)) {
        isLight = (val != 0);
    } else if (ReadHkcuDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", &val)) {
        isLight = (val != 0);
    }

    bool enableTransp = true;
    if (ReadHkcuDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"EnableTransparency", &val)) {
        enableTransp = (val != 0);
    }

    bool hasAccent = false;
    Rgba8 rawAccent = Rgba8::Rgb(118, 168, 255);
    if (ReadHkcuDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", &val)) {
        rawAccent = Rgba8::Rgb((BYTE)(val & 0xFF), (BYTE)((val >> 8) & 0xFF), (BYTE)((val >> 16) & 0xFF));
        hasAccent = true;
    }

    FlyoutTheme t = {};
    t.isLight = isLight;
    t.enableTransparency = enableTransp;

    if (isLight) {
        Rgba8 acc = hasAccent ? rawAccent : Rgba8::Rgb(0, 95, 184);
        if (acc.Luminance() > 0.42f) acc = acc.Lerp(Rgba8::Rgb(0, 40, 92), 0.38f);
        t.acrylicGradientAbgr = 0xB0FCF9F8;
        t.bgBase = Rgba8::Rgba(246, 246, 248, 255);
        t.cardBg = Rgba8::Rgba(255, 255, 255, 130);
        t.drawerBg = Rgba8::Rgba(250, 250, 252, enableTransp ? 232 : 255);
        t.rowHover = Rgba8::Rgba(0, 0, 0, 12);
        t.segmentTrack = Rgba8::Rgba(0, 0, 0, 14);
        t.segmentSelectedBorder = Rgba8::Rgba(0, 0, 0, 32);
        t.divider = Rgba8::Rgba(0, 0, 0, 20);
        t.switchOffBg = Rgba8::Rgba(0, 0, 0, 22);
        t.switchOffBorder = Rgba8::Rgba(0, 0, 0, 56);
        t.switchKnob = Rgba8::Rgb(255, 255, 255);
        t.scrollbarThumb = Rgba8::Rgba(0, 0, 0, 68);
        t.accent = acc;
        t.glassBtnTint = acc.Lerp(Rgba8::Rgb(255, 255, 255), 0.14f);
        t.glassBtnEdgeAlpha = 26;
        t.glassBtnCenterAlpha = 62;
        t.glassBtnHoverEdgeAlpha = 40;
        t.glassBtnHoverCenterAlpha = 86;
        t.glassBtnBorder = acc.WithAlpha(92);
        t.dangerTint = Rgba8::Rgb(216, 52, 62);
        t.dangerHoverBg = Rgba8::Rgba(196, 43, 28, 30);
        t.dangerText = Rgba8::Rgb(184, 38, 28);
        t.topSheen = Rgba8::Rgba(255, 255, 255, 150);
        t.textPrimary = Rgba8::Rgb(24, 26, 34);
        t.textSecondary = Rgba8::Rgb(84, 91, 107);
        t.textMuted = Rgba8::Rgb(116, 123, 140);
        t.statusGood = Rgba8::Rgb(16, 148, 86);
        t.statusWarn = Rgba8::Rgb(198, 128, 0);
        t.statusAlert = Rgba8::Rgb(216, 52, 62);
        t.dwmBorderRef = RGB(212, 212, 218);
    } else {
        Rgba8 acc = hasAccent ? rawAccent : Rgba8::Rgb(118, 168, 255);
        if (acc.Luminance() < 0.42f) acc = acc.Lerp(Rgba8::Rgb(166, 217, 255), 0.45f);
        t.acrylicGradientAbgr = 0x80000000;
        t.bgBase = Rgba8::Rgba(14, 14, 16, 255);
        t.cardBg = Rgba8::Rgba(255, 255, 255, 12);
        t.drawerBg = Rgba8::Rgba(12, 12, 15, enableTransp ? 218 : 255);
        t.rowHover = Rgba8::Rgba(255, 255, 255, 20);
        t.segmentTrack = Rgba8::Rgba(0, 0, 0, 72);
        t.segmentSelectedBorder = Rgba8::Rgba(255, 255, 255, 44);
        t.divider = Rgba8::Rgba(255, 255, 255, 26);
        t.switchOffBg = Rgba8::Rgba(255, 255, 255, 20);
        t.switchOffBorder = Rgba8::Rgba(255, 255, 255, 62);
        t.switchKnob = Rgba8::Rgb(243, 245, 250);
        t.scrollbarThumb = Rgba8::Rgba(255, 255, 255, 72);
        t.accent = acc;
        t.glassBtnTint = acc.Lerp(Rgba8::Rgb(160, 176, 205), 0.18f);
        t.glassBtnEdgeAlpha = 34;
        t.glassBtnCenterAlpha = 74;
        t.glassBtnHoverEdgeAlpha = 52;
        t.glassBtnHoverCenterAlpha = 104;
        t.glassBtnBorder = acc.WithAlpha(96);
        t.dangerTint = Rgba8::Rgb(235, 78, 88);
        t.dangerHoverBg = Rgba8::Rgba(235, 78, 88, 44);
        t.dangerText = Rgba8::Rgb(255, 140, 146);
        t.topSheen = Rgba8::Rgba(255, 255, 255, 26);
        t.textPrimary = Rgba8::Rgb(243, 245, 250);
        t.textSecondary = Rgba8::Rgb(178, 184, 200);
        t.textMuted = Rgba8::Rgb(133, 140, 160);
        t.statusGood = Rgba8::Rgb(62, 204, 138);
        t.statusWarn = Rgba8::Rgb(255, 192, 48);
        t.statusAlert = Rgba8::Rgb(235, 78, 88);
        t.dwmBorderRef = RGB(42, 42, 46);
    }
    return t;
}

// ===== DIB Surface & 2x Supersampled GDI Text Renderer (Zero gdiplus.dll) =====

struct DibSurface {
    HDC dc = NULL;
    HBITMAP bmp = NULL;
    HBITMAP oldBmp = NULL;
    DWORD* bits = NULL;
    int w = 0;
    int h = 0;

    bool Create(HDC refDc, int width, int height) {
        Destroy();
        w = (width < 1) ? 1 : width;
        h = (height < 1) ? 1 : height;
        BITMAPINFO bmi = {};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        dc = CreateCompatibleDC(refDc);
        if (!dc) return false;
        void* pBits = NULL;
        bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &pBits, NULL, 0);
        if (!bmp || !pBits) {
            DeleteDC(dc);
            dc = NULL;
            return false;
        }
        bits = (DWORD*)pBits;
        oldBmp = (HBITMAP)SelectObject(dc, bmp);
        return true;
    }

    void Destroy() {
        if (dc && oldBmp) SelectObject(dc, oldBmp);
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);
        dc = NULL; bmp = NULL; oldBmp = NULL; bits = NULL; w = 0; h = 0;
    }
};

static inline float ClampF(float v, float lo, float hi) {
    return (v < lo) ? lo : (v > hi ? hi : v);
}

static inline int ClampI(int v, int lo, int hi) {
    return (v < lo) ? lo : (v > hi ? hi : v);
}

static inline DWORD PackPremul(BYTE r, BYTE g, BYTE b, BYTE a) {
    if (a == 255) return (255u << 24) | ((DWORD)r << 16) | ((DWORD)g << 8) | b;
    float af = a / 255.0f;
    DWORD pr = (DWORD)lroundf(r * af);
    DWORD pg = (DWORD)lroundf(g * af);
    DWORD pb = (DWORD)lroundf(b * af);
    return ((DWORD)a << 24) | (pr << 16) | (pg << 8) | pb;
}

static inline DWORD BlendPremul(DWORD dst, Rgba8 src, float cov) {
    float sa = (src.a / 255.0f) * cov;
    if (sa <= 0.001f) return dst;
    float inv = 1.0f - sa;
    float da = ((dst >> 24) & 0xFF) / 255.0f;
    float dr = (float)((dst >> 16) & 0xFF);
    float dg = (float)((dst >> 8) & 0xFF);
    float db = (float)(dst & 0xFF);
    DWORD outA = (DWORD)lroundf(ClampF(sa + da * inv, 0.0f, 1.0f) * 255.0f);
    DWORD outR = (DWORD)lroundf(ClampF(src.r * sa + dr * inv, 0.0f, 255.0f));
    DWORD outG = (DWORD)lroundf(ClampF(src.g * sa + dg * inv, 0.0f, 255.0f));
    DWORD outB = (DWORD)lroundf(ClampF(src.b * sa + db * inv, 0.0f, 255.0f));
    return (outA << 24) | (outR << 16) | (outG << 8) | outB;
}

class FrostedCanvas {
public:
    DibSurface main;
    DibSurface scratch;
    bool hasClip = false;
    TrayRect clip = {0, 0, 0, 0};

    bool Ensure(HDC refDc, int w, int h) {
        if (main.w != w || main.h != h) {
            if (!main.Create(refDc, w, h)) return false;
        }
        int reqScrW = (w * TEXT_SUPERSAMPLE < 768) ? 768 : w * TEXT_SUPERSAMPLE;
        if (scratch.w < reqScrW || scratch.h < 128) {
            if (!scratch.Create(refDc, reqScrW, 128)) return false;
        }
        return true;
    }

    void Destroy() {
        main.Destroy();
        scratch.Destroy();
    }

    void SetClip(TrayRect r) { hasClip = true; clip = r; }
    void ClearClip() { hasClip = false; }

    void ClipBounds(int x0, int y0, int x1, int y1, int* ox0, int* oy0, int* ox1, int* oy1) const {
        int cx0 = (x0 < 0) ? 0 : x0;
        int cy0 = (y0 < 0) ? 0 : y0;
        int cx1 = (x1 > main.w) ? main.w : x1;
        int cy1 = (y1 > main.h) ? main.h : y1;
        if (hasClip) {
            if (cx0 < clip.x) cx0 = clip.x;
            if (cy0 < clip.y) cy0 = clip.y;
            if (cx1 > clip.Right()) cx1 = clip.Right();
            if (cy1 > clip.Bottom()) cy1 = clip.Bottom();
        }
        *ox0 = cx0; *oy0 = cy0; *ox1 = cx1; *oy1 = cy1;
    }

    void ClearFrosted(Rgba8 bg, bool acrylicActive) {
        DWORD px = acrylicActive ? 0x00000000u : PackPremul(bg.r, bg.g, bg.b, 255);
        int total = main.w * main.h;
        std::fill(main.bits, main.bits + total, px);
    }

    void FillRect(TrayRect r, Rgba8 color) {
        if (color.a == 0) return;
        int x0, y0, x1, y1;
        ClipBounds(r.x, r.y, r.Right(), r.Bottom(), &x0, &y0, &x1, &y1);
        for (int y = y0; y < y1; y++) {
            DWORD* row = main.bits + y * main.w;
            for (int x = x0; x < x1; x++) row[x] = BlendPremul(row[x], color, 1.0f);
        }
    }

    void DrawHLine(int lx, int rx, int y, Rgba8 color) {
        FillRect({ lx, y, rx - lx, 1 }, color);
    }

    void DrawVLine(int x, int ty, int by, Rgba8 color) {
        FillRect({ x, ty, 1, by - ty }, color);
    }

    void FillRoundedRect(TrayRect rect, float radius, Rgba8 color) {
        if (rect.w <= 0 || rect.h <= 0 || color.a == 0) return;
        int x0, y0, x1, y1;
        ClipBounds(rect.x - 1, rect.y - 1, rect.Right() + 1, rect.Bottom() + 1, &x0, &y0, &x1, &y1);
        float hw = rect.w * 0.5f, hh = rect.h * 0.5f;
        float cx = rect.x + hw, cy = rect.y + hh;
        float r = ClampF(radius, 0.5f, (hw < hh ? hw : hh));
        float bx = hw - r, by = hh - r;
        for (int py = y0; py < y1; py++) {
            float dy = fabsf(py + 0.5f - cy) - by;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float dx = fabsf(px + 0.5f - cx) - bx;
                float ox = dx > 0.0f ? dx : 0.0f;
                float oy = dy > 0.0f ? dy : 0.0f;
                float sdf = sqrtf(ox * ox + oy * oy) + (dx > dy ? (dx < 0.0f ? dx : 0.0f) : (dy < 0.0f ? dy : 0.0f)) - r;
                float cov = ClampF(0.5f - sdf, 0.0f, 1.0f);
                if (cov > 0.002f) row[px] = BlendPremul(row[px], color, cov);
            }
        }
    }

    void StrokeRoundedRect(TrayRect rect, float radius, float strokeW, Rgba8 color) {
        if (rect.w <= 0 || rect.h <= 0 || color.a == 0) return;
        int x0, y0, x1, y1;
        ClipBounds(rect.x - 1, rect.y - 1, rect.Right() + 1, rect.Bottom() + 1, &x0, &y0, &x1, &y1);
        float hw = rect.w * 0.5f, hh = rect.h * 0.5f;
        float cx = rect.x + hw, cy = rect.y + hh;
        float r = ClampF(radius, 0.5f, (hw < hh ? hw : hh));
        float bx = hw - r, by = hh - r;
        float halfS = (strokeW < 0.5f ? 0.5f : strokeW) * 0.5f;
        for (int py = y0; py < y1; py++) {
            float dy = fabsf(py + 0.5f - cy) - by;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float dx = fabsf(px + 0.5f - cx) - bx;
                float ox = dx > 0.0f ? dx : 0.0f;
                float oy = dy > 0.0f ? dy : 0.0f;
                float sdf = sqrtf(ox * ox + oy * oy) + (dx > dy ? (dx < 0.0f ? dx : 0.0f) : (dy < 0.0f ? dy : 0.0f)) - r;
                float cov = ClampF(halfS + 0.5f - fabsf(sdf), 0.0f, 1.0f);
                if (cov > 0.002f) row[px] = BlendPremul(row[px], color, cov);
            }
        }
    }

    void FillGlassPill(TrayRect rect, float radius, Rgba8 tint, BYTE edgeA, BYTE centerA, Rgba8 border, Rgba8 topSheen) {
        if (rect.w <= 0 || rect.h <= 0) return;
        int x0, y0, x1, y1;
        ClipBounds(rect.x - 1, rect.y - 1, rect.Right() + 1, rect.Bottom() + 1, &x0, &y0, &x1, &y1);
        float hw = rect.w * 0.5f, hh = rect.h * 0.5f;
        float cx = rect.x + hw, cy = rect.y + hh;
        float r = ClampF(radius, 0.5f, (hw < hh ? hw : hh));
        float bx = hw - r, by = hh - r;
        float wf = (float)((rect.w < 1) ? 1 : rect.w);
        float hf = (float)((rect.h < 1) ? 1 : rect.h);
        for (int py = y0; py < y1; py++) {
            float dy = fabsf(py + 0.5f - cy) - by;
            float v = ClampF((py + 0.5f - rect.y) / hf, 0.0f, 1.0f);
            float vertLift = (1.0f - v) * (1.0f - v) * 10.0f;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float dx = fabsf(px + 0.5f - cx) - bx;
                float ox = dx > 0.0f ? dx : 0.0f;
                float oy = dy > 0.0f ? dy : 0.0f;
                float sdf = sqrtf(ox * ox + oy * oy) + (dx > dy ? (dx < 0.0f ? dx : 0.0f) : (dy < 0.0f ? dy : 0.0f)) - r;
                float cov = ClampF(0.5f - sdf, 0.0f, 1.0f);
                if (cov > 0.002f) {
                    float u = ClampF((px + 0.5f - rect.x) / wf, 0.0f, 1.0f);
                    float bell = ClampF(1.0f - (2.0f * u - 1.0f) * (2.0f * u - 1.0f), 0.0f, 1.0f);
                    BYTE alpha = (BYTE)lroundf(ClampF(edgeA + (centerA - edgeA) * bell + vertLift, 0.0f, 255.0f));
                    row[px] = BlendPremul(row[px], tint.WithAlpha(alpha), cov);
                }
            }
        }
        StrokeRoundedRect(rect, radius, 1.0f, border);
        if (topSheen.a > 0 && rect.w > 12) {
            int pad = (int)lroundf(radius * 0.6f);
            DrawHLine(rect.x + pad, rect.Right() - pad, rect.y + 1, topSheen);
        }
    }

    void FillCircle(float cx, float cy, float radius, Rgba8 color) {
        if (radius <= 0.0f || color.a == 0) return;
        int x0, y0, x1, y1;
        ClipBounds((int)floorf(cx - radius - 1.0f), (int)floorf(cy - radius - 1.0f),
                   (int)ceilf(cx + radius + 1.0f), (int)ceilf(cy + radius + 1.0f), &x0, &y0, &x1, &y1);
        for (int py = y0; py < y1; py++) {
            float dy = py + 0.5f - cy;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float dx = px + 0.5f - cx;
                float cov = ClampF(radius + 0.5f - sqrtf(dx * dx + dy * dy), 0.0f, 1.0f);
                if (cov > 0.002f) row[px] = BlendPremul(row[px], color, cov);
            }
        }
    }

    void DrawLine(float lx0, float ly0, float lx1, float ly1, float thick, Rgba8 color) {
        if (color.a == 0) return;
        float pad = thick + 1.5f;
        int x0, y0, x1, y1;
        ClipBounds((int)floorf((lx0 < lx1 ? lx0 : lx1) - pad), (int)floorf((ly0 < ly1 ? ly0 : ly1) - pad),
                   (int)ceilf((lx0 > lx1 ? lx0 : lx1) + pad), (int)ceilf((ly0 > ly1 ? ly0 : ly1) + pad),
                   &x0, &y0, &x1, &y1);
        float dx = lx1 - lx0, dy = ly1 - ly0;
        float lenSq = dx * dx + dy * dy;
        float halfT = thick * 0.5f;
        for (int py = y0; py < y1; py++) {
            float cy = py + 0.5f;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float cx = px + 0.5f;
                float t = lenSq > 1e-5f ? ClampF(((cx - lx0) * dx + (cy - ly0) * dy) / lenSq, 0.0f, 1.0f) : 0.0f;
                float nx = lx0 + t * dx - cx, ny = ly0 + t * dy - cy;
                float cov = ClampF(halfT + 0.5f - sqrtf(nx * nx + ny * ny), 0.0f, 1.0f);
                if (cov > 0.002f) row[px] = BlendPremul(row[px], color, cov);
            }
        }
    }

    void DrawCross(float cx, float cy, float halfSize, float thick, Rgba8 color) {
        DrawLine(cx - halfSize, cy - halfSize, cx + halfSize, cy + halfSize, thick, color);
        DrawLine(cx + halfSize, cy - halfSize, cx - halfSize, cy + halfSize, thick, color);
    }

    void DrawToggleSwitch(TrayRect rect, bool isOn, const FlyoutTheme& t) {
        float r = rect.h * 0.5f;
        if (isOn) {
            FillGlassPill(rect, r, t.glassBtnTint, t.glassBtnHoverEdgeAlpha,
                (BYTE)((t.glassBtnHoverCenterAlpha + 40 > 255) ? 255 : t.glassBtnHoverCenterAlpha + 40),
                t.glassBtnBorder, Rgba8::Rgba(0, 0, 0, 0));
        } else {
            FillRoundedRect(rect, r, t.switchOffBg);
            StrokeRoundedRect(rect, r, 1.0f, t.switchOffBorder);
        }
        float knobR = rect.h * 0.5f - 2.6f;
        float knobCx = isOn ? rect.Right() - r : rect.x + r;
        float knobCy = rect.y + r;
        FillCircle(knobCx, knobCy, knobR, isOn ? t.textPrimary : t.switchKnob);
    }

    void DrawRevealHover(TrayRect rect, float radius, float cursorX, float cursorY, bool inside, bool hovered, const FlyoutTheme& t, int dpi) {
        if (!inside || rect.w <= 0 || rect.h <= 0 || !hovered) return;
        Rgba8 baseLift = t.isLight ? Rgba8::Rgba(0, 0, 0, 10) : Rgba8::Rgba(255, 255, 255, 14);
        FillRoundedRect(rect, radius, baseLift);
        float spotR = (float)MulDiv(120, dpi, 96);
        int x0, y0, x1, y1;
        ClipBounds(rect.x - 1, rect.y - 1, rect.Right() + 1, rect.Bottom() + 1, &x0, &y0, &x1, &y1);
        float hw = rect.w * 0.5f, hh = rect.h * 0.5f;
        float cx = rect.x + hw, cy = rect.y + hh;
        float r = ClampF(radius, 0.5f, (hw < hh ? hw : hh));
        float bx = hw - r, by = hh - r;
        float rSq = spotR * spotR;
        Rgba8 glow = t.isLight ? Rgba8::Rgba(0, 0, 0, 24) : Rgba8::Rgba(255, 255, 255, 38);
        for (int py = y0; py < y1; py++) {
            float gdy = py + 0.5f - cursorY;
            float gdy2 = gdy * gdy;
            if (gdy2 >= rSq) continue;
            float dy = fabsf(py + 0.5f - cy) - by;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float gdx = px + 0.5f - cursorX;
                float d2 = gdx * gdx + gdy2;
                if (d2 >= rSq) continue;
                float dx = fabsf(px + 0.5f - cx) - bx;
                float ox = dx > 0.0f ? dx : 0.0f;
                float oy = dy > 0.0f ? dy : 0.0f;
                float sdf = sqrtf(ox * ox + oy * oy) + (dx > dy ? (dx < 0.0f ? dx : 0.0f) : (dy < 0.0f ? dy : 0.0f)) - r;
                float cov = ClampF(0.5f - sdf, 0.0f, 1.0f);
                if (cov > 0.002f) {
                    float tt = 1.0f - sqrtf(d2) / spotR;
                    row[px] = BlendPremul(row[px], glow, cov * tt * sqrtf(tt));
                }
            }
        }
        Rgba8 rim = t.isLight ? Rgba8::Rgba(0, 0, 0, 42) : Rgba8::Rgba(255, 255, 255, 58);
        StrokeRoundedRect(rect, radius, 1.0f, rim);
    }

    void DrawText(const WCHAR* text, HFONT font, Rgba8 color, TrayRect rect, UINT alignFlags = DT_LEFT) {
        if (!text || text[0] == L'\0' || rect.w <= 0 || rect.h <= 0 || color.a == 0) return;
        int len = (int)wcslen(text);
        int maxW = scratch.w / TEXT_SUPERSAMPLE;
        int maxH = scratch.h / TEXT_SUPERSAMPLE;
        int w = (rect.w < maxW) ? rect.w : maxW;
        int h = (rect.h < maxH) ? rect.h : maxH;
        if (w <= 0 || h <= 0) return;

        int sw = w * TEXT_SUPERSAMPLE;
        int sh = h * TEXT_SUPERSAMPLE;
        for (int sy = 0; sy < sh; sy++) {
            memset(scratch.bits + sy * scratch.w, 0, (size_t)sw * sizeof(DWORD));
        }

        RECT rc = { 0, 0, sw, sh };
        HGDIOBJ prev = SelectObject(scratch.dc, font);
        SetBkMode(scratch.dc, TRANSPARENT);
        SetTextColor(scratch.dc, RGB(255, 255, 255));
        UINT flags = alignFlags | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
        ::DrawTextW(scratch.dc, text, len, &rc, flags);
        SelectObject(scratch.dc, prev);

        int dx0, dy0, dx1, dy1;
        ClipBounds(rect.x, rect.y, rect.x + w, rect.y + h, &dx0, &dy0, &dx1, &dy1);
        for (int dy = dy0; dy < dy1; dy++) {
            int sy = dy - rect.y;
            DWORD* sRow0 = scratch.bits + (sy * 2) * scratch.w;
            DWORD* sRow1 = scratch.bits + (sy * 2 + 1) * scratch.w;
            DWORD* dRow = main.bits + dy * main.w;
            for (int dx = dx0; dx < dx1; dx++) {
                int x2 = (dx - rect.x) * 2;
                DWORD g = ((sRow0[x2] >> 8) & 0xFF) + ((sRow0[x2 + 1] >> 8) & 0xFF) +
                          ((sRow1[x2] >> 8) & 0xFF) + ((sRow1[x2 + 1] >> 8) & 0xFF);
                if (g > 0) dRow[dx] = BlendPremul(dRow[dx], color, g / (4.0f * 255.0f));
            }
        }
    }
};

// ===== Fonts =====

struct FontSet {
    HFONT titleLg = NULL;
    HFONT title = NULL;
    HFONT body = NULL;
    HFONT small = NULL;
    HFONT micro = NULL;
    HFONT iconLg = NULL;
    HFONT iconMd = NULL;
    HFONT iconSm = NULL;

    static bool FontFileExists(const WCHAR* fileName) {
        WCHAR winDir[MAX_PATH] = {0};
        GetWindowsDirectoryW(winDir, MAX_PATH);
        WCHAR full[MAX_PATH];
        swprintf_s(full, MAX_PATH, L"%s\\Fonts\\%s", winDir, fileName);
        return GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES;
    }

    static HFONT MakeFont(const WCHAR* face, float dip, int dpi, int weight) {
        int h = -(int)lroundf(dip * ((dpi < 96 ? 96 : dpi) / 96.0f) * TEXT_SUPERSAMPLE);
        if (h > -14) h = -14;
        return CreateFontW(h, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
    }

    void Create(int dpi) {
        Destroy();
        const WCHAR* uiFace = FontFileExists(L"SegUIVar.ttf") ? L"Segoe UI Variable Text" : L"Segoe UI";
        const WCHAR* iconFace = FontFileExists(L"SegoeIcons.ttf") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
        titleLg = MakeFont(uiFace, 16.0f, dpi, FW_SEMIBOLD);
        title   = MakeFont(uiFace, 13.5f, dpi, FW_SEMIBOLD);
        body    = MakeFont(uiFace, 12.0f, dpi, FW_NORMAL);
        small   = MakeFont(uiFace, 11.0f, dpi, FW_NORMAL);
        micro   = MakeFont(uiFace, 9.8f,  dpi, FW_MEDIUM);
        iconLg  = MakeFont(iconFace, 15.0f, dpi, FW_NORMAL);
        iconMd  = MakeFont(iconFace, 13.0f, dpi, FW_NORMAL);
        iconSm  = MakeFont(iconFace, 10.5f, dpi, FW_NORMAL);
    }

    void Destroy() {
        auto del = [](HFONT& f) { if (f) { DeleteObject(f); f = NULL; } };
        del(titleLg); del(title); del(body); del(small); del(micro);
        del(iconLg); del(iconMd); del(iconSm);
    }
};

// ===== Lazy DWM / Acrylic helper (FreeLibrary'd immediately when flyout closes) =====

struct AccentPolicy {
    DWORD AccentState;
    DWORD AccentFlags;
    DWORD GradientColor;
    DWORD AnimationId;
};

struct WindowCompositionAttribData {
    DWORD Attrib;
    PVOID pvData;
    SIZE_T cbData;
};

struct DwmMargins {
    int cxLeftWidth;
    int cxRightWidth;
    int cyTopHeight;
    int cyBottomHeight;
};

typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
typedef HRESULT (WINAPI *PFN_DwmExtendFrameIntoClientArea)(HWND, const DwmMargins*);
typedef BOOL (WINAPI *PFN_SetWindowCompositionAttribute)(HWND, WindowCompositionAttribData*);

// ===== Flyout State & Hit Regions =====

enum FlyoutTab { TAB_DEVICES = 0, TAB_SETTINGS = 1 };

enum HitKind {
    HIT_NONE = 0,
    HIT_HEADER_REFRESH,
    HIT_TAB_DEVICES,
    HIT_TAB_SETTINGS,
    HIT_BOTTOM_CLOSE,

    HIT_CLEAR_DEVICES,
    HIT_HIDDEN_BAR,
    HIT_DEVICE_ROW,
    HIT_DEV_RENAME,
    HIT_DEV_IGNORE,
    HIT_DEV_HIDE,
    HIT_DEV_HIDE_CONFIRM,
    HIT_DEV_HIDE_CANCEL,
    HIT_RENAME_INPUT,
    HIT_RENAME_SAVE,
    HIT_RENAME_RESET,
    HIT_RENAME_CANCEL,

    HIT_CLI_ACTION,
    HIT_INTERVAL_SEG,
    HIT_LOW_MINUS,
    HIT_LOW_PLUS,
    HIT_AUTOSTART_TOGGLE,
    HIT_OPEN_CONFIG,
    HIT_HIDDEN_HEADER,
    HIT_UNHIDE_BTN
};

struct HitRegion {
    HitKind kind;
    TrayRect bounds;
    int index;
    std::wstring devId;
};

struct CliInstallJobResult {
    bool ok;
    WCHAR msg[256];
};

static volatile LONG g_cliInstallRunning = 0;
static CRITICAL_SECTION g_cliResultLock;
static bool g_cliLockInit = false;
static CliInstallJobResult g_lastCliResult = { false, {0} };
static bool g_hasCliResult = false;
static HWND g_activeFlyoutHwnd = NULL;

class FlyoutInstance {
public:
    HWND ownerHwnd = NULL;
    HWND hwnd = NULL;
    HMODULE hDwmapi = NULL;
    FlyoutCallbacks cb = {};
    FlyoutSnapshot snap = {};
    FlyoutTheme theme = {};
    bool acrylicActive = false;
    int dpi = 96;
    int widthPx = 0;
    int heightPx = 0;

    FontSet fonts;
    FrostedCanvas canvas;
    std::vector<HitRegion> hits;

    FlyoutTab activeTab = TAB_DEVICES;
    bool clearArmed = false;

    // Expandable device row state (smooth animation)
    std::wstring expandedDevId;
    float devExpandAnim = 0.0f;
    float devExpandTarget = 0.0f;
    bool renameMode = false;
    bool hideConfirmMode = false;
    std::wstring renameText;

    // Hidden devices dropdown in Settings (collapsed by default)
    bool hiddenExpanded = false;
    float hiddenExpandAnim = 0.0f;
    float hiddenExpandTarget = 0.0f;

    // CLI install state
    CliInstallState cliState = CLI_NOT_INSTALLED;
    WCHAR cliInstalledVer[64] = {0};
    WCHAR cliStatusMsg[256] = {0};
    bool cliStatusIsError = false;

    // Scrolling & animation
    float devicesScrollPx = 0.0f, devicesTargetScrollPx = 0.0f, devicesMaxScrollPx = 0.0f;
    float settingsScrollPx = 0.0f, settingsTargetScrollPx = 0.0f, settingsMaxScrollPx = 0.0f;
    float closeHoverAnim = 0.0f, closeHoverTarget = 0.0f;
    bool animRunning = false;
    DWORD lastAnimTick = 0;

    // Pointer tracking
    HitKind hoverKind = HIT_NONE;
    int hoverIndex = -1;
    std::wstring hoverDevId;
    int pointerX = -1, pointerY = -1;
    bool pointerInside = false;
    bool mouseTracked = false;
    bool closing = false;
    bool exitingApp = false;

    int S(int dip) const { return MulDiv(dip, dpi, 96); }

    void RefreshCliState() {
        cliState = GetCliInstallState(cliInstalledVer, 64);
    }

    void RefreshData() {
        if (cb.getSnapshot) cb.getSnapshot(cb.context, &snap);
        RefreshCliState();
        // If expanded device vanished or became hidden, collapse cleanly
        if (!expandedDevId.empty()) {
            bool stillVisible = false;
            for (int i = 0; i < snap.deviceCount; i++) {
                if (!snap.devices[i].isHidden && wcscmp(snap.devices[i].persistentId, expandedDevId.c_str()) == 0) {
                    stillVisible = true;
                    break;
                }
            }
            if (!stillVisible) {
                expandedDevId.clear();
                devExpandTarget = 0.0f;
                renameMode = false;
                hideConfirmMode = false;
            }
        }
    }

    void ApplyAcrylicFrame() {
        if (!hDwmapi) hDwmapi = LoadLibraryW(L"dwmapi.dll");
        if (!hDwmapi) { acrylicActive = false; return; }

        auto fnSetAttr = (PFN_DwmSetWindowAttribute)GetProcAddress(hDwmapi, "DwmSetWindowAttribute");
        auto fnExtend = (PFN_DwmExtendFrameIntoClientArea)GetProcAddress(hDwmapi, "DwmExtendFrameIntoClientArea");
        HMODULE hUser = GetModuleHandleW(L"user32.dll");
        auto fnSwca = hUser ? (PFN_SetWindowCompositionAttribute)GetProcAddress(hUser, "SetWindowCompositionAttribute") : NULL;

        if (fnSetAttr) {
            int dark = theme.isLight ? 0 : 1;
            int round = 2; // DWMWCP_ROUND
            fnSetAttr(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
            fnSetAttr(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round));
            fnSetAttr(hwnd, 34 /* DWMWA_BORDER_COLOR */, &theme.dwmBorderRef, sizeof(theme.dwmBorderRef));
        }

        if (!theme.enableTransparency) {
            acrylicActive = false;
            return;
        }

        if (fnExtend) {
            DwmMargins m = { -1, -1, -1, -1 };
            fnExtend(hwnd, &m);
        }

        if (fnSwca) {
            AccentPolicy policy = { 4 /* ACCENT_ENABLE_ACRYLICBLURBEHIND */, 0, theme.acrylicGradientAbgr, 0 };
            WindowCompositionAttribData data = { 19 /* WCA_ACCENT_POLICY */, &policy, sizeof(policy) };
            if (fnSwca(hwnd, &data)) {
                acrylicActive = true;
                return;
            }
        }

        if (fnSetAttr) {
            int backdrop = 3; // DWMSBT_TRANSIENTWINDOW
            acrylicActive = SUCCEEDED(fnSetAttr(hwnd, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &backdrop, sizeof(backdrop)));
        }
    }

    int GetExpandedDrawerTargetDip() const {
        if (renameMode) return 76;
        if (hideConfirmMode) return 52;
        return 42;
    }

    void ScheduleAnimIfNeeded() {
        closeHoverTarget = (hoverKind == HIT_BOTTOM_CLOSE) ? 1.0f : 0.0f;
        devExpandTarget = expandedDevId.empty() ? 0.0f : 1.0f;
        hiddenExpandTarget = hiddenExpanded ? 1.0f : 0.0f;

        bool need =
            fabsf(closeHoverAnim - closeHoverTarget) >= 0.005f ||
            fabsf(devExpandAnim - devExpandTarget) >= 0.005f ||
            fabsf(hiddenExpandAnim - hiddenExpandTarget) >= 0.005f ||
            fabsf(devicesScrollPx - devicesTargetScrollPx) >= 0.5f ||
            fabsf(settingsScrollPx - settingsTargetScrollPx) >= 0.5f;

        if (need && !animRunning && hwnd) {
            lastAnimTick = GetTickCount();
            animRunning = (SetTimer(hwnd, TIMER_ANIM_ID, 16, NULL) != 0);
        }
    }

    static float StepToward(float cur, float target, float k, float eps) {
        float d = target - cur;
        if (fabsf(d) <= eps) return target;
        return cur + d * k;
    }

    void StepAnimations() {
        DWORD now = GetTickCount();
        float dt = (float)(now - lastAnimTick);
        if (dt < 1.0f) dt = 1.0f;
        if (dt > 100.0f) dt = 100.0f;
        lastAnimTick = now;

        float closeStep = dt / 200.0f;
        if (closeHoverAnim < closeHoverTarget) closeHoverAnim = (closeHoverAnim + closeStep > closeHoverTarget) ? closeHoverTarget : closeHoverAnim + closeStep;
        else if (closeHoverAnim > closeHoverTarget) closeHoverAnim = (closeHoverAnim - closeStep < closeHoverTarget) ? closeHoverTarget : closeHoverAnim - closeStep;

        float k = 1.0f - expf(-dt * 0.018f);
        devExpandAnim = StepToward(devExpandAnim, devExpandTarget, k, 0.006f);
        hiddenExpandAnim = StepToward(hiddenExpandAnim, hiddenExpandTarget, k, 0.006f);
        devicesScrollPx = StepToward(devicesScrollPx, devicesTargetScrollPx, k, 0.5f);
        settingsScrollPx = StepToward(settingsScrollPx, settingsTargetScrollPx, k, 0.5f);

        bool still =
            fabsf(closeHoverAnim - closeHoverTarget) >= 0.005f ||
            fabsf(devExpandAnim - devExpandTarget) >= 0.005f ||
            fabsf(hiddenExpandAnim - hiddenExpandTarget) >= 0.005f ||
            fabsf(devicesScrollPx - devicesTargetScrollPx) >= 0.5f ||
            fabsf(settingsScrollPx - settingsTargetScrollPx) >= 0.5f;

        if (!still && animRunning && hwnd) {
            KillTimer(hwnd, TIMER_ANIM_ID);
            animRunning = false;
        }
        RenderAndInvalidate();
    }

    bool IsHovered(HitKind k, int idx = -1, const WCHAR* devId = NULL) const {
        if (hoverKind != k) return false;
        if (idx >= 0 && hoverIndex != idx) return false;
        if (devId && _wcsicmp(hoverDevId.c_str(), devId) != 0) return false;
        return true;
    }

    void AddHit(HitKind k, TrayRect r, int idx = -1, const WCHAR* devId = NULL) {
        HitRegion hr;
        hr.kind = k;
        hr.bounds = r;
        hr.index = idx;
        if (devId) hr.devId = devId;
        hits.push_back(hr);
    }

    void DrawGlassBtn(TrayRect r, float rad, bool hovered, const WCHAR* label, HFONT font, bool danger = false, bool accentTint = false) {
        Rgba8 tint = danger ? theme.dangerTint : (accentTint ? theme.accent : theme.glassBtnTint);
        Rgba8 border = danger ? theme.dangerTint.WithAlpha(110) : theme.glassBtnBorder.WithAlpha(hovered ? 120 : 54);
        canvas.FillGlassPill(r, rad, tint,
            hovered ? theme.glassBtnHoverEdgeAlpha : theme.glassBtnEdgeAlpha,
            hovered ? theme.glassBtnHoverCenterAlpha : theme.glassBtnCenterAlpha,
            border, theme.topSheen);
        canvas.DrawRevealHover(r, rad, (float)pointerX, (float)pointerY, pointerInside, hovered, theme, dpi);
        canvas.DrawText(label, font, danger ? theme.dangerText : theme.textPrimary, r, DT_CENTER);
    }

    static const WCHAR* GetDeviceGlyph(DeviceType type) {
        switch (type) {
            case DEVICE_TYPE_MOUSE:      return L"\uE962";
            case DEVICE_TYPE_HEADSET:    return L"\uE7F6";
            case DEVICE_TYPE_KEYBOARD:   return L"\uE765";
            case DEVICE_TYPE_CONTROLLER: return L"\uE7FC";
            default:                     return L"\uE839";
        }
    }

    Rgba8 GetBatteryColor(const PeripheralDevice* d) const {
        if (!d->isConnected || d->isCached || d->currentBattery < 0) return theme.textMuted;
        if (d->chargingState == CHARGING_CHARGING) return theme.statusGood;
        if (d->currentBattery <= snap.config.lowAlertPct) return theme.statusAlert;
        if (d->currentBattery <= 40) return theme.statusWarn;
        return theme.statusGood;
    }

    void RenderDevicesTab(TrayRect body) {
        // Gather visible & hidden counts
        std::vector<const PeripheralDevice*> visible;
        int hiddenCount = 0;
        for (int i = 0; i < snap.deviceCount; i++) {
            if (snap.devices[i].isHidden) hiddenCount++;
            else visible.push_back(&snap.devices[i]);
        }

        // Title Row + "Clear List" pill
        TrayRect titleR = { body.x + S(14), body.y + S(6), S(180), S(30) };
        canvas.DrawText(L"Devices", fonts.titleLg, theme.textPrimary, titleR, DT_LEFT);

        WCHAR cntStr[64];
        swprintf_s(cntStr, 64, L"%d tracked", (int)visible.size());
        canvas.DrawText(cntStr, fonts.micro, theme.textMuted,
            { body.x + S(88), body.y + S(9), S(80), S(26) }, DT_LEFT);

        if (!visible.empty() || hiddenCount > 0) {
            TrayRect clearBtn = { body.Right() - S(14) - S(clearArmed ? 104 : 78), body.y + S(9), S(clearArmed ? 104 : 78), S(24) };
            DrawGlassBtn(clearBtn, (float)S(5), IsHovered(HIT_CLEAR_DEVICES),
                clearArmed ? L"Confirm Clear" : L"Clear List", fonts.micro, clearArmed, false);
            AddHit(HIT_CLEAR_DEVICES, clearBtn);
        }

        // Optional Hidden Devices warning bar pinned at bottom of Devices tab
        int bottomBarReserve = (hiddenCount > 0) ? S(42) : S(8);
        TrayRect listViewport = { body.x, body.y + S(42), body.w, body.h - S(42) - bottomBarReserve };

        int totalContentH = S(4);
        for (size_t i = 0; i < visible.size(); i++) {
            bool isExp = (!expandedDevId.empty() && wcscmp(visible[i]->persistentId, expandedDevId.c_str()) == 0);
            int cardH = S(58);
            if (isExp && devExpandAnim > 0.005f) {
                cardH += (int)lroundf(S(GetExpandedDrawerTargetDip()) * devExpandAnim);
            }
            totalContentH += cardH + S(8);
        }
        devicesMaxScrollPx = (float)((totalContentH > listViewport.h) ? (totalContentH - listViewport.h) : 0);
        if (devicesTargetScrollPx > devicesMaxScrollPx) devicesTargetScrollPx = devicesMaxScrollPx;
        if (devicesTargetScrollPx < 0.0f) devicesTargetScrollPx = 0.0f;
        if (devicesScrollPx > devicesMaxScrollPx) devicesScrollPx = devicesMaxScrollPx;

        canvas.SetClip(listViewport);

        if (visible.empty()) {
            TrayRect emptyCard = { listViewport.x + S(14), listViewport.y + S(8), listViewport.w - S(28), S(74) };
            canvas.FillRoundedRect(emptyCard, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(emptyCard, (float)S(8), 1.0f, theme.divider);
            canvas.DrawText(L"No visible devices.", fonts.body, theme.textSecondary,
                { emptyCard.x + S(14), emptyCard.y + S(16), emptyCard.w - S(28), S(22) }, DT_CENTER);
            canvas.DrawText(L"Click Refresh or unhide devices in Settings.", fonts.micro, theme.textMuted,
                { emptyCard.x + S(14), emptyCard.y + S(38), emptyCard.w - S(28), S(20) }, DT_CENTER);
        } else {
            int curY = listViewport.y + S(2) - (int)lroundf(devicesScrollPx);
            for (size_t i = 0; i < visible.size(); i++) {
                const PeripheralDevice* d = visible[i];
                bool isExp = (!expandedDevId.empty() && wcscmp(d->persistentId, expandedDevId.c_str()) == 0);
                int baseH = S(58);
                int drawerH = (isExp && devExpandAnim > 0.005f) ? (int)lroundf(S(GetExpandedDrawerTargetDip()) * devExpandAnim) : 0;
                int cardH = baseH + drawerH;

                TrayRect card = { listViewport.x + S(14), curY, listViewport.w - S(28), cardH };
                TrayRect headerRow = { card.x, card.y, card.w, baseH };

                if (card.Bottom() >= listViewport.y && card.y <= listViewport.Bottom()) {
                    canvas.FillRoundedRect(card, (float)S(9), theme.cardBg);
                    canvas.StrokeRoundedRect(card, (float)S(9), 1.0f, isExp ? theme.glassBtnBorder : theme.divider);

                    bool rowHov = IsHovered(HIT_DEVICE_ROW, (int)i, d->persistentId);
                    if (rowHov) {
                        canvas.DrawRevealHover(headerRow, (float)S(9), (float)pointerX, (float)pointerY, pointerInside, true, theme, dpi);
                    }

                    // Icon circle
                    TrayRect iconBox = { headerRow.x + S(11), headerRow.y + S(13), S(32), S(32) };
                    canvas.FillCircle(iconBox.x + iconBox.w * 0.5f, iconBox.y + iconBox.h * 0.5f,
                        iconBox.w * 0.5f, theme.accent.WithAlpha(d->isConnected ? 42 : 20));
                    canvas.DrawText(GetDeviceGlyph(d->type), fonts.iconMd,
                        d->isConnected ? theme.accent : theme.textMuted, iconBox, DT_CENTER);

                    // Name & subtitle
                    int nameX = headerRow.x + S(52);
                    int rightColW = S(86);
                    int nameW = headerRow.w - S(52) - rightColW - S(10);
                    canvas.DrawText(GetDeviceDisplayName(d), fonts.body,
                        d->isIgnored ? theme.textMuted : theme.textPrimary,
                        { nameX, headerRow.y + S(9), nameW, S(22) }, DT_LEFT | DT_END_ELLIPSIS);

                    const WCHAR* protoW = (d->protocol == PROTOCOL_KEYCHRON) ? L"Keychron" :
                                          (d->protocol == PROTOCOL_BLE_GATT) ? L"BLE" :
                                          (d->protocol == PROTOCOL_STANDARD_HID) ? L"HID" : L"Razer";
                    const WCHAR* stateW = !d->isConnected ? L"Disconnected" :
                                          (d->chargingState == CHARGING_CHARGING) ? L"Charging" :
                                          (d->isCached || d->currentBattery < 0) ? L"Sleep" : L"Awake";
                    WCHAR sub[96];
                    if (d->isIgnored) swprintf_s(sub, 96, L"%s · %s · Ignored", protoW, stateW);
                    else swprintf_s(sub, 96, L"%s · %s", protoW, stateW);
                    canvas.DrawText(sub, fonts.micro, theme.textMuted,
                        { nameX, headerRow.y + S(31), nameW, S(18) }, DT_LEFT | DT_END_ELLIPSIS);

                    // Battery % & mini bar
                    Rgba8 batCol = GetBatteryColor(d);
                    WCHAR batTxt[16];
                    int displayBat = (d->currentBattery >= 0) ? d->currentBattery : d->lastBattery;
                    if (d->isConnected && d->currentBattery >= 0) swprintf_s(batTxt, 16, L"%d%%", d->currentBattery);
                    else if (displayBat > 0) swprintf_s(batTxt, 16, L"%d%%", displayBat);
                    else wcscpy_s(batTxt, 16, L"--%");

                    canvas.DrawText(batTxt, fonts.title, batCol,
                        { headerRow.Right() - S(82), headerRow.y + S(10), S(54), S(24) }, DT_RIGHT);

                    TrayRect barTrack = { headerRow.Right() - S(78), headerRow.y + S(37), S(50), S(5) };
                    canvas.FillRoundedRect(barTrack, 2.5f, theme.segmentTrack);
                    if (displayBat > 0) {
                        int fillW = (int)lroundf(barTrack.w * ClampF(displayBat / 100.0f, 0.0f, 1.0f));
                        if (fillW < S(4)) fillW = S(4);
                        canvas.FillRoundedRect({ barTrack.x, barTrack.y, fillW, barTrack.h }, 2.5f, batCol);
                    }

                    // Chevron indicator
                    canvas.DrawText(isExp ? L"\uE70E" : L"\uE70D", fonts.iconSm, theme.textMuted,
                        { headerRow.Right() - S(24), headerRow.y + S(18), S(16), S(22) }, DT_CENTER);

                    // Only register row hit if inside viewport
                    TrayRect clippedRow = headerRow;
                    if (clippedRow.y < listViewport.y) { clippedRow.h -= (listViewport.y - clippedRow.y); clippedRow.y = listViewport.y; }
                    if (clippedRow.Bottom() > listViewport.Bottom()) clippedRow.h = listViewport.Bottom() - clippedRow.y;
                    if (clippedRow.h > 0) AddHit(HIT_DEVICE_ROW, clippedRow, (int)i, d->persistentId);

                    // Expanded dropdown drawer (clipped cleanly during smooth animation)
                    if (drawerH > 2) {
                        TrayRect drawer = { card.x, headerRow.Bottom(), card.w, drawerH };
                        canvas.SetClip({ listViewport.x, std::max(listViewport.y, drawer.y), listViewport.w,
                            std::min(listViewport.Bottom(), drawer.Bottom()) - std::max(listViewport.y, drawer.y) });
                        canvas.DrawHLine(drawer.x + S(10), drawer.Right() - S(10), drawer.y, theme.divider);

                        if (renameMode && isExp) {
                            TrayRect inp = { drawer.x + S(10), drawer.y + S(8), drawer.w - S(20), S(28) };
                            canvas.FillRoundedRect(inp, (float)S(6), theme.segmentTrack);
                            canvas.StrokeRoundedRect(inp, (float)S(6), 1.0f, theme.accent);
                            if (renameText.empty()) {
                                canvas.DrawText(L"Enter custom name…", fonts.small, theme.textMuted,
                                    { inp.x + S(10), inp.y, inp.w - S(20), inp.h }, DT_LEFT);
                            } else {
                                std::wstring withCaret = renameText + L"|";
                                canvas.DrawText(withCaret.c_str(), fonts.small, theme.textPrimary,
                                    { inp.x + S(10), inp.y, inp.w - S(20), inp.h }, DT_LEFT | DT_END_ELLIPSIS);
                            }
                            AddHit(HIT_RENAME_INPUT, inp, (int)i, d->persistentId);

                            int btnY = drawer.y + S(42);
                            int gap = S(6);
                            int bw = (drawer.w - S(20) - gap * 2) / 3;
                            TrayRect bSave   = { drawer.x + S(10), btnY, bw, S(25) };
                            TrayRect bReset  = { bSave.Right() + gap, btnY, bw, S(25) };
                            TrayRect bCancel = { bReset.Right() + gap, btnY, drawer.Right() - S(10) - (bReset.Right() + gap), S(25) };
                            DrawGlassBtn(bSave, (float)S(5), IsHovered(HIT_RENAME_SAVE), L"Save", fonts.micro, false, true);
                            DrawGlassBtn(bReset, (float)S(5), IsHovered(HIT_RENAME_RESET), L"Reset", fonts.micro, false, false);
                            DrawGlassBtn(bCancel, (float)S(5), IsHovered(HIT_RENAME_CANCEL), L"Cancel", fonts.micro, false, false);
                            if (devExpandAnim > 0.7f) {
                                AddHit(HIT_RENAME_SAVE, bSave, (int)i, d->persistentId);
                                AddHit(HIT_RENAME_RESET, bReset, (int)i, d->persistentId);
                                AddHit(HIT_RENAME_CANCEL, bCancel, (int)i, d->persistentId);
                            }
                        } else if (hideConfirmMode && isExp) {
                            canvas.DrawText(L"Hide this device?", fonts.small, theme.dangerText,
                                { drawer.x + S(12), drawer.y + S(14), S(118), S(24) }, DT_LEFT);
                            TrayRect bConfirm = { drawer.Right() - S(10) - S(86) - S(6) - S(66), drawer.y + S(13), S(90), S(26) };
                            TrayRect bCancel  = { bConfirm.Right() + S(6), drawer.y + S(13), S(62), S(26) };
                            DrawGlassBtn(bConfirm, (float)S(5), IsHovered(HIT_DEV_HIDE_CONFIRM), L"Confirm Hide", fonts.micro, true, false);
                            DrawGlassBtn(bCancel, (float)S(5), IsHovered(HIT_DEV_HIDE_CANCEL), L"Cancel", fonts.micro, false, false);
                            if (devExpandAnim > 0.7f) {
                                AddHit(HIT_DEV_HIDE_CONFIRM, bConfirm, (int)i, d->persistentId);
                                AddHit(HIT_DEV_HIDE_CANCEL, bCancel, (int)i, d->persistentId);
                            }
                        } else if (isExp) {
                            int gap = S(8);
                            int bw = (drawer.w - S(20) - gap * 2) / 3;
                            int by = drawer.y + S(8);
                            TrayRect bRen = { drawer.x + S(10), by, bw, S(26) };
                            TrayRect bIgn = { bRen.Right() + gap, by, bw, S(26) };
                            TrayRect bHid = { bIgn.Right() + gap, by, drawer.Right() - S(10) - (bIgn.Right() + gap), S(26) };
                            DrawGlassBtn(bRen, (float)S(5), IsHovered(HIT_DEV_RENAME), L"Rename", fonts.micro, false, false);
                            DrawGlassBtn(bIgn, (float)S(5), IsHovered(HIT_DEV_IGNORE), d->isIgnored ? L"Unignore" : L"Ignore", fonts.micro, false, false);
                            DrawGlassBtn(bHid, (float)S(5), IsHovered(HIT_DEV_HIDE), L"Hide", fonts.micro, true, false);
                            if (devExpandAnim > 0.7f) {
                                AddHit(HIT_DEV_RENAME, bRen, (int)i, d->persistentId);
                                AddHit(HIT_DEV_IGNORE, bIgn, (int)i, d->persistentId);
                                AddHit(HIT_DEV_HIDE, bHid, (int)i, d->persistentId);
                            }
                        }
                        canvas.SetClip(listViewport);
                    }
                }
                curY += cardH + S(8);
            }
        }
        canvas.ClearClip();

        // Scrollbar thumb
        if (devicesMaxScrollPx > 1.0f) {
            int trackH = listViewport.h - S(8);
            int thumbH = (int)lroundf(trackH * (listViewport.h / (float)(listViewport.h + devicesMaxScrollPx)));
            if (thumbH < S(24)) thumbH = S(24);
            int thumbY = listViewport.y + S(4) + (int)lroundf((trackH - thumbH) * (devicesScrollPx / devicesMaxScrollPx));
            canvas.FillRoundedRect({ listViewport.Right() - S(6), thumbY, S(3), thumbH }, 1.5f, theme.scrollbarThumb);
        }

        // Hidden Devices warning bar at bottom of Devices tab
        if (hiddenCount > 0) {
            TrayRect warnBar = { body.x + S(14), body.Bottom() - S(36), body.w - S(28), S(28) };
            bool hov = IsHovered(HIT_HIDDEN_BAR);
            canvas.FillRoundedRect(warnBar, (float)S(6), theme.statusWarn.WithAlpha(hov ? 44 : 28));
            canvas.StrokeRoundedRect(warnBar, (float)S(6), 1.0f, theme.statusWarn.WithAlpha(110));
            canvas.DrawText(L"\uE7BA", fonts.iconSm, theme.statusWarn,
                { warnBar.x + S(10), warnBar.y, S(18), warnBar.h }, DT_LEFT);
            WCHAR wMsg[128];
            swprintf_s(wMsg, 128, L"Hidden Devices (%d) — open in Settings", hiddenCount);
            canvas.DrawText(wMsg, fonts.micro, theme.statusWarn,
                { warnBar.x + S(30), warnBar.y, warnBar.w - S(52), warnBar.h }, DT_LEFT);
            canvas.DrawText(L"\uE76C", fonts.iconSm, theme.statusWarn,
                { warnBar.Right() - S(22), warnBar.y, S(16), warnBar.h }, DT_CENTER);
            AddHit(HIT_HIDDEN_BAR, warnBar);
        }
    }

    void RenderSettingsTab(TrayRect body) {
        TrayRect titleR = { body.x + S(14), body.y + S(6), body.w - S(28), S(30) };
        canvas.DrawText(L"Settings", fonts.titleLg, theme.textPrimary, titleR, DT_LEFT);

        WCHAR verBadge[32];
        swprintf_s(verBadge, 32, L"v%s", APP_VERSION_W);
        canvas.DrawText(verBadge, fonts.micro, theme.textMuted, titleR, DT_RIGHT);

        std::vector<const PeripheralDevice*> hiddenDevs;
        for (int i = 0; i < snap.deviceCount; i++) {
            if (snap.devices[i].isHidden) hiddenDevs.push_back(&snap.devices[i]);
        }

        TrayRect viewport = { body.x, body.y + S(42), body.w, body.h - S(46) };
        int cliCardH = (cliStatusMsg[0] != L'\0') ? S(72) : S(58);
        int hiddenListH = hiddenDevs.empty() ? S(36) : ((int)hiddenDevs.size() * S(40) + S(10));
        int hiddenDropH = (int)lroundf(hiddenListH * hiddenExpandAnim);
        int totalH = cliCardH + S(8) + S(62) + S(8) + S(46) + S(8) + S(46) + S(8) + S(42) + S(8) + (S(44) + hiddenDropH) + S(12);

        settingsMaxScrollPx = (float)((totalH > viewport.h) ? (totalH - viewport.h) : 0);
        if (settingsTargetScrollPx > settingsMaxScrollPx) settingsTargetScrollPx = settingsMaxScrollPx;
        if (settingsTargetScrollPx < 0.0f) settingsTargetScrollPx = 0.0f;
        if (settingsScrollPx > settingsMaxScrollPx) settingsScrollPx = settingsMaxScrollPx;

        canvas.SetClip(viewport);
        int curY = viewport.y + S(2) - (int)lroundf(settingsScrollPx);
        int cardX = viewport.x + S(14);
        int cardW = viewport.w - S(28);

        // 1. Companion CLI card (Install CLI / CLI Installed / Update CLI)
        {
            TrayRect card = { cardX, curY, cardW, cliCardH };
            canvas.FillRoundedRect(card, (float)S(9), theme.cardBg);
            canvas.StrokeRoundedRect(card, (float)S(9), 1.0f, theme.divider);

            canvas.DrawText(L"Companion CLI (kperipheral)", fonts.body, theme.textPrimary,
                { card.x + S(12), card.y + S(8), card.w - S(120), S(22) }, DT_LEFT);

            WCHAR sub[96];
            bool busy = (InterlockedCompareExchange(&g_cliInstallRunning, 0, 0) != 0);
            if (cliState == CLI_INSTALLED) swprintf_s(sub, 96, L"v%s installed in suite bin", APP_VERSION_W);
            else if (cliState == CLI_UPDATE_AVAILABLE) {
                if (cliInstalledVer[0] != L'\0') swprintf_s(sub, 96, L"v%s → v%s available", cliInstalledVer, APP_VERSION_W);
                else swprintf_s(sub, 96, L"Version mismatch — update to v%s", APP_VERSION_W);
            } else {
                wcscpy_s(sub, 96, L"Not installed");
            }
            canvas.DrawText(sub, fonts.micro, theme.textMuted,
                { card.x + S(12), card.y + S(29), card.w - S(120), S(18) }, DT_LEFT);

            const WCHAR* btnLabel = busy ? L"Installing…" :
                (cliState == CLI_INSTALLED) ? L"CLI Installed" :
                (cliState == CLI_UPDATE_AVAILABLE) ? L"Update CLI" : L"Install CLI";
            TrayRect btn = { card.Right() - S(104), card.y + S(15), S(92), S(28) };
            if (cliState == CLI_INSTALLED && !busy) {
                canvas.FillRoundedRect(btn, (float)S(6), theme.statusGood.WithAlpha(32));
                canvas.StrokeRoundedRect(btn, (float)S(6), 1.0f, theme.statusGood.WithAlpha(110));
                canvas.DrawText(btnLabel, fonts.micro, theme.statusGood, btn, DT_CENTER);
            } else {
                DrawGlassBtn(btn, (float)S(6), !busy && IsHovered(HIT_CLI_ACTION), btnLabel, fonts.micro, false, true);
                if (!busy && btn.Bottom() >= viewport.y && btn.y <= viewport.Bottom()) {
                    AddHit(HIT_CLI_ACTION, btn);
                }
            }

            if (cliStatusMsg[0] != L'\0') {
                canvas.DrawText(cliStatusMsg, fonts.micro, cliStatusIsError ? theme.dangerText : theme.statusGood,
                    { card.x + S(12), card.y + S(49), card.w - S(24), S(18) }, DT_LEFT | DT_END_ELLIPSIS);
            }
            curY += cliCardH + S(8);
        }

        // 2. Refresh Interval segmented selector
        {
            TrayRect card = { cardX, curY, cardW, S(62) };
            canvas.FillRoundedRect(card, (float)S(9), theme.cardBg);
            canvas.StrokeRoundedRect(card, (float)S(9), 1.0f, theme.divider);
            canvas.DrawText(L"Refresh Interval", fonts.body, theme.textPrimary,
                { card.x + S(12), card.y + S(6), card.w - S(24), S(20) }, DT_LEFT);

            TrayRect track = { card.x + S(12), card.y + S(29), card.w - S(24), S(24) };
            canvas.FillRoundedRect(track, (float)S(6), theme.segmentTrack);
            static const DWORD vals[4] = { 60000, 120000, 300000, 600000 };
            static const WCHAR* labels[4] = { L"1m", L"2m", L"5m", L"10m" };
            int segW = track.w / 4;
            for (int i = 0; i < 4; i++) {
                TrayRect sr = { track.x + i * segW + S(2), track.y + S(2), segW - S(4), track.h - S(4) };
                bool active = (snap.config.refreshIntervalMs == vals[i]);
                bool hov = IsHovered(HIT_INTERVAL_SEG, i);
                if (active) {
                    canvas.FillGlassPill(sr, (float)S(4), theme.glassBtnTint, theme.glassBtnEdgeAlpha, theme.glassBtnCenterAlpha,
                        theme.segmentSelectedBorder, theme.topSheen);
                } else if (hov) {
                    canvas.FillRoundedRect(sr, (float)S(4), theme.rowHover);
                }
                canvas.DrawText(labels[i], fonts.micro, active ? theme.textPrimary : theme.textSecondary, sr, DT_CENTER);
                if (sr.Bottom() >= viewport.y && sr.y <= viewport.Bottom()) {
                    AddHit(HIT_INTERVAL_SEG, sr, i);
                }
            }
            curY += S(62) + S(8);
        }

        // 3. Low Battery Alert stepper
        {
            TrayRect card = { cardX, curY, cardW, S(46) };
            canvas.FillRoundedRect(card, (float)S(9), theme.cardBg);
            canvas.StrokeRoundedRect(card, (float)S(9), 1.0f, theme.divider);
            canvas.DrawText(L"Low Battery Alert", fonts.body, theme.textPrimary,
                { card.x + S(12), card.y, S(180), card.h }, DT_LEFT);

            TrayRect bPlus = { card.Right() - S(38), card.y + S(11), S(26), S(24) };
            TrayRect lbl   = { bPlus.x - S(44), card.y, S(42), card.h };
            TrayRect bMinus = { lbl.x - S(28), card.y + S(11), S(26), S(24) };
            DrawGlassBtn(bMinus, (float)S(5), IsHovered(HIT_LOW_MINUS), L"−", fonts.body);
            WCHAR pctStr[16];
            swprintf_s(pctStr, 16, L"%d%%", snap.config.lowAlertPct);
            canvas.DrawText(pctStr, fonts.small, theme.textPrimary, lbl, DT_CENTER);
            DrawGlassBtn(bPlus, (float)S(5), IsHovered(HIT_LOW_PLUS), L"+", fonts.body);
            if (card.Bottom() >= viewport.y && card.y <= viewport.Bottom()) {
                AddHit(HIT_LOW_MINUS, bMinus);
                AddHit(HIT_LOW_PLUS, bPlus);
            }
            curY += S(46) + S(8);
        }

        // 4. Start with Windows toggle
        {
            TrayRect card = { cardX, curY, cardW, S(46) };
            bool hov = IsHovered(HIT_AUTOSTART_TOGGLE);
            canvas.FillRoundedRect(card, (float)S(9), theme.cardBg);
            canvas.StrokeRoundedRect(card, (float)S(9), 1.0f, theme.divider);
            canvas.DrawRevealHover(card, (float)S(9), (float)pointerX, (float)pointerY, pointerInside, hov, theme, dpi);
            canvas.DrawText(L"Start with Windows", fonts.body, theme.textPrimary,
                { card.x + S(12), card.y, card.w - S(70), card.h }, DT_LEFT);
            TrayRect sw = { card.Right() - S(52), card.y + S(13), S(40), S(20) };
            canvas.DrawToggleSwitch(sw, snap.autoStart, theme);
            if (card.Bottom() >= viewport.y && card.y <= viewport.Bottom()) {
                AddHit(HIT_AUTOSTART_TOGGLE, card);
            }
            curY += S(46) + S(8);
        }

        // 5. Open Config Folder row
        {
            TrayRect card = { cardX, curY, cardW, S(42) };
            bool hov = IsHovered(HIT_OPEN_CONFIG);
            canvas.FillRoundedRect(card, (float)S(9), theme.cardBg);
            canvas.StrokeRoundedRect(card, (float)S(9), 1.0f, theme.divider);
            canvas.DrawRevealHover(card, (float)S(9), (float)pointerX, (float)pointerY, pointerInside, hov, theme, dpi);
            canvas.DrawText(L"\uE8B7", fonts.iconSm, theme.textSecondary,
                { card.x + S(12), card.y, S(20), card.h }, DT_LEFT);
            canvas.DrawText(L"Open Config Folder", fonts.body, theme.textPrimary,
                { card.x + S(36), card.y, card.w - S(64), card.h }, DT_LEFT);
            canvas.DrawText(L"\uE76C", fonts.iconSm, theme.textMuted,
                { card.Right() - S(26), card.y, S(16), card.h }, DT_CENTER);
            if (card.Bottom() >= viewport.y && card.y <= viewport.Bottom()) {
                AddHit(HIT_OPEN_CONFIG, card);
            }
            curY += S(42) + S(8);
        }

        // 6. Hidden Devices collapsible dropdown card
        {
            TrayRect card = { cardX, curY, cardW, S(44) + hiddenDropH };
            TrayRect hdr = { card.x, card.y, card.w, S(44) };
            canvas.FillRoundedRect(card, (float)S(9), theme.cardBg);
            canvas.StrokeRoundedRect(card, (float)S(9), 1.0f, hiddenExpanded ? theme.glassBtnBorder : theme.divider);
            canvas.DrawRevealHover(hdr, (float)S(9), (float)pointerX, (float)pointerY, pointerInside, IsHovered(HIT_HIDDEN_HEADER), theme, dpi);

            canvas.DrawText(L"Hidden Devices", fonts.body, theme.textPrimary,
                { hdr.x + S(12), hdr.y, S(160), hdr.h }, DT_LEFT);

            WCHAR hCount[16];
            swprintf_s(hCount, 16, L"%d", (int)hiddenDevs.size());
            Rgba8 badgeCol = hiddenDevs.empty() ? theme.textMuted : theme.statusWarn;
            TrayRect badge = { hdr.Right() - S(58), hdr.y + S(12), S(26), S(20) };
            canvas.FillRoundedRect(badge, (float)S(10), badgeCol.WithAlpha(36));
            canvas.DrawText(hCount, fonts.micro, badgeCol, badge, DT_CENTER);

            canvas.DrawText(hiddenExpanded ? L"\uE70E" : L"\uE70D", fonts.iconSm, theme.textMuted,
                { hdr.Right() - S(26), hdr.y, S(16), hdr.h }, DT_CENTER);

            if (hdr.Bottom() >= viewport.y && hdr.y <= viewport.Bottom()) {
                AddHit(HIT_HIDDEN_HEADER, hdr);
            }

            if (hiddenDropH > 2) {
                TrayRect drop = { card.x, hdr.Bottom(), card.w, hiddenDropH };
                int cy0 = std::max(viewport.y, drop.y);
                int cy1 = std::min(viewport.Bottom(), drop.Bottom());
                if (cy1 > cy0) {
                    canvas.SetClip({ viewport.x, cy0, viewport.w, cy1 - cy0 });
                    canvas.DrawHLine(drop.x + S(10), drop.Right() - S(10), drop.y, theme.divider);
                    if (hiddenDevs.empty()) {
                        canvas.DrawText(L"No hidden devices.", fonts.micro, theme.textMuted,
                            { drop.x + S(12), drop.y, drop.w - S(24), S(36) }, DT_CENTER);
                    } else {
                        int ry = drop.y + S(5);
                        for (size_t i = 0; i < hiddenDevs.size(); i++) {
                            const PeripheralDevice* hd = hiddenDevs[i];
                            canvas.DrawText(GetDeviceDisplayName(hd), fonts.small, theme.textSecondary,
                                { drop.x + S(12), ry, drop.w - S(94), S(32) }, DT_LEFT | DT_END_ELLIPSIS);
                            TrayRect uBtn = { drop.Right() - S(74), ry + S(4), S(62), S(24) };
                            DrawGlassBtn(uBtn, (float)S(5), IsHovered(HIT_UNHIDE_BTN, (int)i, hd->persistentId), L"Unhide", fonts.micro);
                            if (hiddenExpandAnim > 0.7f && uBtn.Bottom() >= viewport.y && uBtn.y <= viewport.Bottom()) {
                                AddHit(HIT_UNHIDE_BTN, uBtn, (int)i, hd->persistentId);
                            }
                            ry += S(40);
                        }
                    }
                    canvas.SetClip(viewport);
                }
            }
        }

        canvas.ClearClip();

        if (settingsMaxScrollPx > 1.0f) {
            int trackH = viewport.h - S(8);
            int thumbH = (int)lroundf(trackH * (viewport.h / (float)(viewport.h + settingsMaxScrollPx)));
            if (thumbH < S(24)) thumbH = S(24);
            int thumbY = viewport.y + S(4) + (int)lroundf((trackH - thumbH) * (settingsScrollPx / settingsMaxScrollPx));
            canvas.FillRoundedRect({ viewport.Right() - S(6), thumbY, S(3), thumbH }, 1.5f, theme.scrollbarThumb);
        }
    }

    void RenderBottomBar(TrayRect nav) {
        canvas.FillRect(nav, theme.segmentTrack);
        canvas.DrawHLine(0, widthPx, nav.y, theme.divider);

        int closeW = S(58);
        int tabsW = widthPx - closeW;
        int tabW = tabsW / 2;

        TrayRect rDev = { 0, nav.y, tabW, nav.h };
        TrayRect rSet = { tabW, nav.y, tabsW - tabW, nav.h };
        TrayRect rCls = { tabsW, nav.y, closeW, nav.h };

        auto drawTab = [&](TrayRect r, bool active, HitKind k, const WCHAR* glyph, const WCHAR* label) {
            TrayRect pill = { r.x + S(6), r.y + S(4), r.w - S(12), r.h - S(8) };
            bool hov = IsHovered(k);
            if (active) {
                canvas.FillRoundedRect(pill, (float)S(7), theme.cardBg);
                canvas.DrawHLine(r.x + S(28), r.Right() - S(28), r.y + 1, theme.accent);
            }
            canvas.DrawRevealHover(pill, (float)S(7), (float)pointerX, (float)pointerY, pointerInside, hov, theme, dpi);
            Rgba8 col = active ? theme.accent : (hov ? theme.textPrimary : theme.textSecondary);
            canvas.DrawText(glyph, fonts.iconMd, col, { r.x, r.y + S(7), r.w, S(20) }, DT_CENTER);
            canvas.DrawText(label, fonts.micro, col, { r.x, r.y + S(28), r.w, S(18) }, DT_CENTER);
            AddHit(k, r);
        };

        drawTab(rDev, activeTab == TAB_DEVICES, HIT_TAB_DEVICES, L"\uE962", L"Devices");
        drawTab(rSet, activeTab == TAB_SETTINGS, HIT_TAB_SETTINGS, L"\uE713", L"Settings");

        canvas.DrawVLine(rCls.x, nav.y + S(8), nav.Bottom() - S(8), theme.divider);

        float eased = 1.0f - (1.0f - closeHoverAnim) * (1.0f - closeHoverAnim);
        if (eased > 0.005f) {
            canvas.FillRect(rCls, Rgba8::Rgba(214, 42, 54, (BYTE)lroundf(eased * 224.0f)));
        }
        float cx = rCls.x + rCls.w * 0.5f;
        float cy = rCls.y + rCls.h * 0.5f;
        BYTE iconA = (BYTE)lroundf(210.0f + eased * 45.0f);
        canvas.DrawCross(cx, cy, (float)S(6), (float)S(2) * 0.85f, Rgba8::Rgba(255, 255, 255, iconA));
        AddHit(HIT_BOTTOM_CLOSE, rCls);
    }

    void Render() {
        hits.clear();
        canvas.ClearFrosted(theme.bgBase, acrylicActive);

        // Header bar
        int hdrH = S(46);
        int navH = S(52);
        TrayRect hdr = { 0, 0, widthPx, hdrH };
        canvas.FillRect(hdr, theme.cardBg);
        canvas.DrawHLine(0, widthPx, hdr.Bottom(), theme.divider);

        canvas.DrawText(L"\uE839", fonts.iconLg, theme.accent, { S(14), 0, S(22), hdrH }, DT_LEFT);
        canvas.DrawText(L"KerkenezPeripheral", fonts.title, theme.textPrimary,
            { S(40), 0, widthPx - S(90), hdrH }, DT_LEFT);

        TrayRect refreshBtn = { widthPx - S(42), S(8), S(30), S(30) };
        bool refHov = IsHovered(HIT_HEADER_REFRESH);
        if (refHov) canvas.FillRoundedRect(refreshBtn, (float)S(6), theme.rowHover);
        canvas.DrawText(L"\uE72C", fonts.iconMd, refHov ? theme.textPrimary : theme.textSecondary, refreshBtn, DT_CENTER);
        AddHit(HIT_HEADER_REFRESH, refreshBtn);

        // Active tab body
        TrayRect body = { 0, hdrH + 1, widthPx, heightPx - hdrH - navH - 1 };
        if (activeTab == TAB_DEVICES) RenderDevicesTab(body);
        else RenderSettingsTab(body);

        // Bottom 3-button bar
        RenderBottomBar({ 0, heightPx - navH, widthPx, navH });
    }

    void RenderAndInvalidate() {
        if (!hwnd || closing) return;
        HDC screenDc = GetDC(NULL);
        if (canvas.Ensure(screenDc, widthPx, heightPx)) {
            Render();
        }
        ReleaseDC(NULL, screenDc);
        InvalidateRect(hwnd, NULL, FALSE);
    }

    HitRegion* HitTest(int px, int py) {
        for (int i = (int)hits.size() - 1; i >= 0; i--) {
            if (hits[i].bounds.Contains(px, py)) return &hits[i];
        }
        return NULL;
    }

    void HandleClick(int px, int py) {
        HitRegion* h = HitTest(px, py);
        if (!h) {
            clearArmed = false;
            RenderAndInvalidate();
            return;
        }

        if (h->kind != HIT_CLEAR_DEVICES) clearArmed = false;

        switch (h->kind) {
            case HIT_HEADER_REFRESH:
                if (cb.onRefresh) cb.onRefresh(cb.context);
                break;

            case HIT_TAB_DEVICES:
                activeTab = TAB_DEVICES;
                RenderAndInvalidate();
                break;

            case HIT_TAB_SETTINGS:
                activeTab = TAB_SETTINGS;
                renameMode = false;
                hideConfirmMode = false;
                RenderAndInvalidate();
                break;

            case HIT_BOTTOM_CLOSE:
                exitingApp = true;
                CloseFlyoutNow();
                return;

            case HIT_CLEAR_DEVICES:
                if (!clearArmed) {
                    clearArmed = true;
                    RenderAndInvalidate();
                } else {
                    clearArmed = false;
                    expandedDevId.clear();
                    renameMode = false;
                    hideConfirmMode = false;
                    if (cb.onClearDeviceList) cb.onClearDeviceList(cb.context);
                    RefreshData();
                    ScheduleAnimIfNeeded();
                    RenderAndInvalidate();
                }
                break;

            case HIT_HIDDEN_BAR:
                activeTab = TAB_SETTINGS;
                hiddenExpanded = true;
                ScheduleAnimIfNeeded();
                RenderAndInvalidate();
                break;

            case HIT_DEVICE_ROW:
                if (expandedDevId == h->devId) {
                    expandedDevId.clear();
                    renameMode = false;
                    hideConfirmMode = false;
                } else {
                    expandedDevId = h->devId;
                    renameMode = false;
                    hideConfirmMode = false;
                }
                ScheduleAnimIfNeeded();
                RenderAndInvalidate();
                break;

            case HIT_DEV_RENAME:
                renameMode = true;
                hideConfirmMode = false;
                renameText.clear();
                for (int i = 0; i < snap.deviceCount; i++) {
                    if (wcscmp(snap.devices[i].persistentId, h->devId.c_str()) == 0) {
                        renameText = GetDeviceDisplayName(&snap.devices[i]);
                        break;
                    }
                }
                RenderAndInvalidate();
                break;

            case HIT_DEV_IGNORE:
                if (cb.onToggleIgnore) cb.onToggleIgnore(cb.context, h->devId.c_str());
                RefreshData();
                RenderAndInvalidate();
                break;

            case HIT_DEV_HIDE:
                hideConfirmMode = true;
                renameMode = false;
                RenderAndInvalidate();
                break;

            case HIT_DEV_HIDE_CONFIRM:
                if (cb.onSetHidden) cb.onSetHidden(cb.context, h->devId.c_str(), true);
                expandedDevId.clear();
                hideConfirmMode = false;
                renameMode = false;
                RefreshData();
                ScheduleAnimIfNeeded();
                RenderAndInvalidate();
                break;

            case HIT_DEV_HIDE_CANCEL:
                hideConfirmMode = false;
                RenderAndInvalidate();
                break;

            case HIT_RENAME_SAVE:
                if (cb.onRenameDevice) cb.onRenameDevice(cb.context, h->devId.c_str(), renameText.c_str());
                renameMode = false;
                RefreshData();
                RenderAndInvalidate();
                break;

            case HIT_RENAME_RESET:
                if (cb.onRenameDevice) cb.onRenameDevice(cb.context, h->devId.c_str(), L"");
                renameMode = false;
                RefreshData();
                RenderAndInvalidate();
                break;

            case HIT_RENAME_CANCEL:
                renameMode = false;
                RenderAndInvalidate();
                break;

            case HIT_CLI_ACTION:
                StartCliInstallAsync();
                break;

            case HIT_INTERVAL_SEG: {
                static const DWORD vals[4] = { 60000, 120000, 300000, 600000 };
                if (h->index >= 0 && h->index < 4 && cb.onSetInterval) {
                    cb.onSetInterval(cb.context, vals[h->index]);
                    RefreshData();
                    RenderAndInvalidate();
                }
                break;
            }

            case HIT_LOW_MINUS: {
                int next = snap.config.lowAlertPct - 5;
                if (next < MIN_LOW_ALERT_PCT) next = MIN_LOW_ALERT_PCT;
                if (cb.onSetLowAlert) cb.onSetLowAlert(cb.context, next);
                RefreshData();
                RenderAndInvalidate();
                break;
            }

            case HIT_LOW_PLUS: {
                int next = snap.config.lowAlertPct + 5;
                if (next > MAX_LOW_ALERT_PCT) next = MAX_LOW_ALERT_PCT;
                if (cb.onSetLowAlert) cb.onSetLowAlert(cb.context, next);
                RefreshData();
                RenderAndInvalidate();
                break;
            }

            case HIT_AUTOSTART_TOGGLE:
                if (cb.onToggleAutoStart) cb.onToggleAutoStart(cb.context);
                RefreshData();
                RenderAndInvalidate();
                break;

            case HIT_OPEN_CONFIG:
                if (cb.onOpenConfigFolder) cb.onOpenConfigFolder(cb.context);
                CloseFlyoutNow();
                return;

            case HIT_HIDDEN_HEADER:
                hiddenExpanded = !hiddenExpanded;
                ScheduleAnimIfNeeded();
                RenderAndInvalidate();
                break;

            case HIT_UNHIDE_BTN:
                if (cb.onSetHidden) cb.onSetHidden(cb.context, h->devId.c_str(), false);
                RefreshData();
                ScheduleAnimIfNeeded();
                RenderAndInvalidate();
                break;

            default:
                break;
        }
    }

    static unsigned __stdcall CliInstallThreadProc(void* lpParam) {
        (void)lpParam;
        WCHAR msg[256] = {0};
        bool ok = InstallOrUpdateCliSync(msg, 256);

        EnterCriticalSection(&g_cliResultLock);
        g_lastCliResult.ok = ok;
        wcsncpy_s(g_lastCliResult.msg, 256, msg, _TRUNCATE);
        g_hasCliResult = true;
        HWND target = g_activeFlyoutHwnd;
        LeaveCriticalSection(&g_cliResultLock);

        InterlockedExchange(&g_cliInstallRunning, 0);
        if (target && IsWindow(target)) {
            PostMessageW(target, WM_APP_FLYOUT_CLI_DONE, 0, 0);
        }
        TrimWorkingSetMemory();
        return 0;
    }

    void StartCliInstallAsync() {
        if (InterlockedCompareExchange(&g_cliInstallRunning, 1, 0) != 0) return;
        cliStatusMsg[0] = L'\0';
        cliStatusIsError = false;
        uintptr_t ht = _beginthreadex(NULL, 0, CliInstallThreadProc, NULL, 0, NULL);
        if (ht) CloseHandle((HANDLE)ht);
        else InterlockedExchange(&g_cliInstallRunning, 0);
        RenderAndInvalidate();
    }

    void DestroyResources() {
        if (hwnd) {
            if (animRunning) { KillTimer(hwnd, TIMER_ANIM_ID); animRunning = false; }
            ReleaseCapture();
            HWND toDestroy = hwnd;
            hwnd = NULL;
            DestroyWindow(toDestroy);
        }
        canvas.Destroy();
        fonts.Destroy();
        if (hDwmapi) {
            FreeLibrary(hDwmapi);
            hDwmapi = NULL;
        }
    }
};

static FlyoutInstance* g_flyout = NULL;
static bool g_classRegistered = false;
static ULONGLONG g_lastDismissTick = 0;
static const WCHAR* FLYOUT_CLASS = L"KerkenezPeripheral_TintedGlassFlyout";

static LRESULT CALLBACK FlyoutWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    FlyoutInstance* f = g_flyout;
    if (!f || f->hwnd != hWnd) {
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hWnd, &ps);
            if (f->canvas.main.dc) {
                BitBlt(hdc, 0, 0, f->widthPx, f->heightPx, f->canvas.main.dc, 0, 0, SRCCOPY);
            }
            EndPaint(hWnd, &ps);
            return 0;
        }

        case WM_TIMER:
            if (wParam == TIMER_ANIM_ID) {
                f->StepAnimations();
            }
            return 0;

        case WM_APP_FLYOUT_REFRESH:
            f->RefreshData();
            f->ScheduleAnimIfNeeded();
            f->RenderAndInvalidate();
            return 0;

        case WM_APP_FLYOUT_CLI_DONE:
            if (g_cliLockInit) {
                EnterCriticalSection(&g_cliResultLock);
                if (g_hasCliResult) {
                    f->cliStatusIsError = !g_lastCliResult.ok;
                    wcsncpy_s(f->cliStatusMsg, 256, g_lastCliResult.msg, _TRUNCATE);
                    g_hasCliResult = false;
                }
                LeaveCriticalSection(&g_cliResultLock);
            }
            f->RefreshCliState();
            f->RenderAndInvalidate();
            return 0;

        case WM_MOUSEMOVE: {
            if (!f->mouseTracked) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hWnd, 0 };
                if (TrackMouseEvent(&tme)) f->mouseTracked = true;
            }
            f->pointerX = GET_X_LPARAM(lParam);
            f->pointerY = GET_Y_LPARAM(lParam);
            f->pointerInside = true;
            HitRegion* h = f->HitTest(f->pointerX, f->pointerY);
            HitKind nk = h ? h->kind : HIT_NONE;
            int ni = h ? h->index : -1;
            std::wstring nid = h ? h->devId : L"";
            if (nk != f->hoverKind || ni != f->hoverIndex || nid != f->hoverDevId) {
                f->hoverKind = nk;
                f->hoverIndex = ni;
                f->hoverDevId = nid;
                f->ScheduleAnimIfNeeded();
            }
            f->RenderAndInvalidate();
            return 0;
        }

        case WM_MOUSELEAVE:
            f->mouseTracked = false;
            f->pointerInside = false;
            f->hoverKind = HIT_NONE;
            f->hoverIndex = -1;
            f->hoverDevId.clear();
            f->ScheduleAnimIfNeeded();
            f->RenderAndInvalidate();
            return 0;

        case WM_SETCURSOR: {
            LPCWSTR cur = (f->hoverKind != HIT_NONE)
                ? ((f->hoverKind == HIT_RENAME_INPUT) ? IDC_IBEAM : IDC_HAND)
                : IDC_ARROW;
            SetCursor(LoadCursorW(NULL, cur));
            return TRUE;
        }

        case WM_LBUTTONUP:
            f->HandleClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;

        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            float step = (float)f->S(42) * (delta / 120.0f);
            if (f->activeTab == TAB_DEVICES) {
                f->devicesTargetScrollPx = ClampF(f->devicesTargetScrollPx - step, 0.0f, f->devicesMaxScrollPx);
            } else {
                f->settingsTargetScrollPx = ClampF(f->settingsTargetScrollPx - step, 0.0f, f->settingsMaxScrollPx);
            }
            f->ScheduleAnimIfNeeded();
            return 0;
        }

        case WM_CHAR:
            if (f->renameMode) {
                WCHAR ch = (WCHAR)wParam;
                if (ch == L'\b') {
                    if (!f->renameText.empty()) f->renameText.pop_back();
                    f->RenderAndInvalidate();
                } else if (ch == L'\r') {
                    if (f->cb.onRenameDevice) f->cb.onRenameDevice(f->cb.context, f->expandedDevId.c_str(), f->renameText.c_str());
                    f->renameMode = false;
                    f->RefreshData();
                    f->RenderAndInvalidate();
                } else if (ch == 0x1B) {
                    f->renameMode = false;
                    f->RenderAndInvalidate();
                } else if (ch == 22 /* Ctrl+V */) {
                    if (OpenClipboard(hWnd)) {
                        HANDLE hData = GetClipboardData(CF_UNICODETEXT);
                        if (hData) {
                            LPCWSTR text = (LPCWSTR)GlobalLock(hData);
                            if (text) {
                                for (size_t i = 0; text[i] != L'\0' && f->renameText.size() < 64; i++) {
                                    if (text[i] >= 32) f->renameText.push_back(text[i]);
                                }
                                GlobalUnlock(hData);
                            }
                        }
                        CloseClipboard();
                        f->RenderAndInvalidate();
                    }
                } else if (ch >= 32 && f->renameText.size() < 64) {
                    f->renameText.push_back(ch);
                    f->RenderAndInvalidate();
                }
            }
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                if (f->renameMode) {
                    f->renameMode = false;
                    f->RenderAndInvalidate();
                } else {
                    CloseFlyoutNow();
                }
                return 0;
            }
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && !f->closing) {
                CloseFlyoutNow();
            }
            return 0;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

static void EnsureCliLock() {
    if (!g_cliLockInit) {
        InitializeCriticalSection(&g_cliResultLock);
        g_cliLockInit = true;
    }
}

bool IsFlyoutOpen() {
    return (g_flyout != NULL && g_flyout->hwnd != NULL);
}

void NotifyFlyoutDataChanged() {
    if (g_flyout && g_flyout->hwnd && !g_flyout->closing) {
        PostMessageW(g_flyout->hwnd, WM_APP_FLYOUT_REFRESH, 0, 0);
    }
}

void CloseFlyoutNow() {
    if (!g_flyout || g_flyout->closing) return;
    FlyoutInstance* inst = g_flyout;
    inst->closing = true;
    bool exitApp = inst->exitingApp;
    FlyoutCallbacks savedCb = inst->cb;

    if (g_cliLockInit) {
        EnterCriticalSection(&g_cliResultLock);
        g_activeFlyoutHwnd = NULL;
        LeaveCriticalSection(&g_cliResultLock);
    }

    g_flyout = NULL;
    g_lastDismissTick = GetTickCount64();
    inst->DestroyResources();
    delete inst;

    // Immediately release UI memory from process working set
    TrimWorkingSetMemory();

    if (exitApp && savedCb.onExitApp) {
        savedCb.onExitApp(savedCb.context);
    }
}

void ToggleFlyoutAt(HWND ownerHwnd, int screenX, int screenY, const FlyoutCallbacks* cb) {
    if (IsFlyoutOpen()) {
        CloseFlyoutNow();
        return;
    }
    if (g_lastDismissTick != 0 && (GetTickCount64() - g_lastDismissTick) <= 220) {
        return;
    }

    EnsureCliLock();

    HINSTANCE hInst = GetModuleHandleW(NULL);
    if (!g_classRegistered) {
        WNDCLASSEXW wc = {0};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = FlyoutWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = FLYOUT_CLASS;
        RegisterClassExW(&wc);
        g_classRegistered = true;
    }

    FlyoutInstance* inst = new FlyoutInstance();
    inst->ownerHwnd = ownerHwnd;
    inst->cb = *cb;
    inst->theme = ResolveTheme();
    inst->RefreshData();

    // Check if background CLI install completed while closed
    EnterCriticalSection(&g_cliResultLock);
    if (g_hasCliResult) {
        inst->cliStatusIsError = !g_lastCliResult.ok;
        wcsncpy_s(inst->cliStatusMsg, 256, g_lastCliResult.msg, _TRUNCATE);
        g_hasCliResult = false;
    }
    LeaveCriticalSection(&g_cliResultLock);

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        FLYOUT_CLASS,
        L"KerkenezPeripheral",
        WS_POPUP,
        0, 0, FLYOUT_DIP_W, FLYOUT_DIP_H,
        ownerHwnd, NULL, hInst, NULL
    );

    if (!hwnd) {
        delete inst;
        return;
    }

    inst->hwnd = hwnd;
    g_flyout = inst;

    EnterCriticalSection(&g_cliResultLock);
    g_activeFlyoutHwnd = hwnd;
    LeaveCriticalSection(&g_cliResultLock);

    // Per-monitor DPI scaling
    int dpi = 96;
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        auto fnDpi = (PFN_GetDpiForWindow)GetProcAddress(hUser, "GetDpiForWindow");
        if (fnDpi) {
            UINT d = fnDpi(hwnd);
            if (d >= 72) dpi = (int)d;
        }
    }
    inst->dpi = dpi;
    inst->widthPx = inst->S(FLYOUT_DIP_W);
    inst->heightPx = inst->S(FLYOUT_DIP_H);

    // Position cleanly above taskbar near cursor within monitor work area
    POINT pt = { screenX, screenY };
    HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(hMon, &mi);
    int margin = inst->S(8);
    int minX = mi.rcWork.left + margin;
    int maxX = mi.rcWork.right - margin - inst->widthPx;
    int minY = mi.rcWork.top + margin;
    int maxY = mi.rcWork.bottom - margin - inst->heightPx;
    int x = ClampI(screenX - inst->widthPx / 2, minX, (maxX < minX ? minX : maxX));
    int y = (screenY - margin - inst->heightPx >= minY)
        ? (screenY - margin - inst->heightPx)
        : ClampI(screenY + margin, minY, (maxY < minY ? minY : maxY));

    inst->fonts.Create(dpi);
    inst->ApplyAcrylicFrame();
    inst->RenderAndInvalidate();

    SetWindowPos(hwnd, HWND_TOPMOST, x, y, inst->widthPx, inst->heightPx,
        SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    SetForegroundWindow(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
}

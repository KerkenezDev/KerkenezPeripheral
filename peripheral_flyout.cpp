#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "peripheral_flyout.h"
#include "peripheral_ipc.h"
#include "peripheral_cli_installer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <string>
#include <vector>

#ifdef DrawText
#undef DrawText
#endif
#ifdef small
#undef small
#endif

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#endif

#ifndef GET_WHEEL_DELTA_WPARAM
#define GET_WHEEL_DELTA_WPARAM(wp) ((short)HIWORD(wp))
#endif

#define WM_APP_FLYOUT_CLI_DONE (WM_APP + 21)
#define WM_APP_FLYOUT_SYNC_DONE (WM_APP + 22)

static const UINT_PTR TIMER_ANIM_ID = 101;
static const ULONGLONG SYNC_MIN_DISPLAY_MS = 1200;
static const int FLYOUT_DIP_W = 308;
static const int FLYOUT_DIP_H = 408;
static const int TEXT_SUPERSAMPLE = 2;
static const WCHAR* FLYOUT_MUTEX_NAME = L"KerkenezPeripheral_Flyout_SingleInstance_Mutex";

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

static inline float ClampF(float v, float lo, float hi) { return (v < lo) ? lo : (v > hi ? hi : v); }
static inline int ClampI(int v, int lo, int hi) { return (v < lo) ? lo : (v > hi ? hi : v); }

struct BackdropSample {
    bool valid = false;
    float avgLum = 0.5f;
    float brightRatio = 0.0f;
    float darkRatio = 0.0f;
};

static BackdropSample SampleBackdrop(int screenX, int screenY, int w, int h) {
    BackdropSample out = {};
    if (w <= 0 || h <= 0) return out;
    HDC hScreen = GetDC(NULL);
    if (!hScreen) return out;
    HDC hMemDc = CreateCompatibleDC(hScreen);
    if (!hMemDc) {
        ReleaseDC(NULL, hScreen);
        return out;
    }

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 32;
    bmi.bmiHeader.biHeight = -32;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* pBits = NULL;
    HBITMAP hBmp = CreateDIBSection(hMemDc, &bmi, DIB_RGB_COLORS, &pBits, NULL, 0);
    if (hBmp && pBits) {
        HBITMAP hOld = (HBITMAP)SelectObject(hMemDc, hBmp);
        SetStretchBltMode(hMemDc, HALFTONE);
        SetBrushOrgEx(hMemDc, 0, 0, NULL);
        if (StretchBlt(hMemDc, 0, 0, 32, 32, hScreen, screenX, screenY, w, h, SRCCOPY)) {
            const DWORD* px = (const DWORD*)pBits;
            float sumLum = 0.0f;
            int brightCount = 0, darkCount = 0;
            for (int i = 0; i < 32 * 32; i++) {
                DWORD c = px[i];
                BYTE b = (BYTE)(c & 0xFF);
                BYTE g = (BYTE)((c >> 8) & 0xFF);
                BYTE r = (BYTE)((c >> 16) & 0xFF);
                float lum = (0.2126f * r + 0.7152f * g + 0.0722f * b) / 255.0f;
                sumLum += lum;
                if (lum > 0.55f) brightCount++;
                else if (lum < 0.45f) darkCount++;
            }
            out.valid = true;
            out.avgLum = sumLum / 1024.0f;
            out.brightRatio = brightCount / 1024.0f;
            out.darkRatio = darkCount / 1024.0f;
        }
        SelectObject(hMemDc, hOld);
    }
    if (hBmp) DeleteObject(hBmp);
    DeleteDC(hMemDc);
    ReleaseDC(NULL, hScreen);
    return out;
}

static FlyoutTheme ResolveTheme(ThemeMode mode, const BackdropSample& bg) {
    DWORD val = 0;
    bool isLight = false;
    if (mode == THEME_LIGHT) {
        isLight = true;
    } else if (mode == THEME_DARK) {
        isLight = false;
    } else {
        if (ReadHkcuDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme", &val))
            isLight = (val != 0);
        else if (ReadHkcuDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", &val))
            isLight = (val != 0);
    }

    float oppWeight = 0.0f;
    if (bg.valid) {
        if (!isLight) {
            float wAvg = ClampF((bg.avgLum - 0.30f) / 0.55f, 0.0f, 1.0f);
            float wRatio = ClampF((bg.brightRatio - 0.20f) / 0.55f, 0.0f, 1.0f);
            oppWeight = std::max(wAvg, wRatio);
        } else {
            float wAvg = ClampF((0.70f - bg.avgLum) / 0.55f, 0.0f, 1.0f);
            float wRatio = ClampF((bg.darkRatio - 0.20f) / 0.55f, 0.0f, 1.0f);
            oppWeight = std::max(wAvg, wRatio);
        }
    }

    bool enableTransp = true;
    if (ReadHkcuDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"EnableTransparency", &val))
        enableTransp = (val != 0);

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
        BYTE acAlpha = (BYTE)lroundf(178.0f + oppWeight * 52.0f);
        t.acrylicGradientAbgr = ((DWORD)acAlpha << 24) | 0x00FCF9F8u;
        t.bgBase = Rgba8::Rgba(246, 246, 248, 255);
        t.cardBg = Rgba8::Rgba(255, 255, 255, (BYTE)lroundf(138.0f + oppWeight * 62.0f));
        t.rowHover = Rgba8::Rgba(0, 0, 0, 12);
        t.segmentTrack = Rgba8::Rgba(0, 0, 0, (BYTE)lroundf(14.0f + oppWeight * 8.0f));
        t.segmentSelectedBorder = Rgba8::Rgba(0, 0, 0, 32);
        t.divider = Rgba8::Rgba(0, 0, 0, (BYTE)lroundf(22.0f + oppWeight * 12.0f));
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
        t.dangerText = Rgba8::Rgb(184, 38, 28);
        t.topSheen = Rgba8::Rgba(255, 255, 255, 150);
        t.textPrimary = Rgba8::Rgb(24, 26, 34);
        t.textSecondary = Rgba8::Rgb(84, 91, 107);
        t.textMuted = Rgba8::Rgb(116, 123, 140).Lerp(Rgba8::Rgb(84, 91, 107), oppWeight * 0.35f);
        t.statusGood = Rgba8::Rgb(16, 148, 86);
        t.statusWarn = Rgba8::Rgb(198, 128, 0);
        t.statusAlert = Rgba8::Rgb(216, 52, 62);
        t.dwmBorderRef = RGB(212, 212, 218);
    } else {
        Rgba8 acc = hasAccent ? rawAccent : Rgba8::Rgb(118, 168, 255);
        if (acc.Luminance() < 0.42f) acc = acc.Lerp(Rgba8::Rgb(166, 217, 255), 0.45f);
        BYTE acAlpha = (BYTE)lroundf(128.0f + oppWeight * 86.0f);
        t.acrylicGradientAbgr = ((DWORD)acAlpha << 24) | 0x00000000u;
        t.bgBase = Rgba8::Rgba(14, 14, 16, 255);
        t.cardBg = Rgba8::Rgba(255, 255, 255, (BYTE)lroundf(12.0f + oppWeight * 10.0f));
        t.rowHover = Rgba8::Rgba(255, 255, 255, 20);
        t.segmentTrack = Rgba8::Rgba(0, 0, 0, (BYTE)lroundf(72.0f + oppWeight * 36.0f));
        t.segmentSelectedBorder = Rgba8::Rgba(255, 255, 255, 44);
        t.divider = Rgba8::Rgba(255, 255, 255, (BYTE)lroundf(26.0f + oppWeight * 12.0f));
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
        t.dangerText = Rgba8::Rgb(255, 140, 146);
        t.topSheen = Rgba8::Rgba(255, 255, 255, 26);
        t.textPrimary = Rgba8::Rgb(243, 245, 250);
        t.textSecondary = Rgba8::Rgb(178, 184, 200);
        t.textMuted = Rgba8::Rgb(133, 140, 160).Lerp(Rgba8::Rgb(178, 184, 200), oppWeight * 0.25f);
        t.statusGood = Rgba8::Rgb(62, 204, 138);
        t.statusWarn = Rgba8::Rgb(255, 192, 48);
        t.statusAlert = Rgba8::Rgb(235, 78, 88);
        t.dwmBorderRef = RGB(42, 42, 46);
    }
    return t;
}

// ===== Software Renderer (32-bit premul BGRA + 2x supersampled GDI text) =====

struct DibSurface {
    HDC dc = NULL;
    HBITMAP bmp = NULL;
    HBITMAP oldBmp = NULL;
    DWORD* bits = NULL;
    int w = 0, h = 0;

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
        if (!bmp || !pBits) { DeleteDC(dc); dc = NULL; return false; }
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

static inline DWORD PackPremul(BYTE r, BYTE g, BYTE b, BYTE a) {
    if (a == 255) return (255u << 24) | ((DWORD)r << 16) | ((DWORD)g << 8) | b;
    float af = a / 255.0f;
    return ((DWORD)a << 24) | ((DWORD)lroundf(r * af) << 16) | ((DWORD)lroundf(g * af) << 8) | (DWORD)lroundf(b * af);
}

static inline DWORD BlendPremul(DWORD dst, Rgba8 src, float cov) {
    float sa = (src.a / 255.0f) * cov;
    if (sa <= 0.001f) return dst;
    float inv = 1.0f - sa;
    float da = ((dst >> 24) & 0xFF) / 255.0f;
    DWORD outA = (DWORD)lroundf(ClampF(sa + da * inv, 0.0f, 1.0f) * 255.0f);
    DWORD outR = (DWORD)lroundf(ClampF(src.r * sa + ((dst >> 16) & 0xFF) * inv, 0.0f, 255.0f));
    DWORD outG = (DWORD)lroundf(ClampF(src.g * sa + ((dst >> 8) & 0xFF) * inv, 0.0f, 255.0f));
    DWORD outB = (DWORD)lroundf(ClampF(src.b * sa + (dst & 0xFF) * inv, 0.0f, 255.0f));
    return (outA << 24) | (outR << 16) | (outG << 8) | outB;
}

class FrostedCanvas {
public:
    DibSurface main, scratch;
    bool hasClip = false;
    TrayRect clip = {};

    bool Ensure(HDC refDc, int w, int h) {
        if (main.w != w || main.h != h) {
            if (!main.Create(refDc, w, h)) return false;
        }
        int reqScrW = (w * TEXT_SUPERSAMPLE < 960) ? 960 : w * TEXT_SUPERSAMPLE;
        if (scratch.w < reqScrW || scratch.h < 144) {
            if (!scratch.Create(refDc, reqScrW, 144)) return false;
        }
        return true;
    }

    void Destroy() { main.Destroy(); scratch.Destroy(); }
    void SetClip(TrayRect r) { hasClip = true; clip = r; }
    void ClearClip() { hasClip = false; }

    void ClipBounds(int x0, int y0, int x1, int y1, int* ox0, int* oy0, int* ox1, int* oy1) const {
        int cx0 = std::max(0, x0), cy0 = std::max(0, y0);
        int cx1 = std::min(main.w, x1), cy1 = std::min(main.h, y1);
        if (hasClip) {
            cx0 = std::max(cx0, clip.x); cy0 = std::max(cy0, clip.y);
            cx1 = std::min(cx1, clip.Right()); cy1 = std::min(cy1, clip.Bottom());
        }
        *ox0 = cx0; *oy0 = cy0; *ox1 = cx1; *oy1 = cy1;
    }

    void ClearFrosted(Rgba8 bg, bool acrylicActive) {
        DWORD px = acrylicActive ? 0x00000000u : PackPremul(bg.r, bg.g, bg.b, 255);
        std::fill(main.bits, main.bits + main.w * main.h, px);
    }

    void FillRect(TrayRect r, Rgba8 c) {
        if (c.a == 0) return;
        int x0, y0, x1, y1; ClipBounds(r.x, r.y, r.Right(), r.Bottom(), &x0, &y0, &x1, &y1);
        for (int y = y0; y < y1; y++) {
            DWORD* row = main.bits + y * main.w;
            for (int x = x0; x < x1; x++) row[x] = BlendPremul(row[x], c, 1.0f);
        }
    }

    void DrawHLine(int lx, int rx, int y, Rgba8 c) { FillRect({ lx, y, rx - lx, 1 }, c); }
    void DrawVLine(int x, int ty, int by, Rgba8 c) { FillRect({ x, ty, 1, by - ty }, c); }

    void FillRoundedRect(TrayRect rect, float radius, Rgba8 c) {
        if (rect.w <= 0 || rect.h <= 0 || c.a == 0) return;
        int x0, y0, x1, y1; ClipBounds(rect.x - 1, rect.y - 1, rect.Right() + 1, rect.Bottom() + 1, &x0, &y0, &x1, &y1);
        float hw = rect.w * 0.5f, hh = rect.h * 0.5f, cx = rect.x + hw, cy = rect.y + hh;
        float r = ClampF(radius, 0.5f, std::min(hw, hh)), bx = hw - r, by = hh - r;
        for (int py = y0; py < y1; py++) {
            float dy = fabsf(py + 0.5f - cy) - by;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float dx = fabsf(px + 0.5f - cx) - bx;
                float ox = std::max(0.0f, dx), oy = std::max(0.0f, dy);
                float sdf = sqrtf(ox * ox + oy * oy) + std::min(0.0f, std::max(dx, dy)) - r;
                float cov = ClampF(0.5f - sdf, 0.0f, 1.0f);
                if (cov > 0.002f) row[px] = BlendPremul(row[px], c, cov);
            }
        }
    }

    void StrokeRoundedRect(TrayRect rect, float radius, float strokeW, Rgba8 c) {
        if (rect.w <= 0 || rect.h <= 0 || c.a == 0) return;
        int x0, y0, x1, y1; ClipBounds(rect.x - 1, rect.y - 1, rect.Right() + 1, rect.Bottom() + 1, &x0, &y0, &x1, &y1);
        float hw = rect.w * 0.5f, hh = rect.h * 0.5f, cx = rect.x + hw, cy = rect.y + hh;
        float r = ClampF(radius, 0.5f, std::min(hw, hh)), bx = hw - r, by = hh - r;
        float halfS = std::max(0.5f, strokeW) * 0.5f;
        for (int py = y0; py < y1; py++) {
            float dy = fabsf(py + 0.5f - cy) - by;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float dx = fabsf(px + 0.5f - cx) - bx;
                float ox = std::max(0.0f, dx), oy = std::max(0.0f, dy);
                float sdf = sqrtf(ox * ox + oy * oy) + std::min(0.0f, std::max(dx, dy)) - r;
                float cov = ClampF(halfS + 0.5f - fabsf(sdf), 0.0f, 1.0f);
                if (cov > 0.002f) row[px] = BlendPremul(row[px], c, cov);
            }
        }
    }

    void FillGlassPill(TrayRect rect, float radius, Rgba8 tint, BYTE edgeA, BYTE centerA, Rgba8 border, Rgba8 topSheen) {
        if (rect.w <= 0 || rect.h <= 0) return;
        int x0, y0, x1, y1; ClipBounds(rect.x - 1, rect.y - 1, rect.Right() + 1, rect.Bottom() + 1, &x0, &y0, &x1, &y1);
        float hw = rect.w * 0.5f, hh = rect.h * 0.5f, cx = rect.x + hw, cy = rect.y + hh;
        float r = ClampF(radius, 0.5f, std::min(hw, hh)), bx = hw - r, by = hh - r;
        float wf = (float)std::max(1, rect.w), hf = (float)std::max(1, rect.h);
        for (int py = y0; py < y1; py++) {
            float dy = fabsf(py + 0.5f - cy) - by;
            float v = ClampF((py + 0.5f - rect.y) / hf, 0.0f, 1.0f);
            float vertLift = (1.0f - v) * (1.0f - v) * 10.0f;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float dx = fabsf(px + 0.5f - cx) - bx;
                float ox = std::max(0.0f, dx), oy = std::max(0.0f, dy);
                float sdf = sqrtf(ox * ox + oy * oy) + std::min(0.0f, std::max(dx, dy)) - r;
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

    void FillCircle(float cx, float cy, float radius, Rgba8 c) {
        if (radius <= 0.0f || c.a == 0) return;
        int x0, y0, x1, y1;
        ClipBounds((int)floorf(cx - radius - 1.0f), (int)floorf(cy - radius - 1.0f),
                   (int)ceilf(cx + radius + 1.0f), (int)ceilf(cy + radius + 1.0f), &x0, &y0, &x1, &y1);
        for (int py = y0; py < y1; py++) {
            float dy = py + 0.5f - cy;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float dx = px + 0.5f - cx;
                float cov = ClampF(radius + 0.5f - sqrtf(dx * dx + dy * dy), 0.0f, 1.0f);
                if (cov > 0.002f) row[px] = BlendPremul(row[px], c, cov);
            }
        }
    }

    void DrawLine(float lx0, float ly0, float lx1, float ly1, float thick, Rgba8 c) {
        if (c.a == 0) return;
        float pad = thick + 1.5f;
        int x0, y0, x1, y1;
        ClipBounds((int)floorf(std::min(lx0, lx1) - pad), (int)floorf(std::min(ly0, ly1) - pad),
                   (int)ceilf(std::max(lx0, lx1) + pad), (int)ceilf(std::max(ly0, ly1) + pad), &x0, &y0, &x1, &y1);
        float dx = lx1 - lx0, dy = ly1 - ly0, lenSq = dx * dx + dy * dy, halfT = thick * 0.5f;
        for (int py = y0; py < y1; py++) {
            float cy = py + 0.5f;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float cx = px + 0.5f;
                float t = lenSq > 1e-5f ? ClampF(((cx - lx0) * dx + (cy - ly0) * dy) / lenSq, 0.0f, 1.0f) : 0.0f;
                float nx = lx0 + t * dx - cx, ny = ly0 + t * dy - cy;
                float cov = ClampF(halfT + 0.5f - sqrtf(nx * nx + ny * ny), 0.0f, 1.0f);
                if (cov > 0.002f) row[px] = BlendPremul(row[px], c, cov);
            }
        }
    }

    void DrawCross(float cx, float cy, float halfSize, float thick, Rgba8 c) {
        DrawLine(cx - halfSize, cy - halfSize, cx + halfSize, cy + halfSize, thick, c);
        DrawLine(cx + halfSize, cy - halfSize, cx - halfSize, cy + halfSize, thick, c);
    }

    void DrawToggleSwitch(TrayRect rect, bool isOn, const FlyoutTheme& t) {
        float r = rect.h * 0.5f;
        if (isOn) {
            FillGlassPill(rect, r, t.glassBtnTint, t.glassBtnHoverEdgeAlpha,
                (BYTE)std::min(255, t.glassBtnHoverCenterAlpha + 40),
                t.glassBtnBorder, Rgba8::Rgba(0, 0, 0, 0));
        } else {
            FillRoundedRect(rect, r, t.switchOffBg);
            StrokeRoundedRect(rect, r, 1.0f, t.switchOffBorder);
        }
        float knobR = rect.h * 0.5f - 2.4f;
        Rgba8 knobCol = t.isLight ? (isOn ? Rgba8::Rgb(255, 255, 255) : Rgba8::Rgb(92, 98, 114)) : (isOn ? t.textPrimary : t.switchKnob);
        FillCircle(isOn ? rect.Right() - r : rect.x + r, rect.y + r, knobR, knobCol);
    }

    void DrawRevealHover(TrayRect rect, float radius, float cursorX, float cursorY, bool inside, bool hovered, const FlyoutTheme& t, int dpi) {
        if (!inside || rect.w <= 0 || rect.h <= 0 || !hovered) return;
        FillRoundedRect(rect, radius, t.isLight ? Rgba8::Rgba(0, 0, 0, 10) : Rgba8::Rgba(255, 255, 255, 14));
        float spotR = (float)MulDiv(104, dpi, 96);
        int x0, y0, x1, y1; ClipBounds(rect.x - 1, rect.y - 1, rect.Right() + 1, rect.Bottom() + 1, &x0, &y0, &x1, &y1);
        float hw = rect.w * 0.5f, hh = rect.h * 0.5f, cx = rect.x + hw, cy = rect.y + hh;
        float r = ClampF(radius, 0.5f, std::min(hw, hh)), bx = hw - r, by = hh - r;
        float rSq = spotR * spotR;
        Rgba8 glow = t.isLight ? Rgba8::Rgba(0, 0, 0, 22) : Rgba8::Rgba(255, 255, 255, 36);
        for (int py = y0; py < y1; py++) {
            float gdy = py + 0.5f - cursorY, gdy2 = gdy * gdy;
            if (gdy2 >= rSq) continue;
            float dy = fabsf(py + 0.5f - cy) - by;
            DWORD* row = main.bits + py * main.w;
            for (int px = x0; px < x1; px++) {
                float gdx = px + 0.5f - cursorX, d2 = gdx * gdx + gdy2;
                if (d2 >= rSq) continue;
                float dx = fabsf(px + 0.5f - cx) - bx;
                float ox = std::max(0.0f, dx), oy = std::max(0.0f, dy);
                float sdf = sqrtf(ox * ox + oy * oy) + std::min(0.0f, std::max(dx, dy)) - r;
                float cov = ClampF(0.5f - sdf, 0.0f, 1.0f);
                if (cov > 0.002f) {
                    float tt = 1.0f - sqrtf(d2) / spotR;
                    row[px] = BlendPremul(row[px], glow, cov * tt * sqrtf(tt));
                }
            }
        }
        StrokeRoundedRect(rect, radius, 1.0f, t.isLight ? Rgba8::Rgba(0, 0, 0, 42) : Rgba8::Rgba(255, 255, 255, 58));
    }

    void DrawText(const WCHAR* text, HFONT font, Rgba8 color, TrayRect rect, UINT alignFlags = DT_LEFT) {
        if (!text || text[0] == L'\0' || rect.w <= 0 || rect.h <= 0 || color.a == 0) return;
        int len = (int)wcslen(text);
        int w = std::min(rect.w, scratch.w / TEXT_SUPERSAMPLE);
        int h = std::min(rect.h, scratch.h / TEXT_SUPERSAMPLE);
        if (w <= 0 || h <= 0) return;
        int sw = w * TEXT_SUPERSAMPLE, sh = h * TEXT_SUPERSAMPLE;
        for (int sy = 0; sy < sh; sy++) memset(scratch.bits + sy * scratch.w, 0, (size_t)sw * sizeof(DWORD));
        RECT rc = { 0, 0, sw, sh };
        HGDIOBJ prev = SelectObject(scratch.dc, font);
        SetBkMode(scratch.dc, TRANSPARENT);
        SetTextColor(scratch.dc, RGB(255, 255, 255));
        ::DrawTextW(scratch.dc, text, len, &rc, alignFlags | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        SelectObject(scratch.dc, prev);

        int dx0, dy0, dx1, dy1; ClipBounds(rect.x, rect.y, rect.x + w, rect.y + h, &dx0, &dy0, &dx1, &dy1);
        for (int dy = dy0; dy < dy1; dy++) {
            int sy = dy - rect.y;
            DWORD* s0 = scratch.bits + (sy * 2) * scratch.w;
            DWORD* s1 = scratch.bits + (sy * 2 + 1) * scratch.w;
            DWORD* dRow = main.bits + dy * main.w;
            for (int dx = dx0; dx < dx1; dx++) {
                int x2 = (dx - rect.x) * 2;
                DWORD g = ((s0[x2] >> 8) & 0xFF) + ((s0[x2 + 1] >> 8) & 0xFF) +
                          ((s1[x2] >> 8) & 0xFF) + ((s1[x2 + 1] >> 8) & 0xFF);
                if (g > 0) dRow[dx] = BlendPremul(dRow[dx], color, g / (4.0f * 255.0f));
            }
        }
    }
};

struct FontSet {
    HFONT titleLg = NULL, title = NULL, body = NULL, small = NULL, micro = NULL;
    HFONT iconLg = NULL, iconMd = NULL, iconSm = NULL;

    static bool FontFileExists(const WCHAR* fileName) {
        WCHAR winDir[MAX_PATH] = {0}, full[MAX_PATH];
        GetWindowsDirectoryW(winDir, MAX_PATH);
        swprintf_s(full, MAX_PATH, L"%s\\Fonts\\%s", winDir, fileName);
        return GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES;
    }

    static HFONT MakeFont(const WCHAR* face, float dip, int dpi, int weight) {
        int h = -(int)lroundf(dip * (std::max(96, dpi) / 96.0f) * TEXT_SUPERSAMPLE);
        if (h > -14) h = -14;
        return CreateFontW(h, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
    }

    void Create(int dpi) {
        Destroy();
        const WCHAR* ui = FontFileExists(L"SegUIVar.ttf") ? L"Segoe UI Variable Text" : L"Segoe UI";
        const WCHAR* ic = FontFileExists(L"SegoeIcons.ttf") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
        titleLg = MakeFont(ui, 14.5f, dpi, FW_SEMIBOLD);
        title   = MakeFont(ui, 12.2f, dpi, FW_SEMIBOLD);
        body    = MakeFont(ui, 11.2f, dpi, FW_NORMAL);
        small   = MakeFont(ui, 10.2f, dpi, FW_NORMAL);
        micro   = MakeFont(ui, 9.0f,  dpi, FW_MEDIUM);
        iconLg  = MakeFont(ic, 13.5f, dpi, FW_NORMAL);
        iconMd  = MakeFont(ic, 11.8f, dpi, FW_NORMAL);
        iconSm  = MakeFont(ic, 9.5f,  dpi, FW_NORMAL);
    }

    void Destroy() {
        auto del = [](HFONT& f) { if (f) { DeleteObject(f); f = NULL; } };
        del(titleLg); del(title); del(body); del(small); del(micro);
        del(iconLg); del(iconMd); del(iconSm);
    }
};

struct AccentPolicy { DWORD AccentState, AccentFlags, GradientColor, AnimationId; };
struct WindowCompositionAttribData { DWORD Attrib; PVOID pvData; SIZE_T cbData; };
struct DwmMargins { int cxLeftWidth, cxRightWidth, cyTopHeight, cyBottomHeight; };
typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
typedef HRESULT (WINAPI *PFN_DwmExtendFrameIntoClientArea)(HWND, const DwmMargins*);
typedef BOOL (WINAPI *PFN_SetWindowCompositionAttribute)(HWND, WindowCompositionAttribData*);

// ===== Lazy COM Start Menu (Kerkenez folder) & Desktop Shortcut Helpers =====

static const GUID kClsidShellLink  = { 0x00021401, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID kIidIShellLinkW  = { 0x000214F9, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID kIidIPersistFile = { 0x0000010B, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };

static bool GetStartMenuKerkenezDir(WCHAR* outDir, DWORD maxLen) {
    WCHAR programsDir[MAX_PATH] = {0};
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, SHGFP_TYPE_CURRENT, programsDir))) {
        return false;
    }
    return swprintf_s(outDir, maxLen, L"%s\\Kerkenez", programsDir) > 0;
}

static bool GetStartMenuShortcutPath(WCHAR* outPath, DWORD maxLen) {
    WCHAR startDir[MAX_PATH] = {0};
    if (!GetStartMenuKerkenezDir(startDir, MAX_PATH)) return false;
    return swprintf_s(outPath, maxLen, L"%s\\Kerkenez Peripheral.lnk", startDir) > 0;
}

static bool GetDesktopShortcutPath(WCHAR* outPath, DWORD maxLen) {
    WCHAR deskDir[MAX_PATH] = {0};
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, SHGFP_TYPE_CURRENT, deskDir))) {
        return false;
    }
    return swprintf_s(outPath, maxLen, L"%s\\Kerkenez Peripheral.lnk", deskDir) > 0;
}

static bool AreBothShortcutsPresent() {
    WCHAR smPath[MAX_PATH] = {0}, dkPath[MAX_PATH] = {0};
    if (!GetStartMenuShortcutPath(smPath, MAX_PATH) || !GetDesktopShortcutPath(dkPath, MAX_PATH)) {
        return false;
    }
    DWORD smAttr = GetFileAttributesW(smPath);
    DWORD dkAttr = GetFileAttributesW(dkPath);
    return (smAttr != INVALID_FILE_ATTRIBUTES) && (dkAttr != INVALID_FILE_ATTRIBUTES);
}

static bool CreateSingleLnkFile(const WCHAR* lnkPath, const WCHAR* targetExe, const WCHAR* workDir, const WCHAR* desc) {
    HMODULE hOle32 = LoadLibraryW(L"ole32.dll");
    if (!hOle32) return false;

    typedef HRESULT (WINAPI *PFN_CoInitializeEx)(LPVOID, DWORD);
    typedef HRESULT (WINAPI *PFN_CoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
    typedef void (WINAPI *PFN_CoUninitialize)(void);

    auto pCoInit   = (PFN_CoInitializeEx)GetProcAddress(hOle32, "CoInitializeEx");
    auto pCoCreate = (PFN_CoCreateInstance)GetProcAddress(hOle32, "CoCreateInstance");
    auto pCoUninit = (PFN_CoUninitialize)GetProcAddress(hOle32, "CoUninitialize");
    if (!pCoInit || !pCoCreate || !pCoUninit) {
        FreeLibrary(hOle32);
        return false;
    }

    HRESULT hrInit = pCoInit(NULL, COINIT_APARTMENTTHREADED);
    bool shouldUninit = SUCCEEDED(hrInit);
    bool ok = false;

    if (SUCCEEDED(hrInit) || hrInit == RPC_E_CHANGED_MODE) {
        IShellLinkW* psl = NULL;
        if (SUCCEEDED(pCoCreate(kClsidShellLink, NULL, CLSCTX_INPROC_SERVER, kIidIShellLinkW, (LPVOID*)&psl)) && psl) {
            psl->SetPath(targetExe);
            if (workDir && workDir[0] != L'\0') psl->SetWorkingDirectory(workDir);
            if (desc && desc[0] != L'\0') psl->SetDescription(desc);
            psl->SetIconLocation(targetExe, 0);

            IPersistFile* ppf = NULL;
            if (SUCCEEDED(psl->QueryInterface(kIidIPersistFile, (LPVOID*)&ppf)) && ppf) {
                ok = SUCCEEDED(ppf->Save(lnkPath, TRUE));
                ppf->Release();
            }
            psl->Release();
        }
    }

    if (shouldUninit) pCoUninit();
    FreeLibrary(hOle32);
    return ok;
}

static bool CreateStartMenuAndDesktopShortcuts(WCHAR* outMsg, DWORD outMsgLen) {
    WCHAR exePath[MAX_PATH] = {0};
    if (!ReadRegisteredAppPath(exePath, MAX_PATH) || exePath[0] == L'\0') {
        GetModuleFileNameW(NULL, exePath, MAX_PATH);
    }
    if (exePath[0] == L'\0' || GetFileAttributesW(exePath) == INVALID_FILE_ATTRIBUTES) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, outMsgLen, L"Could not locate app executable.");
        return false;
    }

    WCHAR workDir[MAX_PATH] = {0};
    wcsncpy_s(workDir, MAX_PATH, exePath, _TRUNCATE);
    WCHAR* lastSlash = wcsrchr(workDir, L'\\');
    if (lastSlash) *lastSlash = L'\0';

    WCHAR startDir[MAX_PATH] = {0}, smPath[MAX_PATH] = {0}, dkPath[MAX_PATH] = {0};
    bool okSm = false, okDk = false;

    if (GetStartMenuKerkenezDir(startDir, MAX_PATH) && GetStartMenuShortcutPath(smPath, MAX_PATH)) {
        CreateDirectoryW(startDir, NULL);
        okSm = CreateSingleLnkFile(smPath, exePath, workDir, L"KerkenezPeripheral - Wireless Peripheral Battery Monitor");
    }
    if (GetDesktopShortcutPath(dkPath, MAX_PATH)) {
        okDk = CreateSingleLnkFile(dkPath, exePath, workDir, L"KerkenezPeripheral - Wireless Peripheral Battery Monitor");
    }

    // Clean up legacy top-level Start Menu shortcut if it exists
    WCHAR programsDir[MAX_PATH] = {0};
    if (okSm && SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, SHGFP_TYPE_CURRENT, programsDir))) {
        WCHAR legacySm[MAX_PATH] = {0};
        if (swprintf_s(legacySm, MAX_PATH, L"%s\\Kerkenez Peripheral.lnk", programsDir) > 0 &&
            GetFileAttributesW(legacySm) != INVALID_FILE_ATTRIBUTES) {
            DeleteFileW(legacySm);
        }
    }

    if (outMsg && outMsgLen > 0) {
        if (okSm && okDk) wcscpy_s(outMsg, outMsgLen, L"Created in Start Menu\\Kerkenez & Desktop.");
        else if (okSm) wcscpy_s(outMsg, outMsgLen, L"Start Menu\\Kerkenez created; Desktop failed.");
        else if (okDk) wcscpy_s(outMsg, outMsgLen, L"Desktop created; Start Menu\\Kerkenez failed.");
        else wcscpy_s(outMsg, outMsgLen, L"Failed to create shortcuts.");
    }
    return okSm && okDk;
}

enum FlyoutTab { TAB_DEVICES = 0, TAB_SETTINGS = 1 };
enum HitKind {
    HIT_NONE = 0,
    HIT_HEADER_REFRESH, HIT_TAB_DEVICES, HIT_TAB_SETTINGS, HIT_BOTTOM_CLOSE,
    HIT_CLEAR_DEVICES, HIT_HIDDEN_BAR, HIT_DEVICE_ROW,
    HIT_DEV_RENAME, HIT_DEV_IGNORE, HIT_DEV_HIDE, HIT_DEV_HIDE_CONFIRM, HIT_DEV_HIDE_CANCEL,
    HIT_RENAME_INPUT, HIT_RENAME_SAVE, HIT_RENAME_RESET, HIT_RENAME_CANCEL,
    HIT_CLI_ACTION, HIT_THEME_SEG, HIT_INTERVAL_SEG, HIT_LOW_MINUS, HIT_LOW_PLUS,
    HIT_AUTOSTART_TOGGLE, HIT_CREATE_SHORTCUTS, HIT_OPEN_CONFIG, HIT_HIDDEN_HEADER, HIT_UNHIDE_BTN
};
struct HitRegion { HitKind kind; TrayRect bounds; int index; std::wstring devId; };

struct CliJobResult { bool ok; WCHAR msg[256]; };
static volatile LONG g_cliRunning = 0;
static volatile LONG g_syncRunning = 0;
static CRITICAL_SECTION g_cliLock;
static CliJobResult g_cliResult = { false, {0} };
static bool g_hasCliResult = false;
static HWND g_flyoutHwnd = NULL;

struct FlyoutApp {
    HWND hwnd = NULL;
    HMODULE hDwmapi = NULL;
    AppConfig config = { DEFAULT_REFRESH_INTERVAL_MS, DEFAULT_LOW_ALERT_PCT, THEME_SYSTEM };
    bool autoStart = false;
    PeripheralDevice devices[MAX_TRACKED_DEVICES] = {};
    int deviceCount = 0;

    BackdropSample backdropSample = {};
    FlyoutTheme theme = {};
    bool acrylicActive = false;
    int dpi = 96, widthPx = 0, heightPx = 0;
    FontSet fonts;
    FrostedCanvas canvas;
    std::vector<HitRegion> hits;

    FlyoutTab activeTab = TAB_DEVICES;
    bool clearArmed = false;

    std::wstring expandedDevId;
    float devExpandAnim = 0.0f, devExpandTarget = 0.0f;
    bool renameMode = false, hideConfirmMode = false;
    std::wstring renameText;

    bool hiddenExpanded = false;
    float hiddenExpandAnim = 0.0f, hiddenExpandTarget = 0.0f;

    CliInstallState cliState = CLI_NOT_INSTALLED;
    WCHAR cliInstalledVer[64] = {0};
    WCHAR cliStatusMsg[256] = {0};
    bool cliStatusErr = false;

    bool shortcutsExist = false;
    WCHAR shortcutStatusMsg[160] = {0};
    bool shortcutStatusErr = false;

    float devicesScrollPx = 0.0f, devicesTargetScrollPx = 0.0f, devicesMaxScrollPx = 0.0f;
    float settingsScrollPx = 0.0f, settingsTargetScrollPx = 0.0f, settingsMaxScrollPx = 0.0f;
    float closeHoverAnim = 0.0f, closeHoverTarget = 0.0f;
    bool syncInFlight = false;
    ULONGLONG syncStartedTick = 0;
    float syncFadeAnim = 0.0f;
    bool animRunning = false;
    DWORD lastAnimTick = 0;

    HitKind hoverKind = HIT_NONE;
    int hoverIndex = -1;
    std::wstring hoverDevId;
    int pointerX = -1, pointerY = -1;
    bool pointerInside = false, mouseTracked = false;
    bool closing = false;

    int S(int dip) const { return MulDiv(dip, dpi, 96); }

    void RefreshData() {
        std::string resp;
        StateSnapshotMeta meta = {};
        if (SendIpcCommand("STATUS", &resp, 1500) == IPC_OK &&
            ParseStateJson(resp.c_str(), resp.size(), &config, devices, &deviceCount, MAX_TRACKED_DEVICES, &meta)) {
            // Got live daemon state
        } else {
            LoadConfigAndDevices(&config, devices, &deviceCount, MAX_TRACKED_DEVICES);
            LoadStateSnapshot(&config, devices, &deviceCount, MAX_TRACKED_DEVICES, &meta);
        }
        autoStart = IsAutoStartEnabled();
        cliState = GetCliInstallState(cliInstalledVer, 64);
        shortcutsExist = AreBothShortcutsPresent();

        if (!expandedDevId.empty()) {
            bool visible = false;
            for (int i = 0; i < deviceCount; i++) {
                if (!devices[i].isHidden && wcscmp(devices[i].persistentId, expandedDevId.c_str()) == 0) { visible = true; break; }
            }
            if (!visible) { expandedDevId.clear(); devExpandTarget = 0.0f; renameMode = false; hideConfirmMode = false; }
        }
    }

    void ApplyAcrylicFrame() {
        if (!hDwmapi) hDwmapi = LoadLibraryW(L"dwmapi.dll");
        if (!hDwmapi) { acrylicActive = false; return; }
        auto fnSetAttr = (PFN_DwmSetWindowAttribute)GetProcAddress(hDwmapi, "DwmSetWindowAttribute");
        auto fnExtend  = (PFN_DwmExtendFrameIntoClientArea)GetProcAddress(hDwmapi, "DwmExtendFrameIntoClientArea");
        HMODULE hUser  = GetModuleHandleW(L"user32.dll");
        auto fnSwca    = hUser ? (PFN_SetWindowCompositionAttribute)GetProcAddress(hUser, "SetWindowCompositionAttribute") : NULL;
        if (fnSetAttr) {
            int dark = theme.isLight ? 0 : 1, round = 2;
            fnSetAttr(hwnd, 20, &dark, sizeof(dark));
            fnSetAttr(hwnd, 33, &round, sizeof(round));
            fnSetAttr(hwnd, 34, &theme.dwmBorderRef, sizeof(theme.dwmBorderRef));
        }
        if (!theme.enableTransparency) { acrylicActive = false; return; }
        if (fnExtend) { DwmMargins m = { -1, -1, -1, -1 }; fnExtend(hwnd, &m); }
        if (fnSwca) {
            AccentPolicy policy = { 4, 0, theme.acrylicGradientAbgr, 0 };
            WindowCompositionAttribData data = { 19, &policy, sizeof(policy) };
            if (fnSwca(hwnd, &data)) { acrylicActive = true; return; }
        }
        if (fnSetAttr) {
            int bd = 3;
            acrylicActive = SUCCEEDED(fnSetAttr(hwnd, 38, &bd, sizeof(bd)));
        }
    }

    int GetExpandedDrawerDip() const { return renameMode ? 68 : (hideConfirmMode ? 46 : 38); }

    bool IsSyncHolding() const {
        return syncInFlight || (syncStartedTick != 0 && (GetTickCount64() - syncStartedTick) < SYNC_MIN_DISPLAY_MS);
    }

    void ScheduleAnim() {
        closeHoverTarget = (hoverKind == HIT_BOTTOM_CLOSE) ? 1.0f : 0.0f;
        devExpandTarget = expandedDevId.empty() ? 0.0f : 1.0f;
        hiddenExpandTarget = hiddenExpanded ? 1.0f : 0.0f;
        bool need = fabsf(closeHoverAnim - closeHoverTarget) >= 0.005f ||
                    fabsf(devExpandAnim - devExpandTarget) >= 0.005f ||
                    fabsf(hiddenExpandAnim - hiddenExpandTarget) >= 0.005f ||
                    fabsf(devicesScrollPx - devicesTargetScrollPx) >= 0.5f ||
                    fabsf(settingsScrollPx - settingsTargetScrollPx) >= 0.5f ||
                    IsSyncHolding() ||
                    syncFadeAnim >= 0.005f;
        if (need && !animRunning && hwnd) {
            lastAnimTick = GetTickCount();
            animRunning = (SetTimer(hwnd, TIMER_ANIM_ID, 16, NULL) != 0);
        }
    }

    static float Step(float c, float t, float k, float eps) {
        float d = t - c;
        return (fabsf(d) <= eps) ? t : (c + d * k);
    }

    void StepAnimations() {
        DWORD now = GetTickCount();
        float dt = ClampF((float)(now - lastAnimTick), 1.0f, 100.0f);
        lastAnimTick = now;
        float cs = dt / 200.0f;
        if (closeHoverAnim < closeHoverTarget) closeHoverAnim = std::min(closeHoverTarget, closeHoverAnim + cs);
        else if (closeHoverAnim > closeHoverTarget) closeHoverAnim = std::max(closeHoverTarget, closeHoverAnim - cs);
        float k = 1.0f - expf(-dt * 0.018f);
        devExpandAnim = Step(devExpandAnim, devExpandTarget, k, 0.006f);
        hiddenExpandAnim = Step(hiddenExpandAnim, hiddenExpandTarget, k, 0.006f);
        devicesScrollPx = Step(devicesScrollPx, devicesTargetScrollPx, k, 0.5f);
        settingsScrollPx = Step(settingsScrollPx, settingsTargetScrollPx, k, 0.5f);
        if (IsSyncHolding()) {
            syncFadeAnim = 1.0f;
        } else if (syncFadeAnim > 0.0f) {
            syncFadeAnim = std::max(0.0f, syncFadeAnim - dt / 220.0f);
            if (syncFadeAnim <= 0.0f) syncStartedTick = 0;
        }
        bool still = fabsf(closeHoverAnim - closeHoverTarget) >= 0.005f ||
                     fabsf(devExpandAnim - devExpandTarget) >= 0.005f ||
                     fabsf(hiddenExpandAnim - hiddenExpandTarget) >= 0.005f ||
                     fabsf(devicesScrollPx - devicesTargetScrollPx) >= 0.5f ||
                     fabsf(settingsScrollPx - settingsTargetScrollPx) >= 0.5f ||
                     IsSyncHolding() ||
                     syncFadeAnim >= 0.005f;
        if (!still && animRunning && hwnd) { KillTimer(hwnd, TIMER_ANIM_ID); animRunning = false; }
        RenderAndInvalidate();
    }

    bool IsHovered(HitKind k, int idx = -1, const WCHAR* devId = NULL) const {
        if (hoverKind != k) return false;
        if (idx >= 0 && hoverIndex != idx) return false;
        if (devId && _wcsicmp(hoverDevId.c_str(), devId) != 0) return false;
        return true;
    }

    void AddHit(HitKind k, TrayRect r, int idx = -1, const WCHAR* devId = NULL) {
        hits.push_back({ k, r, idx, devId ? std::wstring(devId) : std::wstring() });
    }

    void DrawGlassBtn(TrayRect r, float rad, bool hov, const WCHAR* label, HFONT font, bool danger = false, bool accentTint = false) {
        Rgba8 tint = danger ? theme.dangerTint : (accentTint ? theme.accent : theme.glassBtnTint);
        Rgba8 border = danger ? theme.dangerTint.WithAlpha(110) : theme.glassBtnBorder.WithAlpha(hov ? 120 : 54);
        canvas.FillGlassPill(r, rad, tint,
            hov ? theme.glassBtnHoverEdgeAlpha : theme.glassBtnEdgeAlpha,
            hov ? theme.glassBtnHoverCenterAlpha : theme.glassBtnCenterAlpha,
            border, theme.topSheen);
        canvas.DrawRevealHover(r, rad, (float)pointerX, (float)pointerY, pointerInside, hov, theme, dpi);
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
        if (d->currentBattery <= config.lowAlertPct) return theme.statusAlert;
        if (d->currentBattery <= 40) return theme.statusWarn;
        return theme.statusGood;
    }

    static bool FormatAwakeDurationW(DWORD sec, WCHAR* out, size_t maxLen) {
        if (!out || maxLen == 0) return false;
        out[0] = L'\0';
        if (sec < 60u) return false;
        if (sec < 3600u) {
            swprintf_s(out, maxLen, L"%lum", (unsigned long)(sec / 60u));
        } else if (sec < 86400u) {
            swprintf_s(out, maxLen, L"%luh", (unsigned long)(sec / 3600u));
        } else {
            unsigned long days = (unsigned long)(sec / 86400u);
            unsigned long hrs = (unsigned long)((sec % 86400u) / 3600u);
            if (hrs > 0) swprintf_s(out, maxLen, L"%lud %luh", days, hrs);
            else swprintf_s(out, maxLen, L"%lud", days);
        }
        return true;
    }

    static void FormatEstimatedRemainingW(int minutes, WCHAR* out, size_t maxLen) {
        if (!out || maxLen == 0) return;
        if (minutes < 0) {
            wcscpy_s(out, maxLen, L"~");
            return;
        }
        if (minutes >= 1440) {
            int days = (minutes + 720) / 1440;
            if (days < 1) days = 1;
            if (days == 1) wcscpy_s(out, maxLen, L"~1 day");
            else swprintf_s(out, maxLen, L"~%d days", days);
            return;
        }
        if (minutes >= 60) {
            int hrs = (minutes + 30) / 60;
            if (hrs >= 24) { wcscpy_s(out, maxLen, L"~1 day"); return; }
            if (hrs <= 1) wcscpy_s(out, maxLen, L"~1 hr");
            else swprintf_s(out, maxLen, L"~%d hrs", hrs);
            return;
        }
        int rounded = ((minutes + 2) / 5) * 5;
        if (rounded < 5) rounded = 5;
        if (rounded >= 60) { wcscpy_s(out, maxLen, L"~1 hr"); return; }
        swprintf_s(out, maxLen, L"~%d min", rounded);
    }

    void RenderDevicesTab(TrayRect body) {
        std::vector<const PeripheralDevice*> visible;
        int hiddenCount = 0;
        for (int i = 0; i < deviceCount; i++) {
            if (devices[i].isHidden) hiddenCount++;
            else visible.push_back(&devices[i]);
        }

        canvas.DrawText(L"Devices", fonts.titleLg, theme.textPrimary, { body.x + S(12), body.y + S(4), S(62), S(26) }, DT_LEFT);
        if (syncFadeAnim < 0.99f) {
            WCHAR cntStr[64];
            swprintf_s(cntStr, 64, L"%d tracked", (int)visible.size());
            Rgba8 cntCol = theme.textMuted.WithAlpha((BYTE)lroundf(theme.textMuted.a * (1.0f - syncFadeAnim)));
            canvas.DrawText(cntStr, fonts.micro, cntCol, { body.x + S(74), body.y + S(7), S(76), S(22) }, DT_LEFT);
        }
        if (syncFadeAnim > 0.01f) {
            int pillW = S(78), pillH = S(21);
            TrayRect syncPill = { body.x + (body.w - pillW) / 2, body.y + S(7), pillW, pillH };
            canvas.FillRoundedRect(syncPill, (float)S(10), theme.accent.WithAlpha((BYTE)lroundf(34.0f * syncFadeAnim)));
            canvas.StrokeRoundedRect(syncPill, (float)S(10), 1.0f, theme.accent.WithAlpha((BYTE)lroundf(92.0f * syncFadeAnim)));
            static const WCHAR* kSyncLabels[3] = { L"Syncing.", L"Syncing..", L"Syncing..." };
            int phase = (syncStartedTick != 0) ? (int)(((GetTickCount64() - syncStartedTick) / 300) % 3) : 2;
            canvas.DrawText(kSyncLabels[phase], fonts.micro, theme.accent.WithAlpha((BYTE)lroundf(255.0f * syncFadeAnim)), syncPill, DT_CENTER);
        }

        if (!visible.empty() || hiddenCount > 0) {
            TrayRect clearBtn = { body.Right() - S(12) - S(clearArmed ? 92 : 66), body.y + S(7), S(clearArmed ? 92 : 66), S(21) };
            DrawGlassBtn(clearBtn, (float)S(5), IsHovered(HIT_CLEAR_DEVICES), clearArmed ? L"Confirm Clear" : L"Clear List", fonts.micro, clearArmed);
            AddHit(HIT_CLEAR_DEVICES, clearBtn);
        }

        int warnReserve = (hiddenCount > 0) ? S(34) : S(6);
        TrayRect vp = { body.x, body.y + S(34), body.w, body.h - S(34) - warnReserve };

        int totalH = S(2);
        for (size_t i = 0; i < visible.size(); i++) {
            bool isExp = (!expandedDevId.empty() && wcscmp(visible[i]->persistentId, expandedDevId.c_str()) == 0);
            int ch = S(54) + ((isExp && devExpandAnim > 0.005f) ? (int)lroundf(S(GetExpandedDrawerDip()) * devExpandAnim) : 0);
            totalH += ch + S(6);
        }
        devicesMaxScrollPx = (float)std::max(0, totalH - vp.h);
        devicesTargetScrollPx = ClampF(devicesTargetScrollPx, 0.0f, devicesMaxScrollPx);
        devicesScrollPx = ClampF(devicesScrollPx, 0.0f, devicesMaxScrollPx);

        canvas.SetClip(vp);
        if (visible.empty()) {
            TrayRect ec = { vp.x + S(12), vp.y + S(6), vp.w - S(24), S(62) };
            canvas.FillRoundedRect(ec, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(ec, (float)S(8), 1.0f, theme.divider);
            canvas.DrawText(L"No visible devices.", fonts.body, theme.textSecondary, { ec.x + S(10), ec.y + S(12), ec.w - S(20), S(20) }, DT_CENTER);
            canvas.DrawText(L"Refresh or unhide in Settings.", fonts.micro, theme.textMuted, { ec.x + S(10), ec.y + S(32), ec.w - S(20), S(18) }, DT_CENTER);
        } else {
            int curY = vp.y + S(2) - (int)lroundf(devicesScrollPx);
            for (size_t i = 0; i < visible.size(); i++) {
                const PeripheralDevice* d = visible[i];
                bool isExp = (!expandedDevId.empty() && wcscmp(d->persistentId, expandedDevId.c_str()) == 0);
                int baseH = S(54);
                int drawerH = (isExp && devExpandAnim > 0.005f) ? (int)lroundf(S(GetExpandedDrawerDip()) * devExpandAnim) : 0;
                int cardH = baseH + drawerH;

                TrayRect card = { vp.x + S(12), curY, vp.w - S(24), cardH };
                TrayRect row = { card.x, card.y, card.w, baseH };

                if (card.Bottom() >= vp.y && card.y <= vp.Bottom()) {
                    canvas.FillRoundedRect(card, (float)S(8), theme.cardBg);
                    canvas.StrokeRoundedRect(card, (float)S(8), 1.0f, isExp ? theme.glassBtnBorder : theme.divider);
                    if (IsHovered(HIT_DEVICE_ROW, (int)i, d->persistentId)) {
                        canvas.DrawRevealHover(row, (float)S(8), (float)pointerX, (float)pointerY, pointerInside, true, theme, dpi);
                    }

                    TrayRect iconBox = { row.x + S(9), row.y + S(13), S(28), S(28) };
                    canvas.FillCircle(iconBox.x + iconBox.w * 0.5f, iconBox.y + iconBox.h * 0.5f, iconBox.w * 0.5f, theme.accent.WithAlpha(d->isConnected ? 42 : 20));
                    canvas.DrawText(GetDeviceGlyph(d->type), fonts.iconMd, d->isConnected ? theme.accent : theme.textMuted, iconBox, DT_CENTER);

                    int nameX = row.x + S(44);
                    int nameW = row.w - S(44) - S(84);
                    canvas.DrawText(GetDeviceDisplayName(d), fonts.body, d->isIgnored ? theme.textMuted : theme.textPrimary,
                        { nameX, row.y + S(8), nameW, S(18) }, DT_LEFT | DT_END_ELLIPSIS);

                    const WCHAR* protoW = (d->protocol == PROTOCOL_KEYCHRON) ? L"Keychron" :
                                          (d->protocol == PROTOCOL_BLE_GATT) ? L"BLE" :
                                          (d->protocol == PROTOCOL_STANDARD_HID) ? L"HID" : L"Razer";
                    const WCHAR* stateW = !d->isConnected ? L"Disconnected" :
                                          (d->chargingState == CHARGING_CHARGING) ? L"Charging" :
                                          (d->isCached || d->currentBattery < 0) ? L"Sleep" : L"Awake";
                    WCHAR sub[96];
                    if (d->isIgnored) {
                        swprintf_s(sub, 96, L"%s \u00B7 %s \u00B7 Ignored", protoW, stateW);
                    } else if (d->isConnected && d->chargingState != CHARGING_CHARGING && !d->isCached && d->currentBattery >= 0) {
                        WCHAR awakeW[32];
                        if (FormatAwakeDurationW(d->awakeSeconds, awakeW, 32)) {
                            swprintf_s(sub, 96, L"%s \u00B7 %s \u00B7 %s", protoW, stateW, awakeW);
                        } else {
                            swprintf_s(sub, 96, L"%s \u00B7 %s", protoW, stateW);
                        }
                    } else {
                        swprintf_s(sub, 96, L"%s \u00B7 %s", protoW, stateW);
                    }
                    canvas.DrawText(sub, fonts.micro, theme.textMuted, { nameX, row.y + S(27), nameW, S(16) }, DT_LEFT | DT_END_ELLIPSIS);

                    Rgba8 batCol = GetBatteryColor(d);
                    int displayBat = (d->currentBattery >= 0) ? d->currentBattery : d->lastBattery;
                    WCHAR batTxt[16];
                    if (d->isConnected && d->currentBattery >= 0) swprintf_s(batTxt, 16, L"%d%%", d->currentBattery);
                    else if (displayBat > 0) swprintf_s(batTxt, 16, L"%d%%", displayBat);
                    else wcscpy_s(batTxt, 16, L"--%");
                    canvas.DrawText(batTxt, fonts.title, batCol, { row.Right() - S(72), row.y + S(6), S(48), S(19) }, DT_RIGHT);

                    TrayRect barTrack = { row.Right() - S(68), row.y + S(28), S(44), S(4) };
                    canvas.FillRoundedRect(barTrack, 2.0f, theme.segmentTrack);
                    if (displayBat > 0) {
                        int fillW = std::max(S(3), (int)lroundf(barTrack.w * ClampF(displayBat / 100.0f, 0.0f, 1.0f)));
                        canvas.FillRoundedRect({ barTrack.x, barTrack.y, fillW, barTrack.h }, 2.0f, batCol);
                    }

                    if (d->isConnected && !d->isIgnored && d->chargingState != CHARGING_CHARGING) {
                        WCHAR estW[32];
                        FormatEstimatedRemainingW(d->estimatedRemainingMinutes, estW, 32);
                        canvas.DrawText(estW, fonts.micro, theme.textMuted, { row.Right() - S(82), row.y + S(35), S(58), S(14) }, DT_RIGHT);
                    }

                    canvas.DrawText(isExp ? L"\uE70E" : L"\uE70D", fonts.iconSm, theme.textMuted,
                        { row.Right() - S(20), row.y + S(17), S(14), S(20) }, DT_CENTER);

                    TrayRect cRow = row;
                    if (cRow.y < vp.y) { cRow.h -= (vp.y - cRow.y); cRow.y = vp.y; }
                    if (cRow.Bottom() > vp.Bottom()) cRow.h = vp.Bottom() - cRow.y;
                    if (cRow.h > 0) AddHit(HIT_DEVICE_ROW, cRow, (int)i, d->persistentId);

                    if (drawerH > 2) {
                        TrayRect dr = { card.x, row.Bottom(), card.w, drawerH };
                        int cy0 = std::max(vp.y, dr.y), cy1 = std::min(vp.Bottom(), dr.Bottom());
                        if (cy1 > cy0) {
                            canvas.SetClip({ vp.x, cy0, vp.w, cy1 - cy0 });
                            canvas.DrawHLine(dr.x + S(8), dr.Right() - S(8), dr.y, theme.divider);

                            if (renameMode && isExp) {
                                TrayRect inp = { dr.x + S(8), dr.y + S(7), dr.w - S(16), S(25) };
                                canvas.FillRoundedRect(inp, (float)S(5), theme.segmentTrack);
                                canvas.StrokeRoundedRect(inp, (float)S(5), 1.0f, theme.accent);
                                if (renameText.empty()) canvas.DrawText(L"Custom name\u2026", fonts.small, theme.textMuted, { inp.x + S(8), inp.y, inp.w - S(16), inp.h }, DT_LEFT);
                                else {
                                    std::wstring wc = renameText + L"|";
                                    canvas.DrawText(wc.c_str(), fonts.small, theme.textPrimary, { inp.x + S(8), inp.y, inp.w - S(16), inp.h }, DT_LEFT | DT_END_ELLIPSIS);
                                }
                                AddHit(HIT_RENAME_INPUT, inp, (int)i, d->persistentId);

                                int by = dr.y + S(38), gap = S(6), bw = (dr.w - S(16) - gap * 2) / 3;
                                TrayRect bS = { dr.x + S(8), by, bw, S(23) };
                                TrayRect bR = { bS.Right() + gap, by, bw, S(23) };
                                TrayRect bC = { bR.Right() + gap, by, dr.Right() - S(8) - (bR.Right() + gap), S(23) };
                                DrawGlassBtn(bS, (float)S(5), IsHovered(HIT_RENAME_SAVE), L"Save", fonts.micro, false, true);
                                DrawGlassBtn(bR, (float)S(5), IsHovered(HIT_RENAME_RESET), L"Reset", fonts.micro);
                                DrawGlassBtn(bC, (float)S(5), IsHovered(HIT_RENAME_CANCEL), L"Cancel", fonts.micro);
                                if (devExpandAnim > 0.7f) {
                                    AddHit(HIT_RENAME_SAVE, bS, (int)i, d->persistentId);
                                    AddHit(HIT_RENAME_RESET, bR, (int)i, d->persistentId);
                                    AddHit(HIT_RENAME_CANCEL, bC, (int)i, d->persistentId);
                                }
                            } else if (hideConfirmMode && isExp) {
                                canvas.DrawText(L"Hide this device?", fonts.small, theme.dangerText, { dr.x + S(10), dr.y + S(12), S(108), S(22) }, DT_LEFT);
                                TrayRect bC = { dr.Right() - S(8) - S(58), dr.y + S(11), S(58), S(24) };
                                TrayRect bH = { bC.x - S(6) - S(82), dr.y + S(11), S(82), S(24) };
                                DrawGlassBtn(bH, (float)S(5), IsHovered(HIT_DEV_HIDE_CONFIRM), L"Confirm Hide", fonts.micro, true);
                                DrawGlassBtn(bC, (float)S(5), IsHovered(HIT_DEV_HIDE_CANCEL), L"Cancel", fonts.micro);
                                if (devExpandAnim > 0.7f) {
                                    AddHit(HIT_DEV_HIDE_CONFIRM, bH, (int)i, d->persistentId);
                                    AddHit(HIT_DEV_HIDE_CANCEL, bC, (int)i, d->persistentId);
                                }
                            } else if (isExp) {
                                int gap = S(6), bw = (dr.w - S(16) - gap * 2) / 3, by = dr.y + S(7);
                                TrayRect bRen = { dr.x + S(8), by, bw, S(24) };
                                TrayRect bIgn = { bRen.Right() + gap, by, bw, S(24) };
                                TrayRect bHid = { bIgn.Right() + gap, by, dr.Right() - S(8) - (bIgn.Right() + gap), S(24) };
                                DrawGlassBtn(bRen, (float)S(5), IsHovered(HIT_DEV_RENAME), L"Rename", fonts.micro);
                                DrawGlassBtn(bIgn, (float)S(5), IsHovered(HIT_DEV_IGNORE), d->isIgnored ? L"Unignore" : L"Ignore", fonts.micro);
                                DrawGlassBtn(bHid, (float)S(5), IsHovered(HIT_DEV_HIDE), L"Hide", fonts.micro, true);
                                if (devExpandAnim > 0.7f) {
                                    AddHit(HIT_DEV_RENAME, bRen, (int)i, d->persistentId);
                                    AddHit(HIT_DEV_IGNORE, bIgn, (int)i, d->persistentId);
                                    AddHit(HIT_DEV_HIDE, bHid, (int)i, d->persistentId);
                                }
                            }
                            canvas.SetClip(vp);
                        }
                    }
                }
                curY += cardH + S(6);
            }
        }
        canvas.ClearClip();

        if (devicesMaxScrollPx > 1.0f) {
            int trackH = vp.h - S(6);
            int thumbH = std::max(S(20), (int)lroundf(trackH * (vp.h / (float)(vp.h + devicesMaxScrollPx))));
            int thumbY = vp.y + S(3) + (int)lroundf((trackH - thumbH) * (devicesScrollPx / devicesMaxScrollPx));
            canvas.FillRoundedRect({ vp.Right() - S(5), thumbY, S(3), thumbH }, 1.5f, theme.scrollbarThumb);
        }

        if (hiddenCount > 0) {
            TrayRect wb = { body.x + S(12), body.Bottom() - S(29), body.w - S(24), S(24) };
            bool hov = IsHovered(HIT_HIDDEN_BAR);
            canvas.FillRoundedRect(wb, (float)S(6), theme.statusWarn.WithAlpha(hov ? 46 : 28));
            canvas.StrokeRoundedRect(wb, (float)S(6), 1.0f, theme.statusWarn.WithAlpha(110));
            canvas.DrawText(L"\uE7BA", fonts.iconSm, theme.statusWarn, { wb.x + S(8), wb.y, S(16), wb.h }, DT_LEFT);
            WCHAR wm[128];
            swprintf_s(wm, 128, L"Hidden Devices (%d) \u2014 open in Settings", hiddenCount);
            canvas.DrawText(wm, fonts.micro, theme.statusWarn, { wb.x + S(26), wb.y, wb.w - S(44), wb.h }, DT_LEFT);
            canvas.DrawText(L"\uE76C", fonts.iconSm, theme.statusWarn, { wb.Right() - S(20), wb.y, S(14), wb.h }, DT_CENTER);
            AddHit(HIT_HIDDEN_BAR, wb);
        }
    }

    void RenderSettingsTab(TrayRect body) {
        TrayRect titleR = { body.x + S(12), body.y + S(4), body.w - S(24), S(26) };
        canvas.DrawText(L"Settings", fonts.titleLg, theme.textPrimary, titleR, DT_LEFT);
        WCHAR vb[32]; swprintf_s(vb, 32, L"v%s", APP_VERSION_W);
        canvas.DrawText(vb, fonts.micro, theme.textMuted, titleR, DT_RIGHT);

        std::vector<const PeripheralDevice*> hiddenDevs;
        for (int i = 0; i < deviceCount; i++) if (devices[i].isHidden) hiddenDevs.push_back(&devices[i]);

        TrayRect vp = { body.x, body.y + S(34), body.w, body.h - S(38) };
        int cliH = (cliStatusMsg[0] != L'\0') ? S(62) : S(50);
        int shortcutH = (shortcutStatusMsg[0] != L'\0') ? S(60) : S(48);
        int hListH = hiddenDevs.empty() ? S(30) : ((int)hiddenDevs.size() * S(34) + S(8));
        int hDropH = (int)lroundf(hListH * hiddenExpandAnim);
        int totalH = cliH + S(6) + S(52) + S(6) + S(52) + S(6) + S(40) + S(6) + S(40) + S(6) + shortcutH + S(6) + S(36) + S(6) + (S(38) + hDropH) + S(10);

        settingsMaxScrollPx = (float)std::max(0, totalH - vp.h);
        settingsTargetScrollPx = ClampF(settingsTargetScrollPx, 0.0f, settingsMaxScrollPx);
        settingsScrollPx = ClampF(settingsScrollPx, 0.0f, settingsMaxScrollPx);

        canvas.SetClip(vp);
        int curY = vp.y + S(2) - (int)lroundf(settingsScrollPx);
        int cardX = vp.x + S(12), cardW = vp.w - S(24);

        // 1. CLI Installer
        {
            TrayRect c = { cardX, curY, cardW, cliH };
            canvas.FillRoundedRect(c, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(c, (float)S(8), 1.0f, theme.divider);
            canvas.DrawText(L"Companion CLI", fonts.body, theme.textPrimary, { c.x + S(10), c.y + S(7), c.w - S(108), S(18) }, DT_LEFT);

            WCHAR sub[96];
            bool busy = (InterlockedCompareExchange(&g_cliRunning, 0, 0) != 0);
            if (cliState == CLI_INSTALLED) swprintf_s(sub, 96, L"kperipheral v%s installed", APP_VERSION_W);
            else if (cliState == CLI_UPDATE_AVAILABLE) {
                if (cliInstalledVer[0] != L'\0') swprintf_s(sub, 96, L"v%s \u2192 v%s available", cliInstalledVer, APP_VERSION_W);
                else swprintf_s(sub, 96, L"Update available (v%s)", APP_VERSION_W);
            } else wcscpy_s(sub, 96, L"Not installed");
            canvas.DrawText(sub, fonts.micro, theme.textMuted, { c.x + S(10), c.y + S(25), c.w - S(108), S(16) }, DT_LEFT);

            const WCHAR* lbl = busy ? L"Installing\u2026" : (cliState == CLI_INSTALLED ? L"CLI Installed" : (cliState == CLI_UPDATE_AVAILABLE ? L"Update CLI" : L"Install CLI"));
            TrayRect btn = { c.Right() - S(92), c.y + S(13), S(82), S(24) };
            if (cliState == CLI_INSTALLED && !busy) {
                canvas.FillRoundedRect(btn, (float)S(5), theme.statusGood.WithAlpha(32));
                canvas.StrokeRoundedRect(btn, (float)S(5), 1.0f, theme.statusGood.WithAlpha(110));
                canvas.DrawText(lbl, fonts.micro, theme.statusGood, btn, DT_CENTER);
            } else {
                DrawGlassBtn(btn, (float)S(5), !busy && IsHovered(HIT_CLI_ACTION), lbl, fonts.micro, false, true);
                if (!busy && btn.Bottom() >= vp.y && btn.y <= vp.Bottom()) AddHit(HIT_CLI_ACTION, btn);
            }
            if (cliStatusMsg[0] != L'\0') {
                canvas.DrawText(cliStatusMsg, fonts.micro, cliStatusErr ? theme.dangerText : theme.statusGood,
                    { c.x + S(10), c.y + S(42), c.w - S(20), S(16) }, DT_LEFT | DT_END_ELLIPSIS);
            }
            curY += cliH + S(6);
        }

        // 2. Theme
        {
            TrayRect c = { cardX, curY, cardW, S(52) };
            canvas.FillRoundedRect(c, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(c, (float)S(8), 1.0f, theme.divider);
            canvas.DrawText(L"Theme", fonts.body, theme.textPrimary, { c.x + S(10), c.y + S(5), c.w - S(20), S(18) }, DT_LEFT);
            TrayRect tr = { c.x + S(10), c.y + S(25), c.w - S(20), S(21) };
            canvas.FillRoundedRect(tr, (float)S(5), theme.segmentTrack);
            static const WCHAR* labels[3] = { L"System", L"Dark", L"Light" };
            int sw = tr.w / 3;
            for (int i = 0; i < 3; i++) {
                int sx = tr.x + i * sw + S(2);
                int sRight = (i == 2) ? (tr.Right() - S(2)) : (tr.x + (i + 1) * sw - S(2));
                TrayRect sr = { sx, tr.y + S(2), sRight - sx, tr.h - S(4) };
                bool act = ((int)config.themeMode == i);
                if (act) canvas.FillGlassPill(sr, (float)S(4), theme.glassBtnTint, theme.glassBtnEdgeAlpha, theme.glassBtnCenterAlpha, theme.segmentSelectedBorder, theme.topSheen);
                else if (IsHovered(HIT_THEME_SEG, i)) canvas.FillRoundedRect(sr, (float)S(4), theme.rowHover);
                canvas.DrawText(labels[i], fonts.micro, act ? theme.textPrimary : theme.textSecondary, sr, DT_CENTER);
                if (sr.Bottom() >= vp.y && sr.y <= vp.Bottom()) AddHit(HIT_THEME_SEG, sr, i);
            }
            curY += S(52) + S(6);
        }

        // 3. Refresh Interval
        {
            TrayRect c = { cardX, curY, cardW, S(52) };
            canvas.FillRoundedRect(c, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(c, (float)S(8), 1.0f, theme.divider);
            canvas.DrawText(L"Refresh Interval", fonts.body, theme.textPrimary, { c.x + S(10), c.y + S(5), c.w - S(20), S(18) }, DT_LEFT);
            TrayRect tr = { c.x + S(10), c.y + S(25), c.w - S(20), S(21) };
            canvas.FillRoundedRect(tr, (float)S(5), theme.segmentTrack);
            static const DWORD vals[4] = { 60000, 120000, 300000, 600000 };
            static const WCHAR* labels[4] = { L"1m", L"2m", L"5m", L"10m" };
            int sw = tr.w / 4;
            for (int i = 0; i < 4; i++) {
                TrayRect sr = { tr.x + i * sw + S(2), tr.y + S(2), sw - S(4), tr.h - S(4) };
                bool act = (config.refreshIntervalMs == vals[i]);
                if (act) canvas.FillGlassPill(sr, (float)S(4), theme.glassBtnTint, theme.glassBtnEdgeAlpha, theme.glassBtnCenterAlpha, theme.segmentSelectedBorder, theme.topSheen);
                else if (IsHovered(HIT_INTERVAL_SEG, i)) canvas.FillRoundedRect(sr, (float)S(4), theme.rowHover);
                canvas.DrawText(labels[i], fonts.micro, act ? theme.textPrimary : theme.textSecondary, sr, DT_CENTER);
                if (sr.Bottom() >= vp.y && sr.y <= vp.Bottom()) AddHit(HIT_INTERVAL_SEG, sr, i);
            }
            curY += S(52) + S(6);
        }

        // 3. Low Battery Alert
        {
            TrayRect c = { cardX, curY, cardW, S(40) };
            canvas.FillRoundedRect(c, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(c, (float)S(8), 1.0f, theme.divider);
            canvas.DrawText(L"Low Battery Alert", fonts.body, theme.textPrimary, { c.x + S(10), c.y, S(150), c.h }, DT_LEFT);
            TrayRect bP = { c.Right() - S(32), c.y + S(9), S(22), S(22) };
            TrayRect lb = { bP.x - S(38), c.y, S(36), c.h };
            TrayRect bM = { lb.x - S(24), c.y + S(9), S(22), S(22) };
            DrawGlassBtn(bM, (float)S(4), IsHovered(HIT_LOW_MINUS), L"\u2212", fonts.body);
            WCHAR ps[16]; swprintf_s(ps, 16, L"%d%%", config.lowAlertPct);
            canvas.DrawText(ps, fonts.small, theme.textPrimary, lb, DT_CENTER);
            DrawGlassBtn(bP, (float)S(4), IsHovered(HIT_LOW_PLUS), L"+", fonts.body);
            if (c.Bottom() >= vp.y && c.y <= vp.Bottom()) { AddHit(HIT_LOW_MINUS, bM); AddHit(HIT_LOW_PLUS, bP); }
            curY += S(40) + S(6);
        }

        // 4. Start with Windows
        {
            TrayRect c = { cardX, curY, cardW, S(40) };
            canvas.FillRoundedRect(c, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(c, (float)S(8), 1.0f, theme.divider);
            canvas.DrawRevealHover(c, (float)S(8), (float)pointerX, (float)pointerY, pointerInside, IsHovered(HIT_AUTOSTART_TOGGLE), theme, dpi);
            canvas.DrawText(L"Start with Windows", fonts.body, theme.textPrimary, { c.x + S(10), c.y, c.w - S(62), c.h }, DT_LEFT);
            canvas.DrawToggleSwitch({ c.Right() - S(46), c.y + S(11), S(36), S(18) }, autoStart, theme);
            if (c.Bottom() >= vp.y && c.y <= vp.Bottom()) AddHit(HIT_AUTOSTART_TOGGLE, c);
            curY += S(40) + S(6);
        }

        // 5. Shortcuts (Start Menu\Kerkenez & Desktop)
        {
            TrayRect c = { cardX, curY, cardW, shortcutH };
            canvas.FillRoundedRect(c, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(c, (float)S(8), 1.0f, theme.divider);
            canvas.DrawText(L"Shortcuts", fonts.body, theme.textPrimary, { c.x + S(10), c.y + S(6), c.w - S(94), S(18) }, DT_LEFT);
            canvas.DrawText(L"Start Menu (Kerkenez) & Desktop", fonts.micro, theme.textMuted, { c.x + S(10), c.y + S(24), c.w - S(94), S(16) }, DT_LEFT | DT_END_ELLIPSIS);
            TrayRect btn = { c.Right() - S(82), c.y + S(12), S(72), S(24) };
            DrawGlassBtn(btn, (float)S(5), IsHovered(HIT_CREATE_SHORTCUTS), shortcutsExist ? L"Update" : L"Create", fonts.micro);
            if (btn.Bottom() >= vp.y && btn.y <= vp.Bottom()) AddHit(HIT_CREATE_SHORTCUTS, btn);
            if (shortcutStatusMsg[0] != L'\0') {
                canvas.DrawText(shortcutStatusMsg, fonts.micro, shortcutStatusErr ? theme.dangerText : theme.statusGood,
                    { c.x + S(10), c.y + S(41), c.w - S(20), S(16) }, DT_LEFT | DT_END_ELLIPSIS);
            }
            curY += shortcutH + S(6);
        }

        // 5. Open Config Folder
        {
            TrayRect c = { cardX, curY, cardW, S(36) };
            canvas.FillRoundedRect(c, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(c, (float)S(8), 1.0f, theme.divider);
            canvas.DrawRevealHover(c, (float)S(8), (float)pointerX, (float)pointerY, pointerInside, IsHovered(HIT_OPEN_CONFIG), theme, dpi);
            canvas.DrawText(L"\uE8B7", fonts.iconSm, theme.textSecondary, { c.x + S(10), c.y, S(18), c.h }, DT_LEFT);
            canvas.DrawText(L"Open Config Folder", fonts.body, theme.textPrimary, { c.x + S(32), c.y, c.w - S(58), c.h }, DT_LEFT);
            canvas.DrawText(L"\uE76C", fonts.iconSm, theme.textMuted, { c.Right() - S(22), c.y, S(14), c.h }, DT_CENTER);
            if (c.Bottom() >= vp.y && c.y <= vp.Bottom()) AddHit(HIT_OPEN_CONFIG, c);
            curY += S(36) + S(6);
        }

        // 6. Hidden Devices collapsible dropdown
        {
            TrayRect c = { cardX, curY, cardW, S(38) + hDropH };
            TrayRect hdr = { c.x, c.y, c.w, S(38) };
            canvas.FillRoundedRect(c, (float)S(8), theme.cardBg);
            canvas.StrokeRoundedRect(c, (float)S(8), 1.0f, hiddenExpanded ? theme.glassBtnBorder : theme.divider);
            canvas.DrawRevealHover(hdr, (float)S(8), (float)pointerX, (float)pointerY, pointerInside, IsHovered(HIT_HIDDEN_HEADER), theme, dpi);
            canvas.DrawText(L"Hidden Devices", fonts.body, theme.textPrimary, { hdr.x + S(10), hdr.y, S(140), hdr.h }, DT_LEFT);

            WCHAR hc[16]; swprintf_s(hc, 16, L"%d", (int)hiddenDevs.size());
            Rgba8 bc = hiddenDevs.empty() ? theme.textMuted : theme.statusWarn;
            TrayRect badge = { hdr.Right() - S(50), hdr.y + S(10), S(24), S(18) };
            canvas.FillRoundedRect(badge, (float)S(9), bc.WithAlpha(36));
            canvas.DrawText(hc, fonts.micro, bc, badge, DT_CENTER);
            canvas.DrawText(hiddenExpanded ? L"\uE70E" : L"\uE70D", fonts.iconSm, theme.textMuted, { hdr.Right() - S(22), hdr.y, S(14), hdr.h }, DT_CENTER);
            if (hdr.Bottom() >= vp.y && hdr.y <= vp.Bottom()) AddHit(HIT_HIDDEN_HEADER, hdr);

            if (hDropH > 2) {
                TrayRect drop = { c.x, hdr.Bottom(), c.w, hDropH };
                int cy0 = std::max(vp.y, drop.y), cy1 = std::min(vp.Bottom(), drop.Bottom());
                if (cy1 > cy0) {
                    canvas.SetClip({ vp.x, cy0, vp.w, cy1 - cy0 });
                    canvas.DrawHLine(drop.x + S(8), drop.Right() - S(8), drop.y, theme.divider);
                    if (hiddenDevs.empty()) {
                        canvas.DrawText(L"No hidden devices.", fonts.micro, theme.textMuted, { drop.x + S(10), drop.y, drop.w - S(20), S(30) }, DT_CENTER);
                    } else {
                        int ry = drop.y + S(4);
                        for (size_t i = 0; i < hiddenDevs.size(); i++) {
                            const PeripheralDevice* hd = hiddenDevs[i];
                            canvas.DrawText(GetDeviceDisplayName(hd), fonts.small, theme.textSecondary, { drop.x + S(10), ry, drop.w - S(80), S(28) }, DT_LEFT | DT_END_ELLIPSIS);
                            TrayRect uBtn = { drop.Right() - S(64), ry + S(3), S(54), S(22) };
                            DrawGlassBtn(uBtn, (float)S(5), IsHovered(HIT_UNHIDE_BTN, (int)i, hd->persistentId), L"Unhide", fonts.micro);
                            if (hiddenExpandAnim > 0.7f && uBtn.Bottom() >= vp.y && uBtn.y <= vp.Bottom()) AddHit(HIT_UNHIDE_BTN, uBtn, (int)i, hd->persistentId);
                            ry += S(34);
                        }
                    }
                    canvas.SetClip(vp);
                }
            }
        }
        canvas.ClearClip();

        if (settingsMaxScrollPx > 1.0f) {
            int trackH = vp.h - S(6);
            int thumbH = std::max(S(20), (int)lroundf(trackH * (vp.h / (float)(vp.h + settingsMaxScrollPx))));
            int thumbY = vp.y + S(3) + (int)lroundf((trackH - thumbH) * (settingsScrollPx / settingsMaxScrollPx));
            canvas.FillRoundedRect({ vp.Right() - S(5), thumbY, S(3), thumbH }, 1.5f, theme.scrollbarThumb);
        }
    }

    void RenderBottomBar(TrayRect nav) {
        canvas.FillRect(nav, theme.segmentTrack);
        canvas.DrawHLine(0, widthPx, nav.y, theme.divider);
        int closeW = S(48), tabsW = widthPx - closeW, tabW = tabsW / 2;
        TrayRect rDev = { 0, nav.y, tabW, nav.h };
        TrayRect rSet = { tabW, nav.y, tabsW - tabW, nav.h };
        TrayRect rCls = { tabsW, nav.y, closeW, nav.h };

        auto drawTab = [&](TrayRect r, bool active, HitKind k, const WCHAR* glyph, const WCHAR* label) {
            TrayRect pill = { r.x + S(5), r.y + S(3), r.w - S(10), r.h - S(6) };
            bool hov = IsHovered(k);
            if (active) {
                canvas.FillRoundedRect(pill, (float)S(6), theme.cardBg);
                canvas.DrawHLine(r.x + S(24), r.Right() - S(24), r.y + 1, theme.accent);
            }
            canvas.DrawRevealHover(pill, (float)S(6), (float)pointerX, (float)pointerY, pointerInside, hov, theme, dpi);
            Rgba8 col = active ? theme.accent : (hov ? theme.textPrimary : theme.textSecondary);
            canvas.DrawText(glyph, fonts.iconMd, col, { r.x, r.y + S(5), r.w, S(18) }, DT_CENTER);
            canvas.DrawText(label, fonts.micro, col, { r.x, r.y + S(24), r.w, S(15) }, DT_CENTER);
            AddHit(k, r);
        };

        drawTab(rDev, activeTab == TAB_DEVICES, HIT_TAB_DEVICES, L"\uE962", L"Devices");
        drawTab(rSet, activeTab == TAB_SETTINGS, HIT_TAB_SETTINGS, L"\uE713", L"Settings");

        canvas.DrawVLine(rCls.x, nav.y + S(7), nav.Bottom() - S(7), theme.divider);
        float eased = 1.0f - (1.0f - closeHoverAnim) * (1.0f - closeHoverAnim);
        if (eased > 0.005f) canvas.FillRect(rCls, Rgba8::Rgba(214, 42, 54, (BYTE)lroundf(eased * 224.0f)));
        Rgba8 crossIdle = theme.isLight ? theme.textPrimary.WithAlpha(210) : Rgba8::Rgba(255, 255, 255, 210);
        Rgba8 crossCol = crossIdle.Lerp(Rgba8::Rgba(255, 255, 255, 255), eased);
        canvas.DrawCross(rCls.x + rCls.w * 0.5f, rCls.y + rCls.h * 0.5f, (float)S(5), (float)std::max(1.2f, S(2) * 0.72f), crossCol);
        AddHit(HIT_BOTTOM_CLOSE, rCls);
    }

    void Render() {
        hits.clear();
        canvas.ClearFrosted(theme.bgBase, acrylicActive);
        int hdrH = S(38), navH = S(44);
        canvas.FillRect({ 0, 0, widthPx, hdrH }, theme.cardBg);
        canvas.DrawHLine(0, widthPx, hdrH, theme.divider);
        canvas.DrawText(L"\uE839", fonts.iconLg, theme.accent, { S(12), 0, S(20), hdrH }, DT_LEFT);
        canvas.DrawText(L"KerkenezPeripheral", fonts.title, theme.textPrimary, { S(35), 0, widthPx - S(76), hdrH }, DT_LEFT);

        TrayRect refBtn = { widthPx - S(34), S(6), S(26), S(26) };
        bool refHov = IsHovered(HIT_HEADER_REFRESH);
        if (syncFadeAnim > 0.01f) {
            canvas.FillRoundedRect(refBtn, (float)S(5), theme.accent.WithAlpha((BYTE)lroundf(36.0f * syncFadeAnim)));
            canvas.DrawText(L"\uE72C", fonts.iconMd, theme.accent, refBtn, DT_CENTER);
        } else {
            if (refHov) canvas.FillRoundedRect(refBtn, (float)S(5), theme.rowHover);
            canvas.DrawText(L"\uE72C", fonts.iconMd, refHov ? theme.textPrimary : theme.textSecondary, refBtn, DT_CENTER);
        }
        AddHit(HIT_HEADER_REFRESH, refBtn);

        TrayRect body = { 0, hdrH + 1, widthPx, heightPx - hdrH - navH - 1 };
        if (activeTab == TAB_DEVICES) RenderDevicesTab(body);
        else RenderSettingsTab(body);
        RenderBottomBar({ 0, heightPx - navH, widthPx, navH });
    }

    void RenderAndInvalidate() {
        if (!hwnd || closing) return;
        HDC sdc = GetDC(NULL);
        if (canvas.Ensure(sdc, widthPx, heightPx)) Render();
        ReleaseDC(NULL, sdc);
        InvalidateRect(hwnd, NULL, FALSE);
    }

    HitRegion* HitTest(int px, int py) {
        for (int i = (int)hits.size() - 1; i >= 0; i--) if (hits[i].bounds.Contains(px, py)) return &hits[i];
        return NULL;
    }

    void SendDaemonCmd(const std::string& cmd, DWORD timeoutMs = 2500) {
        std::string resp;
        SendIpcCommand(cmd.c_str(), &resp, timeoutMs);
    }

    void SaveConfigAndReload() {
        SaveConfigOnly(&config);
        SendDaemonCmd("CONFIG_RELOAD", 2000);
    }

    void Dismiss() {
        if (closing) return;
        closing = true;
        HWND tray = FindWindowW(WINDOW_CLASS, NULL);
        if (tray) PostMessageW(tray, WM_APP_FLYOUT_CLOSED, 0, 0);
        if (hwnd) {
            if (animRunning) { KillTimer(hwnd, TIMER_ANIM_ID); animRunning = false; }
            DestroyWindow(hwnd);
            hwnd = NULL;
        }
        PostQuitMessage(0);
    }

    void HandleClick(int px, int py) {
        HitRegion* h = HitTest(px, py);
        if (!h) { clearArmed = false; RenderAndInvalidate(); return; }
        if (h->kind != HIT_CLEAR_DEVICES) clearArmed = false;

        switch (h->kind) {
            case HIT_HEADER_REFRESH:
                StartSyncAsync();
                break;
            case HIT_TAB_DEVICES:
                activeTab = TAB_DEVICES; RenderAndInvalidate(); break;
            case HIT_TAB_SETTINGS:
                activeTab = TAB_SETTINGS; renameMode = false; hideConfirmMode = false; RenderAndInvalidate(); break;
            case HIT_BOTTOM_CLOSE:
                SendDaemonCmd("STOP", 2000);
                Dismiss();
                return;
            case HIT_CLEAR_DEVICES:
                if (!clearArmed) { clearArmed = true; RenderAndInvalidate(); }
                else {
                    clearArmed = false; expandedDevId.clear(); renameMode = false; hideConfirmMode = false;
                    SendDaemonCmd("CLEAR_DEVICES", 2000);
                    Sleep(150);
                    RefreshData(); ScheduleAnim(); RenderAndInvalidate();
                }
                break;
            case HIT_HIDDEN_BAR:
                activeTab = TAB_SETTINGS; hiddenExpanded = true; ScheduleAnim(); RenderAndInvalidate(); break;
            case HIT_DEVICE_ROW:
                if (expandedDevId == h->devId) { expandedDevId.clear(); renameMode = false; hideConfirmMode = false; }
                else { expandedDevId = h->devId; renameMode = false; hideConfirmMode = false; }
                ScheduleAnim(); RenderAndInvalidate(); break;
            case HIT_DEV_RENAME:
                renameMode = true; hideConfirmMode = false; renameText.clear();
                for (int i = 0; i < deviceCount; i++) {
                    if (wcscmp(devices[i].persistentId, h->devId.c_str()) == 0) { renameText = GetDeviceDisplayName(&devices[i]); break; }
                }
                RenderAndInvalidate(); break;
            case HIT_DEV_IGNORE:
                SendDaemonCmd("TOGGLE_IGNORE " + WideToUtf8(h->devId.c_str()));
                RefreshData(); RenderAndInvalidate(); break;
            case HIT_DEV_HIDE:
                hideConfirmMode = true; renameMode = false; RenderAndInvalidate(); break;
            case HIT_DEV_HIDE_CONFIRM:
                SendDaemonCmd("SET_HIDDEN " + WideToUtf8(h->devId.c_str()) + "\t1");
                expandedDevId.clear(); hideConfirmMode = false; renameMode = false;
                RefreshData(); ScheduleAnim(); RenderAndInvalidate(); break;
            case HIT_DEV_HIDE_CANCEL:
                hideConfirmMode = false; RenderAndInvalidate(); break;
            case HIT_RENAME_SAVE:
                SendDaemonCmd("RENAME " + WideToUtf8(h->devId.c_str()) + "\t" + WideToUtf8(renameText.c_str()));
                renameMode = false; RefreshData(); RenderAndInvalidate(); break;
            case HIT_RENAME_RESET:
                SendDaemonCmd("RENAME " + WideToUtf8(h->devId.c_str()) + "\t");
                renameMode = false; RefreshData(); RenderAndInvalidate(); break;
            case HIT_RENAME_CANCEL:
                renameMode = false; RenderAndInvalidate(); break;
            case HIT_CLI_ACTION:
                StartCliInstallAsync(); break;
            case HIT_THEME_SEG: {
                if (h->index >= 0 && h->index <= 2) {
                    config.themeMode = (ThemeMode)h->index;
                    theme = ResolveTheme(config.themeMode, backdropSample);
                    ApplyAcrylicFrame();
                    SaveConfigAndReload();
                    RenderAndInvalidate();
                }
                break;
            }
            case HIT_INTERVAL_SEG: {
                static const DWORD vals[4] = { 60000, 120000, 300000, 600000 };
                if (h->index >= 0 && h->index < 4) {
                    config.refreshIntervalMs = vals[h->index];
                    SaveConfigAndReload();
                    RefreshData(); RenderAndInvalidate();
                }
                break;
            }
            case HIT_LOW_MINUS:
                config.lowAlertPct = std::max(MIN_LOW_ALERT_PCT, config.lowAlertPct - 5);
                SaveConfigAndReload(); RefreshData(); RenderAndInvalidate(); break;
            case HIT_LOW_PLUS:
                config.lowAlertPct = std::min(MAX_LOW_ALERT_PCT, config.lowAlertPct + 5);
                SaveConfigAndReload(); RefreshData(); RenderAndInvalidate(); break;
            case HIT_AUTOSTART_TOGGLE: {
                WCHAR appPath[MAX_PATH] = {0};
                if (!ReadRegisteredAppPath(appPath, MAX_PATH)) GetModuleFileNameW(NULL, appPath, MAX_PATH);
                SetAutoStartEnabled(!IsAutoStartEnabled(), appPath);
                SaveConfigAndReload(); RefreshData(); RenderAndInvalidate(); break;
            }
            case HIT_CREATE_SHORTCUTS: {
                bool ok = CreateStartMenuAndDesktopShortcuts(shortcutStatusMsg, 160);
                shortcutStatusErr = !ok;
                shortcutsExist = AreBothShortcutsPresent();
                RenderAndInvalidate();
                break;
            }
            case HIT_OPEN_CONFIG: {
                WCHAR dir[MAX_PATH] = {0};
                if (GetConfigDirectory(dir, MAX_PATH, true)) ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
                Dismiss(); return;
            }
            case HIT_HIDDEN_HEADER:
                hiddenExpanded = !hiddenExpanded; ScheduleAnim(); RenderAndInvalidate(); break;
            case HIT_UNHIDE_BTN:
                SendDaemonCmd("SET_HIDDEN " + WideToUtf8(h->devId.c_str()) + "\t0");
                RefreshData(); ScheduleAnim(); RenderAndInvalidate(); break;
            default: break;
        }
    }

    static unsigned __stdcall CliThreadProc(void*) {
        WCHAR msg[256] = {0};
        bool ok = InstallOrUpdateCliSync(msg, 256);
        EnterCriticalSection(&g_cliLock);
        g_cliResult.ok = ok;
        wcsncpy_s(g_cliResult.msg, 256, msg, _TRUNCATE);
        g_hasCliResult = true;
        HWND t = g_flyoutHwnd;
        LeaveCriticalSection(&g_cliLock);
        InterlockedExchange(&g_cliRunning, 0);
        if (t && IsWindow(t)) PostMessageW(t, WM_APP_FLYOUT_CLI_DONE, 0, 0);
        return 0;
    }

    static unsigned __stdcall SyncThreadProc(void*) {
        std::string resp;
        SendIpcCommand("REFRESH", &resp, 10000);
        InterlockedExchange(&g_syncRunning, 0);
        EnterCriticalSection(&g_cliLock);
        HWND t = g_flyoutHwnd;
        LeaveCriticalSection(&g_cliLock);
        if (t && IsWindow(t)) PostMessageW(t, WM_APP_FLYOUT_SYNC_DONE, 0, 0);
        return 0;
    }

    void StartSyncAsync() {
        syncStartedTick = GetTickCount64();
        syncFadeAnim = 1.0f;
        if (InterlockedCompareExchange(&g_syncRunning, 1, 0) == 0) {
            syncInFlight = true;
            uintptr_t ht = _beginthreadex(NULL, 0, SyncThreadProc, NULL, 0, NULL);
            if (ht) CloseHandle((HANDLE)ht);
            else {
                syncInFlight = false;
                InterlockedExchange(&g_syncRunning, 0);
            }
        }
        ScheduleAnim();
        RenderAndInvalidate();
    }

    void StartCliInstallAsync() {
        if (InterlockedCompareExchange(&g_cliRunning, 1, 0) != 0) return;
        cliStatusMsg[0] = L'\0'; cliStatusErr = false;
        uintptr_t ht = _beginthreadex(NULL, 0, CliThreadProc, NULL, 0, NULL);
        if (ht) CloseHandle((HANDLE)ht);
        else InterlockedExchange(&g_cliRunning, 0);
        RenderAndInvalidate();
    }
};

static FlyoutApp* g_app = NULL;

static LRESULT CALLBACK FlyoutWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    FlyoutApp* f = g_app;
    if (!f) return DefWindowProcW(hWnd, msg, wParam, lParam);

    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hWnd, &ps);
            if (f->canvas.main.dc) BitBlt(hdc, 0, 0, f->widthPx, f->heightPx, f->canvas.main.dc, 0, 0, SRCCOPY);
            EndPaint(hWnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wParam == TIMER_ANIM_ID) f->StepAnimations();
            return 0;
        case WM_APP_FLYOUT_REFRESH:
            f->RefreshData(); f->ScheduleAnim(); f->RenderAndInvalidate(); return 0;
        case WM_APP_FLYOUT_SYNC_DONE:
            f->syncInFlight = false; f->RefreshData(); f->ScheduleAnim(); f->RenderAndInvalidate(); return 0;
        case WM_APP_FLYOUT_CLI_DONE:
            EnterCriticalSection(&g_cliLock);
            if (g_hasCliResult) {
                f->cliStatusErr = !g_cliResult.ok;
                wcsncpy_s(f->cliStatusMsg, 256, g_cliResult.msg, _TRUNCATE);
                g_hasCliResult = false;
            }
            LeaveCriticalSection(&g_cliLock);
            f->cliState = GetCliInstallState(f->cliInstalledVer, 64);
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
                f->hoverKind = nk; f->hoverIndex = ni; f->hoverDevId = nid; f->ScheduleAnim();
            }
            f->RenderAndInvalidate();
            return 0;
        }
        case WM_MOUSELEAVE:
            f->mouseTracked = false; f->pointerInside = false;
            f->hoverKind = HIT_NONE; f->hoverIndex = -1; f->hoverDevId.clear();
            f->ScheduleAnim(); f->RenderAndInvalidate(); return 0;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(NULL, f->hoverKind != HIT_NONE ? (f->hoverKind == HIT_RENAME_INPUT ? IDC_IBEAM : IDC_HAND) : IDC_ARROW));
            return TRUE;
        case WM_LBUTTONUP:
            f->HandleClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)); return 0;
        case WM_MOUSEWHEEL: {
            float step = (float)f->S(36) * (GET_WHEEL_DELTA_WPARAM(wParam) / 120.0f);
            if (f->activeTab == TAB_DEVICES) f->devicesTargetScrollPx = ClampF(f->devicesTargetScrollPx - step, 0.0f, f->devicesMaxScrollPx);
            else f->settingsTargetScrollPx = ClampF(f->settingsTargetScrollPx - step, 0.0f, f->settingsMaxScrollPx);
            f->ScheduleAnim(); return 0;
        }
        case WM_CHAR:
            if (f->renameMode) {
                WCHAR ch = (WCHAR)wParam;
                if (ch == L'\b') { if (!f->renameText.empty()) f->renameText.pop_back(); f->RenderAndInvalidate(); }
                else if (ch == L'\r') {
                    f->SendDaemonCmd("RENAME " + WideToUtf8(f->expandedDevId.c_str()) + "\t" + WideToUtf8(f->renameText.c_str()));
                    f->renameMode = false; f->RefreshData(); f->RenderAndInvalidate();
                } else if (ch == 0x1B) { f->renameMode = false; f->RenderAndInvalidate(); }
                else if (ch == 22) {
                    if (OpenClipboard(hWnd)) {
                        HANDLE hd = GetClipboardData(CF_UNICODETEXT);
                        if (hd) {
                            LPCWSTR txt = (LPCWSTR)GlobalLock(hd);
                            if (txt) {
                                for (size_t i = 0; txt[i] != L'\0' && f->renameText.size() < 64; i++) if (txt[i] >= 32) f->renameText.push_back(txt[i]);
                                GlobalUnlock(hd);
                            }
                        }
                        CloseClipboard();
                        f->RenderAndInvalidate();
                    }
                } else if (ch >= 32 && f->renameText.size() < 64) { f->renameText.push_back(ch); f->RenderAndInvalidate(); }
            }
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                if (f->renameMode) { f->renameMode = false; f->RenderAndInvalidate(); }
                else f->Dismiss();
                return 0;
            }
            return 0;
        case WM_CLOSE:
            f->Dismiss(); return 0;
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && !f->closing) f->Dismiss();
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int RunFlyoutProcess(HINSTANCE hInstance, int anchorX, int anchorY) {
    HANDLE hMutex = CreateMutexW(NULL, TRUE, FLYOUT_MUTEX_NAME);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    InitializeCriticalSection(&g_cliLock);

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = FlyoutWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = FLYOUT_WINDOW_CLASS;
    RegisterClassExW(&wc);

    FlyoutApp app;
    app.RefreshData();
    g_app = &app;

    // Query monitor DPI cleanly using anchor point
    int dpi = 96;
    POINT pt = { anchorX, anchorY };
    HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    HMODULE hShcore = LoadLibraryW(L"shcore.dll");
    if (hShcore) {
        typedef HRESULT (WINAPI *PFN_GetDpiForMonitor)(HMONITOR, int, UINT*, UINT*);
        auto fn = (PFN_GetDpiForMonitor)GetProcAddress(hShcore, "GetDpiForMonitor");
        if (fn) {
            UINT dx = 96, dy = 96;
            if (SUCCEEDED(fn(hMon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx >= 72) dpi = (int)dx;
        }
        FreeLibrary(hShcore);
    }
    app.dpi = dpi;
    app.widthPx = app.S(FLYOUT_DIP_W);
    app.heightPx = app.S(FLYOUT_DIP_H);

    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(hMon, &mi);
    int margin = app.S(8);
    int minX = mi.rcWork.left + margin, maxX = mi.rcWork.right - margin - app.widthPx;
    int minY = mi.rcWork.top + margin, maxY = mi.rcWork.bottom - margin - app.heightPx;
    int x = ClampI(anchorX - app.widthPx / 2, minX, std::max(minX, maxX));
    int y = (anchorY - margin - app.heightPx >= minY) ? (anchorY - margin - app.heightPx) : ClampI(anchorY + margin, minY, std::max(minY, maxY));

    app.backdropSample = SampleBackdrop(x, y, app.widthPx, app.heightPx);
    app.theme = ResolveTheme(app.config.themeMode, app.backdropSample);

    app.hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        FLYOUT_WINDOW_CLASS, L"KerkenezPeripheral",
        WS_POPUP,
        x, y, app.widthPx, app.heightPx,
        NULL, NULL, hInstance, NULL
    );
    if (!app.hwnd) {
        g_app = NULL;
        DeleteCriticalSection(&g_cliLock);
        if (hMutex) { ReleaseMutex(hMutex); CloseHandle(hMutex); }
        return 1;
    }
    g_flyoutHwnd = app.hwnd;

    app.fonts.Create(dpi);
    app.ApplyAcrylicFrame();
    app.RenderAndInvalidate();

    ShowWindow(app.hwnd, SW_SHOW);
    SetForegroundWindow(app.hwnd);
    InvalidateRect(app.hwnd, NULL, FALSE);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnterCriticalSection(&g_cliLock);
    g_flyoutHwnd = NULL;
    LeaveCriticalSection(&g_cliLock);
    g_app = NULL;
    app.canvas.Destroy();
    app.fonts.Destroy();
    if (app.hDwmapi) { FreeLibrary(app.hDwmapi); app.hDwmapi = NULL; }
    DeleteCriticalSection(&g_cliLock);
    if (hMutex) { ReleaseMutex(hMutex); CloseHandle(hMutex); }
    return 0;
}

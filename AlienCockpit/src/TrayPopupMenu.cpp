#include "TrayPopupMenu.h"

#include <windowsx.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

namespace TrayMenu {
namespace {

using namespace Gdiplus;

static const wchar_t* kMainMenuClass  = L"AlienCockpitTrayPopupMain";
static const wchar_t* kSubMenuClass   = L"AlienCockpitTrayPopupSub";
static const wchar_t* kHoverCardClass = L"AlienCockpitTrayHoverCard";

static const UINT_PTR TIMER_MENU_REFRESH  = 101;
static const UINT_PTR TIMER_SUBMENU_CLOSE = 102;
static const UINT_PTR TIMER_HOVER_SHOW    = 201;
static const UINT_PTR TIMER_HOVER_WATCH   = 202;
static const UINT_PTR TIMER_HOVER_REFRESH = 203;

enum class IconKind {
    None,
    TelemetryChip,
    WindowOpen,
    Compass,
    Laptop,
    Controller,
    Headset,
    Mouse,
    Keyboard,
    Battery,
    Bulb,
    Monitor,
    Clock,
    Fan,
    Palette,
    Sparkles,
    Gauge,
    Sliders,
    Info,
    Refresh,
    Kofi,
    CloseX
};

enum class ItemKind {
    TelemetryHeader,
    Separator,
    Action,
    BatteryRow,
    MutedInfo
};

struct MenuItem {
    ItemKind kind = ItemKind::Action;
    IconKind icon = IconKind::None;
    Color iconColor = Color(255, 56, 189, 248);
    std::wstring label;
    std::wstring rightText;
    Color rightColor = Color(255, 148, 163, 184);
    bool bold = false;
    bool checked = false;
    bool dangerHover = false;
    bool enabled = true;
    std::string action;
    std::vector<MenuItem> children;

    // Battery-row fields
    int batteryPct = -1;
    bool batteryCharging = false;
    bool batteryAc = false;
    std::string batteryType;

    // Computed layout rect (window client coords)
    RECT rect{};
};

static ULONG_PTR g_gdiplusToken = 0;
static bool g_initialized = false;
static HINSTANCE g_hInst = nullptr;

// Active context menu state
static HWND g_mainMenuHwnd = nullptr;
static HWND g_subMenuHwnd = nullptr;
static HWND g_ownerHwnd = nullptr;
static SnapshotProvider g_menuProvider;
static ActionCallback g_menuCallback;
static std::vector<MenuItem> g_mainItems;
static std::vector<MenuItem> g_subItems;
static int g_mainHoverIdx = -1;
static int g_subHoverIdx = -1;
static int g_openSubParentIdx = -1;
static bool g_mainMouseTracking = false;
static bool g_subMouseTracking = false;
static HHOOK g_menuMouseHook = nullptr;
static const UINT WM_APP_DISMISS_MENU = WM_APP + 77;

// Active hover HUD card state
static HWND g_hoverHwnd = nullptr;
static HWND g_hoverOwnerHwnd = nullptr;
static UINT g_hoverTrayIconId = 0;
static SnapshotProvider g_hoverProvider;
static TraySnapshot g_hoverSnap;
static bool g_hoverPending = false;
static bool g_hoverVisible = false;
static RECT g_hoverIconRect{};
static POINT g_hoverCursorPt{};

static std::wstring Utf8ToWideSimple(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

static float GetScaleForHwnd(HWND hwnd) {
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 96;
    if (dpi == 0) dpi = 96;
    return static_cast<float>(dpi) / 96.0f;
}

static float GetScaleForPoint(POINT pt) {
    HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    if (hMon) {
        HDC hdc = GetDC(nullptr);
        if (hdc) {
            int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
            ReleaseDC(nullptr, hdc);
            if (dpi > 0) return static_cast<float>(dpi) / 96.0f;
        }
    }
    return 1.0f;
}

static void ApplyWin11DarkRoundedFrame(HWND hwnd) {
    if (!hwnd) return;
    DWORD cornerPref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
    COLORREF borderColor = RGB(42, 60, 88);
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));
}

static void AddRoundedRectPath(GraphicsPath& path, float x, float y, float w, float h, float r) {
    float maxR = (std::min)(w, h) * 0.5f;
    if (r > maxR) r = maxR;
    if (r <= 0.1f) {
        path.AddRectangle(RectF(x, y, w, h));
        return;
    }
    float d = r * 2.0f;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

static std::unique_ptr<Font> MakeUiFont(float ptSize, int style) {
    FontFamily fam(L"Segoe UI Variable Text");
    if (fam.GetLastStatus() != Ok) {
        FontFamily fallback(L"Segoe UI");
        if (fallback.GetLastStatus() == Ok) {
            return std::make_unique<Font>(&fallback, ptSize, style, UnitPixel);
        }
        return std::make_unique<Font>(FontFamily::GenericSansSerif(), ptSize, style, UnitPixel);
    }
    return std::make_unique<Font>(&fam, ptSize, style, UnitPixel);
}

static Color BatteryColorForLevel(int pct, bool charging) {
    if (charging) return Color(255, 56, 189, 248);  // Bright cyan
    if (pct < 0)  return Color(255, 100, 116, 139); // Slate (sleep)
    if (pct <= 20) return Color(255, 244, 63, 94);  // Rose red
    if (pct <= 50) return Color(255, 245, 158, 11); // Amber
    return Color(255, 34, 197, 94);                 // Emerald
}

static IconKind IconForDeviceType(const std::string& type) {
    if (type == "system")     return IconKind::Laptop;
    if (type == "controller") return IconKind::Controller;
    if (type == "headset")    return IconKind::Headset;
    if (type == "mouse")      return IconKind::Mouse;
    if (type == "keyboard")   return IconKind::Keyboard;
    return IconKind::Battery;
}

static Color ColorForDeviceType(const std::string& type) {
    if (type == "system")     return Color(255, 56, 189, 248);  // Cyan
    if (type == "controller") return Color(255, 168, 85, 247);  // Violet
    if (type == "headset")    return Color(255, 96, 165, 250);  // Sky blue
    if (type == "mouse")      return Color(255, 52, 211, 153);  // Emerald
    if (type == "keyboard")   return Color(255, 251, 191, 36);  // Amber
    return Color(255, 45, 212, 191);                            // Teal
}

static std::wstring FormatTelemetryLine(const TraySnapshot& snap) {
    std::wstring line = L"CPU " + std::to_wstring((std::max)(0, snap.cpuUtilPct)) + L"%";
    line += L" \u00B7 GPU " + std::to_wstring((std::max)(0, snap.gpuUtilPct)) + L"%";
    line += L" \u00B7 RAM " + std::to_wstring((std::max)(0, snap.memPct)) + L"%";
    if (snap.cpuTempC > 0 && snap.cpuTempC < 125) {
        line += L" \u00B7 " + std::to_wstring(snap.cpuTempC) + L"\u00B0C";
    }
    return line;
}

static std::wstring PerfProfileDisplayName(const std::string& key) {
    if (key == "quiet")       return L"Quiet";
    if (key == "balanced")    return L"Balanced";
    if (key == "performance") return L"Performance";
    if (key == "overdrive")   return L"Overdrive";
    if (key == "custom")      return L"Custom";
    return L"Balanced";
}

static std::wstring FormatIdleTimeoutShort(int sec) {
    if (sec < 60) {
        return std::to_wstring(sec) + L"s";
    }
    if (sec % 60 == 0) {
        return std::to_wstring(sec / 60) + L"m";
    }
    return std::to_wstring(sec / 60) + L"m " + std::to_wstring(sec % 60) + L"s";
}

static void DrawCheckmark(Graphics& g, float cx, float cy, float s, Color col) {
    Pen pen(col, 1.85f * s);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    PointF pts[3] = {
        PointF(cx - 4.0f * s, cy + 0.2f * s),
        PointF(cx - 1.2f * s, cy + 3.0f * s),
        PointF(cx + 4.2f * s, cy - 3.2f * s)
    };
    g.DrawLines(&pen, pts, 3);
}

static void DrawSubmenuChevron(Graphics& g, float cx, float cy, float s, Color col) {
    SolidBrush br(col);
    PointF pts[3] = {
        PointF(cx - 2.2f * s, cy - 4.0f * s),
        PointF(cx + 2.8f * s, cy),
        PointF(cx - 2.2f * s, cy + 4.0f * s)
    };
    g.FillPolygon(&br, pts, 3);
}

static void DrawLightningBolt(Graphics& g, float cx, float cy, float s, Color col) {
    SolidBrush br(col);
    PointF pts[6] = {
        PointF(cx + 0.8f * s, cy - 5.2f * s),
        PointF(cx - 3.2f * s, cy + 0.6f * s),
        PointF(cx - 0.1f * s, cy + 0.6f * s),
        PointF(cx - 1.1f * s, cy + 5.2f * s),
        PointF(cx + 3.2f * s, cy - 0.8f * s),
        PointF(cx + 0.2f * s, cy - 0.8f * s)
    };
    g.FillPolygon(&br, pts, 6);
}

static void DrawVectorIcon(Graphics& g, IconKind kind, float cx, float cy, float s, Color col) {
    if (kind == IconKind::None) return;

    Pen pen(col, 1.45f * s);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    SolidBrush fill(col);
    SolidBrush softFill(Color(44, col.GetR(), col.GetG(), col.GetB()));

    switch (kind) {
    case IconKind::TelemetryChip: {
        GraphicsPath p;
        AddRoundedRectPath(p, cx - 4.8f * s, cy - 4.8f * s, 9.6f * s, 9.6f * s, 2.0f * s);
        g.FillPath(&softFill, &p);
        g.DrawPath(&pen, &p);
        g.FillRectangle(&fill, cx - 1.8f * s, cy - 1.8f * s, 3.6f * s, 3.6f * s);
        for (float d = -2.4f; d <= 2.5f; d += 2.4f) {
            g.DrawLine(&pen, cx + d * s, cy - 6.8f * s, cx + d * s, cy - 5.0f * s);
            g.DrawLine(&pen, cx + d * s, cy + 5.0f * s, cx + d * s, cy + 6.8f * s);
            g.DrawLine(&pen, cx - 6.8f * s, cy + d * s, cx - 5.0f * s, cy + d * s);
            g.DrawLine(&pen, cx + 5.0f * s, cy + d * s, cx + 6.8f * s, cy + d * s);
        }
        break;
    }
    case IconKind::WindowOpen: {
        GraphicsPath p;
        AddRoundedRectPath(p, cx - 6.5f * s, cy - 5.4f * s, 13.0f * s, 10.8f * s, 2.4f * s);
        g.FillPath(&softFill, &p);
        g.DrawPath(&pen, &p);
        g.DrawLine(&pen, cx - 6.2f * s, cy - 2.0f * s, cx + 6.2f * s, cy - 2.0f * s);
        g.FillEllipse(&fill, cx - 4.5f * s, cy - 4.2f * s, 1.5f * s, 1.5f * s);
        g.FillEllipse(&fill, cx - 2.1f * s, cy - 4.2f * s, 1.5f * s, 1.5f * s);
        break;
    }
    case IconKind::Compass: {
        g.FillEllipse(&softFill, cx - 6.4f * s, cy - 6.4f * s, 12.8f * s, 12.8f * s);
        g.DrawEllipse(&pen, cx - 6.4f * s, cy - 6.4f * s, 12.8f * s, 12.8f * s);
        PointF needle[4] = {
            PointF(cx + 3.4f * s, cy - 3.4f * s),
            PointF(cx + 1.0f * s, cy + 1.0f * s),
            PointF(cx - 3.4f * s, cy + 3.4f * s),
            PointF(cx - 1.0f * s, cy - 1.0f * s)
        };
        g.FillPolygon(&fill, needle, 4);
        break;
    }
    case IconKind::Laptop: {
        GraphicsPath screen;
        AddRoundedRectPath(screen, cx - 5.8f * s, cy - 5.0f * s, 11.6f * s, 7.6f * s, 1.6f * s);
        g.FillPath(&softFill, &screen);
        g.DrawPath(&pen, &screen);
        g.DrawLine(&pen, cx - 7.4f * s, cy + 4.4f * s, cx + 7.4f * s, cy + 4.4f * s);
        break;
    }
    case IconKind::Controller: {
        GraphicsPath body;
        AddRoundedRectPath(body, cx - 6.8f * s, cy - 4.0f * s, 13.6f * s, 8.2f * s, 3.6f * s);
        g.FillPath(&softFill, &body);
        g.DrawPath(&pen, &body);
        // D-pad left
        g.DrawLine(&pen, cx - 4.2f * s, cy, cx - 1.8f * s, cy);
        g.DrawLine(&pen, cx - 3.0f * s, cy - 1.2f * s, cx - 3.0f * s, cy + 1.2f * s);
        // Buttons right
        g.FillEllipse(&fill, cx + 1.8f * s, cy - 1.6f * s, 1.7f * s, 1.7f * s);
        g.FillEllipse(&fill, cx + 3.7f * s, cy + 0.2f * s, 1.7f * s, 1.7f * s);
        break;
    }
    case IconKind::Headset: {
        g.DrawArc(&pen, cx - 5.6f * s, cy - 5.6f * s, 11.2f * s, 11.2f * s, 180.0f, 180.0f);
        GraphicsPath leftCup, rightCup;
        AddRoundedRectPath(leftCup, cx - 6.8f * s, cy - 0.6f * s, 3.0f * s, 5.6f * s, 1.3f * s);
        AddRoundedRectPath(rightCup, cx + 3.8f * s, cy - 0.6f * s, 3.0f * s, 5.6f * s, 1.3f * s);
        g.FillPath(&softFill, &leftCup);
        g.FillPath(&softFill, &rightCup);
        g.DrawPath(&pen, &leftCup);
        g.DrawPath(&pen, &rightCup);
        break;
    }
    case IconKind::Mouse: {
        GraphicsPath body;
        AddRoundedRectPath(body, cx - 4.2f * s, cy - 6.4f * s, 8.4f * s, 12.8f * s, 4.1f * s);
        g.FillPath(&softFill, &body);
        g.DrawPath(&pen, &body);
        g.DrawLine(&pen, cx, cy - 3.8f * s, cx, cy - 1.0f * s);
        break;
    }
    case IconKind::Keyboard: {
        GraphicsPath body;
        AddRoundedRectPath(body, cx - 6.8f * s, cy - 4.4f * s, 13.6f * s, 8.8f * s, 1.8f * s);
        g.FillPath(&softFill, &body);
        g.DrawPath(&pen, &body);
        for (float kx = -4.2f; kx <= 4.3f; kx += 2.8f) {
            g.FillRectangle(&fill, cx + kx * s - 0.8f * s, cy - 2.0f * s, 1.6f * s, 1.4f * s);
        }
        g.DrawLine(&pen, cx - 3.2f * s, cy + 1.8f * s, cx + 3.2f * s, cy + 1.8f * s);
        break;
    }
    case IconKind::Battery: {
        GraphicsPath body;
        AddRoundedRectPath(body, cx - 6.8f * s, cy - 3.8f * s, 11.8f * s, 7.6f * s, 1.8f * s);
        g.FillPath(&softFill, &body);
        g.DrawPath(&pen, &body);
        g.FillRectangle(&fill, cx + 5.2f * s, cy - 1.7f * s, 1.8f * s, 3.4f * s);
        g.FillRectangle(&fill, cx - 4.8f * s, cy - 1.8f * s, 6.2f * s, 3.6f * s);
        break;
    }
    case IconKind::Bulb: {
        g.FillEllipse(&softFill, cx - 4.4f * s, cy - 6.2f * s, 8.8f * s, 8.8f * s);
        g.DrawArc(&pen, cx - 4.4f * s, cy - 6.2f * s, 8.8f * s, 8.8f * s, 130.0f, 280.0f);
        g.DrawLine(&pen, cx - 2.4f * s, cy + 2.4f * s, cx + 2.4f * s, cy + 2.4f * s);
        g.DrawLine(&pen, cx - 2.0f * s, cy + 4.4f * s, cx + 2.0f * s, cy + 4.4f * s);
        g.DrawLine(&pen, cx - 1.2f * s, cy + 6.2f * s, cx + 1.2f * s, cy + 6.2f * s);
        break;
    }
    case IconKind::Fan: {
        g.DrawEllipse(&pen, cx - 1.8f * s, cy - 1.8f * s, 3.6f * s, 3.6f * s);
        g.DrawArc(&pen, cx - 5.8f * s, cy - 6.2f * s, 6.4f * s, 6.4f * s, 180.0f, 130.0f);
        g.DrawArc(&pen, cx - 0.2f * s, cy - 5.6f * s, 6.4f * s, 6.4f * s, 300.0f, 130.0f);
        g.DrawArc(&pen, cx - 3.6f * s, cy - 0.2f * s, 6.4f * s, 6.4f * s, 60.0f, 130.0f);
        g.DrawEllipse(&pen, cx - 6.5f * s, cy - 6.5f * s, 13.0f * s, 13.0f * s);
        break;
    }
    case IconKind::Palette: {
        // Sleek 2x2 rounded grid (matching Gamer CP layout icon feel)
        float sz = 4.6f * s;
        float gap = 1.4f * s;
        float x0 = cx - sz - gap * 0.5f;
        float y0 = cy - sz - gap * 0.5f;
        for (int r = 0; r < 2; ++r) {
            for (int c = 0; c < 2; ++c) {
                GraphicsPath cell;
                AddRoundedRectPath(cell, x0 + c * (sz + gap), y0 + r * (sz + gap), sz, sz, 1.5f * s);
                g.FillPath(&softFill, &cell);
                g.DrawPath(&pen, &cell);
            }
        }
        break;
    }
    case IconKind::Sparkles: {
        PointF star[8] = {
            PointF(cx, cy - 6.2f * s),
            PointF(cx + 1.6f * s, cy - 1.6f * s),
            PointF(cx + 6.2f * s, cy),
            PointF(cx + 1.6f * s, cy + 1.6f * s),
            PointF(cx, cy + 6.2f * s),
            PointF(cx - 1.6f * s, cy + 1.6f * s),
            PointF(cx - 6.2f * s, cy),
            PointF(cx - 1.6f * s, cy - 1.6f * s)
        };
        g.FillPolygon(&fill, star, 8);
        break;
    }
    case IconKind::Gauge: {
        g.DrawArc(&pen, cx - 6.2f * s, cy - 5.2f * s, 12.4f * s, 12.4f * s, 165.0f, 210.0f);
        g.DrawLine(&pen, cx, cy + 1.2f * s, cx + 3.6f * s, cy - 2.6f * s);
        g.FillEllipse(&fill, cx - 1.4f * s, cy - 0.2f * s, 2.8f * s, 2.8f * s);
        break;
    }
    case IconKind::Sliders: {
        g.DrawLine(&pen, cx - 6.0f * s, cy - 3.6f * s, cx + 6.0f * s, cy - 3.6f * s);
        g.DrawLine(&pen, cx - 6.0f * s, cy,            cx + 6.0f * s, cy);
        g.DrawLine(&pen, cx - 6.0f * s, cy + 3.6f * s, cx + 6.0f * s, cy + 3.6f * s);
        g.FillEllipse(&fill, cx - 3.5f * s, cy - 5.2f * s, 3.2f * s, 3.2f * s);
        g.FillEllipse(&fill, cx + 1.2f * s, cy - 1.6f * s, 3.2f * s, 3.2f * s);
        g.FillEllipse(&fill, cx - 1.8f * s, cy + 2.0f * s, 3.2f * s, 3.2f * s);
        break;
    }
    case IconKind::Refresh: {
        g.DrawArc(&pen, cx - 5.6f * s, cy - 5.6f * s, 11.2f * s, 11.2f * s, -45.0f, 290.0f);
        PointF head[3] = {
            PointF(cx + 4.4f * s, cy - 5.4f * s),
            PointF(cx + 5.6f * s, cy - 1.4f * s),
            PointF(cx + 1.6f * s, cy - 2.4f * s)
        };
        g.FillPolygon(&fill, head, 3);
        break;
    }
    case IconKind::Kofi: {
        // Ko-fi cup with handle and tiny bright heart inside
        GraphicsPath cup;
        AddRoundedRectPath(cup, cx - 6.0f * s, cy - 4.0f * s, 9.8f * s, 8.4f * s, 2.6f * s);
        g.FillPath(&softFill, &cup);
        g.DrawPath(&pen, &cup);
        g.DrawArc(&pen, cx + 2.4f * s, cy - 2.6f * s, 4.2f * s, 4.6f * s, -90.0f, 180.0f);
        // Tiny heart center
        SolidBrush heartBr(Color(255, 255, 94, 91));
        g.FillEllipse(&heartBr, cx - 3.0f * s, cy - 1.5f * s, 2.3f * s, 2.3f * s);
        g.FillEllipse(&heartBr, cx - 1.1f * s, cy - 1.5f * s, 2.3f * s, 2.3f * s);
        PointF tri[3] = {
            PointF(cx - 2.9f * s, cy - 0.1f * s),
            PointF(cx + 1.1f * s, cy - 0.1f * s),
            PointF(cx - 0.9f * s, cy + 2.3f * s)
        };
        g.FillPolygon(&heartBr, tri, 3);
        break;
    }
    case IconKind::Info: {
        g.FillEllipse(&softFill, cx - 6.2f * s, cy - 6.2f * s, 12.4f * s, 12.4f * s);
        g.DrawEllipse(&pen, cx - 6.2f * s, cy - 6.2f * s, 12.4f * s, 12.4f * s);
        g.FillEllipse(&fill, cx - 0.9f * s, cy - 3.9f * s, 1.8f * s, 1.8f * s);
        g.DrawLine(&pen, cx, cy - 0.6f * s, cx, cy + 3.4f * s);
        break;
    }
    case IconKind::CloseX: {
        Pen xPen(col, 1.75f * s);
        xPen.SetStartCap(LineCapRound);
        xPen.SetEndCap(LineCapRound);
        g.DrawLine(&xPen, cx - 4.4f * s, cy - 4.4f * s, cx + 4.4f * s, cy + 4.4f * s);
        g.DrawLine(&xPen, cx + 4.4f * s, cy - 4.4f * s, cx - 4.4f * s, cy + 4.4f * s);
        break;
    }
    case IconKind::Monitor: {
        GraphicsPath scrPath;
        AddRoundedRectPath(scrPath, cx - 6.8f * s, cy - 5.2f * s, 13.6f * s, 8.8f * s, 1.8f * s);
        g.FillPath(&softFill, &scrPath);
        g.DrawPath(&pen, &scrPath);
        g.DrawLine(&pen, cx, cy + 3.6f * s, cx, cy + 5.7f * s);
        g.DrawLine(&pen, cx - 3.4f * s, cy + 5.9f * s, cx + 3.4f * s, cy + 5.9f * s);
        break;
    }
    case IconKind::Clock: {
        g.FillEllipse(&softFill, cx - 6.0f * s, cy - 6.0f * s, 12.0f * s, 12.0f * s);
        g.DrawEllipse(&pen, cx - 6.0f * s, cy - 6.0f * s, 12.0f * s, 12.0f * s);
        g.DrawLine(&pen, cx, cy, cx, cy - 3.4f * s);
        g.DrawLine(&pen, cx, cy, cx + 2.6f * s, cy + 1.4f * s);
        break;
    }
    default:
        break;
    }
}

static void DrawDarkGlassBackground(Graphics& g, int w, int h, float s) {
    // Deep cosmic space-navy vertical gradient
    LinearGradientBrush bgBrush(
        PointF(0.0f, 0.0f),
        PointF(0.0f, static_cast<float>(h)),
        Color(255, 16, 23, 37),
        Color(255, 10, 15, 26));
    g.FillRectangle(&bgBrush, 0, 0, w, h);

    // Subtle ambient cyan/violet cosmic glow in top corners
    GraphicsPath glowLeft;
    glowLeft.AddEllipse(-w * 0.25f, -h * 0.25f, w * 0.95f, h * 0.55f);
    PathGradientBrush pgLeft(&glowLeft);
    pgLeft.SetCenterColor(Color(24, 56, 189, 248));
    Color trans(0, 56, 189, 248);
    INT cnt = 1;
    pgLeft.SetSurroundColors(&trans, &cnt);
    g.FillPath(&pgLeft, &glowLeft);

    GraphicsPath glowRight;
    glowRight.AddEllipse(w * 0.35f, -h * 0.22f, w * 0.85f, h * 0.50f);
    PathGradientBrush pgRight(&glowRight);
    pgRight.SetCenterColor(Color(18, 139, 92, 246));
    Color transV(0, 139, 92, 246);
    pgRight.SetSurroundColors(&transV, &cnt);
    g.FillPath(&pgRight, &glowRight);

    // Subtle top sheen border inside window
    Pen topSheen(Color(28, 148, 163, 184), 1.0f * s);
    g.DrawLine(&topSheen, 0.0f, 0.5f, static_cast<float>(w), 0.5f);
}

static void DrawMiniBatteryGauge(Graphics& g, float rightEdge, float midY, float s,
                                 int pct, bool charging, bool acOnline, const std::string& type) {
    Color barCol = BatteryColorForLevel(pct, charging);
    auto pctFont = MakeUiFont(11.5f * s, FontStyleBold);
    auto tagFont = MakeUiFont(9.5f * s, FontStyleRegular);

    std::wstring pctText = (pct < 0) ? L"Sleep" : (std::to_wstring(pct) + L"%");

    StringFormat sfRight;
    sfRight.SetAlignment(StringAlignmentFar);
    sfRight.SetLineAlignment(StringAlignmentCenter);

    float cursorX = rightEdge;

    // Optional charging bolt or AC badge on far right
    if (charging) {
        DrawLightningBolt(g, cursorX - 4.0f * s, midY, s * 0.88f, Color(255, 250, 204, 21));
        cursorX -= 11.0f * s;
    } else if (acOnline && type == "system") {
        float pillW = 20.0f * s;
        float pillH = 14.0f * s;
        GraphicsPath pill;
        AddRoundedRectPath(pill, cursorX - pillW, midY - pillH * 0.5f, pillW, pillH, 4.0f * s);
        SolidBrush pillBg(Color(42, 56, 189, 248));
        Pen pillBorder(Color(95, 56, 189, 248), 1.0f);
        g.FillPath(&pillBg, &pill);
        g.DrawPath(&pillBorder, &pill);
        SolidBrush pillTxt(Color(255, 125, 211, 252));
        StringFormat sfC;
        sfC.SetAlignment(StringAlignmentCenter);
        sfC.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(L"AC", -1, tagFont.get(), RectF(cursorX - pillW, midY - pillH * 0.5f, pillW, pillH), &sfC, &pillTxt);
        cursorX -= (pillW + 5.0f * s);
    }

    // Percentage text
    float pctW = 36.0f * s;
    SolidBrush pctBr(pct < 0 ? Color(255, 148, 163, 184) : Color(255, 226, 232, 240));
    g.DrawString(pctText.c_str(), -1, pctFont.get(),
        RectF(cursorX - pctW, midY - 10.0f * s, pctW, 20.0f * s), &sfRight, &pctBr);
    cursorX -= (pctW + 6.0f * s);

    // Visual mini battery progress bar pill
    float barW = 34.0f * s;
    float barH = 6.0f * s;
    float barX = cursorX - barW;
    float barY = midY - barH * 0.5f;

    GraphicsPath trackPath;
    AddRoundedRectPath(trackPath, barX, barY, barW, barH, barH * 0.5f);
    SolidBrush trackBr(Color(255, 27, 38, 56));
    g.FillPath(&trackBr, &trackPath);

    if (pct > 0) {
        int clamped = (std::min)(100, (std::max)(0, pct));
        float fillW = (std::max)(barH, barW * (static_cast<float>(clamped) / 100.0f));
        GraphicsPath fillPath;
        AddRoundedRectPath(fillPath, barX, barY, fillW, barH, barH * 0.5f);
        SolidBrush fillBr(barCol);
        g.FillPath(&fillBr, &fillPath);
    }
}

static std::vector<MenuItem> BuildMainMenuItems(const TraySnapshot& snap) {
    std::vector<MenuItem> items;

    // 1. Live telemetry header
    {
        MenuItem hdr;
        hdr.kind = ItemKind::TelemetryHeader;
        hdr.icon = IconKind::TelemetryChip;
        hdr.iconColor = Color(255, 100, 116, 139);
        hdr.label = FormatTelemetryLine(snap);
        hdr.enabled = false;
        items.push_back(std::move(hdr));
    }

    items.push_back(MenuItem{ ItemKind::Separator });

    // 2. Open Alien Cockpit (bold primary action)
    {
        MenuItem openItem;
        openItem.kind = ItemKind::Action;
        openItem.icon = IconKind::WindowOpen;
        openItem.iconColor = Color(255, 56, 189, 248);
        openItem.label = L"Open Alien Cockpit";
        openItem.rightText = snap.appVersion;
        openItem.rightColor = Color(255, 100, 116, 139);
        openItem.bold = true;
        openItem.action = "open";
        items.push_back(std::move(openItem));
    }

    // 3. Quick Jump... submenu
    {
        MenuItem jump;
        jump.kind = ItemKind::Action;
        jump.icon = IconKind::Compass;
        jump.iconColor = Color(255, 56, 189, 248);
        jump.label = L"Quick Jump...";

        auto addJump = [&](IconKind ic, Color col, const wchar_t* title, const char* act) {
            MenuItem sub;
            sub.kind = ItemKind::Action;
            sub.icon = ic;
            sub.iconColor = col;
            sub.label = title;
            sub.action = act;
            jump.children.push_back(std::move(sub));
        };
        addJump(IconKind::Sparkles, Color(255, 192, 132, 252), L"Lighting Studio",  "nav:lighting");
        addJump(IconKind::Gauge,    Color(255, 52, 211, 153),  L"Performance",      "nav:performance");
        addJump(IconKind::Fan,      Color(255, 45, 212, 191),  L"Fans & Thermals",  "nav:thermals");
        addJump(IconKind::Battery,  Color(255, 56, 189, 248),  L"Batteries",        "nav:battery");
        addJump(IconKind::Palette,  Color(255, 168, 85, 247),  L"Profiles",         "nav:profiles");
        addJump(IconKind::Sliders,  Color(255, 148, 163, 184), L"System",           "nav:settings");
        addJump(IconKind::Info,     Color(255, 56, 189, 248),  L"About",            "nav:about");

        items.push_back(std::move(jump));
    }

    items.push_back(MenuItem{ ItemKind::Separator });

    // 4. Connected Devices & Batteries (live bars + vector device icons)
    if (snap.batteries.empty()) {
        MenuItem empty;
        empty.kind = ItemKind::MutedInfo;
        empty.icon = IconKind::Battery;
        empty.iconColor = Color(255, 100, 116, 139);
        empty.label = L"No battery devices detected";
        empty.enabled = false;
        items.push_back(std::move(empty));
    } else {
        size_t count = (std::min)(snap.batteries.size(), static_cast<size_t>(6));
        for (size_t i = 0; i < count; ++i) {
            const auto& b = snap.batteries[i];
            MenuItem row;
            row.kind = ItemKind::BatteryRow;
            row.icon = IconForDeviceType(b.type);
            row.iconColor = ColorForDeviceType(b.type);
            if (b.type == "system") {
                row.label = L"Laptop";
            } else {
                row.label = Utf8ToWideSimple(b.name.empty() ? "Wireless Device" : b.name);
            }
            row.batteryPct = b.percentage;
            row.batteryCharging = b.charging;
            row.batteryAc = b.acOnline;
            row.batteryType = b.type;
            row.action = "nav:battery";
            items.push_back(std::move(row));
        }
    }

    items.push_back(MenuItem{ ItemKind::Separator });

    // 5. Lights Enabled toggle
    {
        MenuItem lights;
        lights.kind = ItemKind::Action;
        lights.icon = IconKind::Bulb;
        lights.iconColor = snap.lightsEffectiveOn
            ? (snap.lightsDimmed ? Color(255, 245, 158, 11) : Color(255, 250, 204, 21))
            : Color(255, 100, 116, 139);
        lights.label = L"Lights Enabled";
        lights.checked = snap.lightsOn;
        lights.rightText = snap.lightsEffectiveOn ? (snap.lightsDimmed ? L"DIM" : L"ON") : L"OFF";
        lights.rightColor = snap.lightsEffectiveOn
            ? (snap.lightsDimmed ? Color(255, 245, 158, 11) : Color(255, 34, 197, 94))
            : Color(255, 100, 116, 139);
        lights.action = "toggleLights";
        items.push_back(std::move(lights));
    }

    // 5b. Auto Screen Off (keep PC awake, no Windows lock)
    {
        MenuItem scr;
        scr.kind = ItemKind::Action;
        scr.icon = IconKind::Monitor;
        scr.iconColor = snap.autoScreenOff ? Color(255, 56, 189, 248) : Color(255, 100, 116, 139);
        scr.label = L"Auto Screen Off";
        scr.checked = snap.autoScreenOff;
        scr.rightText = snap.autoScreenOff ? FormatIdleTimeoutShort(snap.autoScreenOffSec) : L"OFF";
        scr.rightColor = snap.autoScreenOff ? Color(255, 56, 189, 248) : Color(255, 100, 116, 139);
        scr.action = "toggleAutoScreenOff";

        MenuItem toggleSub;
        toggleSub.kind = ItemKind::Action;
        toggleSub.icon = IconKind::Monitor;
        toggleSub.iconColor = scr.iconColor;
        toggleSub.label = snap.autoScreenOff ? L"Disable Auto Screen Off" : L"Enable Auto Screen Off";
        toggleSub.checked = snap.autoScreenOff;
        toggleSub.action = "toggleAutoScreenOff";
        scr.children.push_back(std::move(toggleSub));
        scr.children.push_back(MenuItem{ ItemKind::Separator });

        static const int kScreenPresets[] = { 30, 60, 120, 300, 600, 900, 1800 };
        for (int sec : kScreenPresets) {
            MenuItem p;
            p.kind = ItemKind::Action;
            p.icon = IconKind::Clock;
            p.iconColor = Color(255, 56, 189, 248);
            p.label = FormatIdleTimeoutShort(sec);
            p.checked = (snap.autoScreenOff && snap.autoScreenOffSec == sec);
            p.action = "screenOffSec:" + std::to_string(sec);
            scr.children.push_back(std::move(p));
        }
        scr.children.push_back(MenuItem{ ItemKind::Separator });
        MenuItem cfg;
        cfg.kind = ItemKind::Action;
        cfg.icon = IconKind::Sliders;
        cfg.iconColor = Color(255, 148, 163, 184);
        cfg.label = L"Configure in System...";
        cfg.action = "nav:settings";
        scr.children.push_back(std::move(cfg));

        items.push_back(std::move(scr));
    }

    // 5c. Auto Keyboard Off (LEDs off only, chassis & mouse remain active)
    {
        MenuItem kbd;
        kbd.kind = ItemKind::Action;
        kbd.icon = IconKind::Keyboard;
        kbd.iconColor = snap.autoKbdOff ? Color(255, 168, 85, 247) : Color(255, 100, 116, 139);
        kbd.label = L"Auto Keyboard Off";
        kbd.checked = snap.autoKbdOff;
        kbd.rightText = snap.autoKbdOff ? FormatIdleTimeoutShort(snap.autoKbdOffSec) : L"OFF";
        kbd.rightColor = snap.autoKbdOff ? Color(255, 168, 85, 247) : Color(255, 100, 116, 139);
        kbd.action = "toggleAutoKbdOff";

        MenuItem toggleSub;
        toggleSub.kind = ItemKind::Action;
        toggleSub.icon = IconKind::Keyboard;
        toggleSub.iconColor = kbd.iconColor;
        toggleSub.label = snap.autoKbdOff ? L"Disable Auto Keyboard Off" : L"Enable Auto Keyboard Off";
        toggleSub.checked = snap.autoKbdOff;
        toggleSub.action = "toggleAutoKbdOff";
        kbd.children.push_back(std::move(toggleSub));
        kbd.children.push_back(MenuItem{ ItemKind::Separator });

        static const int kKbdPresets[] = { 15, 30, 60, 120, 300, 600 };
        for (int sec : kKbdPresets) {
            MenuItem p;
            p.kind = ItemKind::Action;
            p.icon = IconKind::Clock;
            p.iconColor = Color(255, 168, 85, 247);
            p.label = FormatIdleTimeoutShort(sec);
            p.checked = (snap.autoKbdOff && snap.autoKbdOffSec == sec);
            p.action = "kbdOffSec:" + std::to_string(sec);
            kbd.children.push_back(std::move(p));
        }
        kbd.children.push_back(MenuItem{ ItemKind::Separator });
        MenuItem cfg;
        cfg.kind = ItemKind::Action;
        cfg.icon = IconKind::Sliders;
        cfg.iconColor = Color(255, 148, 163, 184);
        cfg.label = L"Configure in System...";
        cfg.action = "nav:settings";
        kbd.children.push_back(std::move(cfg));

        items.push_back(std::move(kbd));
    }

    // 6. Thermal Mode submenu
    {
        MenuItem therm;
        therm.kind = ItemKind::Action;
        therm.icon = IconKind::Fan;
        therm.iconColor = Color(255, 45, 212, 191);
        therm.label = L"Thermal Mode";
        therm.rightText = PerfProfileDisplayName(snap.activePerfProfile);
        therm.rightColor = Color(255, 148, 163, 184);

        auto addMode = [&](const char* key, const wchar_t* title, Color col) {
            MenuItem sub;
            sub.kind = ItemKind::Action;
            sub.icon = IconKind::Fan;
            sub.iconColor = col;
            sub.label = title;
            sub.checked = (snap.activePerfProfile == key);
            sub.action = std::string("perf:") + key;
            therm.children.push_back(std::move(sub));
        };
        addMode("quiet",       L"Quiet",       Color(255, 56, 189, 248));
        addMode("balanced",    L"Balanced",    Color(255, 52, 211, 153));
        addMode("performance", L"Performance", Color(255, 245, 158, 11));
        addMode("overdrive",   L"Overdrive",   Color(255, 244, 63, 94));
        items.push_back(std::move(therm));
    }

    // 7. Lighting Profile submenu
    if (!snap.profiles.empty()) {
        MenuItem prof;
        prof.kind = ItemKind::Action;
        prof.icon = IconKind::Palette;
        prof.iconColor = Color(255, 168, 85, 247);
        prof.label = L"Lighting Profile";
        prof.rightText = snap.activeProfileName;
        prof.rightColor = Color(255, 148, 163, 184);

        for (const auto& p : snap.profiles) {
            MenuItem sub;
            sub.kind = ItemKind::Action;
            sub.icon = IconKind::Sparkles;
            sub.iconColor = p.active ? Color(255, 192, 132, 252) : Color(255, 129, 140, 248);
            sub.label = p.name;
            sub.checked = p.active;
            sub.action = "profile:" + std::to_string(p.index);
            prof.children.push_back(std::move(sub));
        }
        items.push_back(std::move(prof));
    }

    items.push_back(MenuItem{ ItemKind::Separator });

    // 8. Check for Updates...
    {
        MenuItem upd;
        upd.kind = ItemKind::Action;
        upd.icon = IconKind::Refresh;
        upd.iconColor = Color(255, 56, 189, 248);
        upd.label = L"Check for Updates...";
        upd.action = "checkUpdate";
        items.push_back(std::move(upd));
    }

    // 9. Support me on Ko-fi
    {
        MenuItem kofi;
        kofi.kind = ItemKind::Action;
        kofi.icon = IconKind::Kofi;
        kofi.iconColor = Color(255, 167, 139, 250);
        kofi.label = L"Support me on Ko-fi";
        kofi.action = "kofi";
        items.push_back(std::move(kofi));
    }

    // 10. Exit Alien Cockpit
    {
        MenuItem exitItem;
        exitItem.kind = ItemKind::Action;
        exitItem.icon = IconKind::CloseX;
        exitItem.iconColor = Color(255, 244, 63, 94);
        exitItem.label = L"Exit Alien Cockpit";
        exitItem.dangerHover = true;
        exitItem.action = "exit";
        items.push_back(std::move(exitItem));
    }

    return items;
}

static SIZE LayoutMenuItems(std::vector<MenuItem>& items, int widthPx, float s) {
    int padY = static_cast<int>(std::round(8.0f * s));
    int y = padY;
    for (auto& item : items) {
        int h = 0;
        switch (item.kind) {
        case ItemKind::TelemetryHeader: h = static_cast<int>(std::round(32.0f * s)); break;
        case ItemKind::Separator:       h = static_cast<int>(std::round(11.0f * s)); break;
        case ItemKind::BatteryRow:      h = static_cast<int>(std::round(32.0f * s)); break;
        case ItemKind::MutedInfo:       h = static_cast<int>(std::round(28.0f * s)); break;
        case ItemKind::Action:          h = static_cast<int>(std::round(34.0f * s)); break;
        }
        item.rect = { 0, y, widthPx, y + h };
        y += h;
    }
    SIZE sz{ widthPx, y + padY };
    return sz;
}

static void RenderMenuSurface(HWND hwnd, const std::vector<MenuItem>& items, int hoverIdx, bool isSubmenu) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    float s = GetScaleForHwnd(hwnd);

    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd, &ps);

    HDC memDc = CreateCompatibleDC(hdc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(memDc, hBmp);

    {
        Graphics g(memDc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

        DrawDarkGlassBackground(g, w, h, s);

        auto fontRegular = MakeUiFont(13.5f * s, FontStyleRegular);
        auto fontBold    = MakeUiFont(13.5f * s, FontStyleBold);
        auto fontSmall   = MakeUiFont(12.2f * s, FontStyleRegular);
        auto fontBadge   = MakeUiFont(11.5f * s, FontStyleRegular);

        StringFormat sfLeft;
        sfLeft.SetAlignment(StringAlignmentNear);
        sfLeft.SetLineAlignment(StringAlignmentCenter);
        sfLeft.SetTrimming(StringTrimmingEllipsisCharacter);
        sfLeft.SetFormatFlags(StringFormatFlagsNoWrap);

        StringFormat sfRight;
        sfRight.SetAlignment(StringAlignmentFar);
        sfRight.SetLineAlignment(StringAlignmentCenter);
        sfRight.SetTrimming(StringTrimmingEllipsisCharacter);
        sfRight.SetFormatFlags(StringFormatFlagsNoWrap);

        float marginX = 7.0f * s;
        float checkX  = 19.0f * s;
        float iconX   = isSubmenu ? 35.0f * s : 39.0f * s;
        float textX   = isSubmenu ? 52.0f * s : 57.0f * s;
        float rightPad = 14.0f * s;

        for (size_t i = 0; i < items.size(); ++i) {
            const auto& it = items[i];
            float y0 = static_cast<float>(it.rect.top);
            float rowH = static_cast<float>(it.rect.bottom - it.rect.top);
            float midY = y0 + rowH * 0.5f;

            if (it.kind == ItemKind::Separator) {
                Pen sepPen(Color(255, 31, 43, 62), 1.0f);
                g.DrawLine(&sepPen, 12.0f * s, midY, static_cast<float>(w) - 12.0f * s, midY);
                continue;
            }

            bool hovered = (static_cast<int>(i) == hoverIdx && it.enabled);
            if (hovered) {
                GraphicsPath pill;
                AddRoundedRectPath(pill, marginX, y0 + 1.5f * s,
                    static_cast<float>(w) - marginX * 2.0f, rowH - 3.0f * s, 6.0f * s);
                SolidBrush hoverBg(it.dangerHover
                    ? Color(56, 244, 63, 94)
                    : Color(255, 29, 41, 61));
                Pen hoverBorder(it.dangerHover
                    ? Color(90, 244, 63, 94)
                    : Color(55, 56, 189, 248), 1.0f);
                g.FillPath(&hoverBg, &pill);
                g.DrawPath(&hoverBorder, &pill);
            }

            if (it.kind == ItemKind::TelemetryHeader) {
                DrawVectorIcon(g, it.icon, iconX, midY, s * 0.92f, it.iconColor);
                SolidBrush txtBr(Color(255, 148, 163, 184));
                g.DrawString(it.label.c_str(), -1, fontSmall.get(),
                    RectF(textX, y0, static_cast<float>(w) - textX - rightPad, rowH), &sfLeft, &txtBr);
                continue;
            }

            if (it.kind == ItemKind::MutedInfo) {
                DrawVectorIcon(g, it.icon, iconX, midY, s * 0.9f, it.iconColor);
                SolidBrush txtBr(Color(255, 115, 130, 152));
                g.DrawString(it.label.c_str(), -1, fontSmall.get(),
                    RectF(textX, y0, static_cast<float>(w) - textX - rightPad, rowH), &sfLeft, &txtBr);
                continue;
            }

            if (it.kind == ItemKind::BatteryRow) {
                DrawVectorIcon(g, it.icon, iconX, midY, s * 0.95f, it.iconColor);
                float gaugeReserve = (it.batteryCharging || (it.batteryAc && it.batteryType == "system"))
                    ? 106.0f * s
                    : 88.0f * s;
                SolidBrush labelBr(Color(255, 226, 232, 240));
                g.DrawString(it.label.c_str(), -1, fontSmall.get(),
                    RectF(textX, y0, (std::max)(40.0f * s, static_cast<float>(w) - textX - gaugeReserve - rightPad), rowH),
                    &sfLeft, &labelBr);
                DrawMiniBatteryGauge(g, static_cast<float>(w) - rightPad, midY, s,
                    it.batteryPct, it.batteryCharging, it.batteryAc, it.batteryType);
                continue;
            }

            // ItemKind::Action
            if (it.checked) {
                DrawCheckmark(g, checkX, midY, s, Color(255, 34, 197, 94));
            }
            DrawVectorIcon(g, it.icon, iconX, midY, s, it.iconColor);

            float rightReserve = rightPad;
            if (!it.children.empty()) {
                DrawSubmenuChevron(g, static_cast<float>(w) - 16.0f * s, midY, s,
                    hovered ? Color(255, 226, 232, 240) : Color(255, 148, 163, 184));
                rightReserve += 14.0f * s;
            }
            if (!it.rightText.empty()) {
                float badgeW = (it.rightText.size() <= 6) ? (62.0f * s) : (92.0f * s);
                SolidBrush badgeBr(it.rightColor);
                g.DrawString(it.rightText.c_str(), -1, fontBadge.get(),
                    RectF(static_cast<float>(w) - rightReserve - badgeW, y0, badgeW, rowH),
                    &sfRight, &badgeBr);
                rightReserve += badgeW + 6.0f * s;
            }

            SolidBrush textBr(it.dangerHover && hovered
                ? Color(255, 254, 205, 211)
                : Color(255, 241, 245, 249));
            Font* chosenFont = it.bold ? fontBold.get() : fontRegular.get();
            g.DrawString(it.label.c_str(), -1, chosenFont,
                RectF(textX, y0, (std::max)(40.0f * s, static_cast<float>(w) - textX - rightReserve), rowH),
                &sfLeft, &textBr);
        }
    }

    BitBlt(hdc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
    SelectObject(memDc, oldBmp);
    DeleteObject(hBmp);
    DeleteDC(memDc);
    EndPaint(hwnd, &ps);
}

static void CloseSubMenu() {
    if (g_mainMenuHwnd) {
        KillTimer(g_mainMenuHwnd, TIMER_SUBMENU_CLOSE);
    }
    if (g_subMenuHwnd && IsWindow(g_subMenuHwnd)) {
        DestroyWindow(g_subMenuHwnd);
    }
    g_subMenuHwnd = nullptr;
    g_subItems.clear();
    g_subHoverIdx = -1;
    g_openSubParentIdx = -1;
    g_subMouseTracking = false;
}

static LRESULT CALLBACK MenuOutsideClickHook(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_mainMenuHwnd && IsWindow(g_mainMenuHwnd)) {
        if (wParam == WM_LBUTTONDOWN || wParam == WM_RBUTTONDOWN ||
            wParam == WM_MBUTTONDOWN || wParam == WM_NCLBUTTONDOWN ||
            wParam == WM_NCRBUTTONDOWN) {
            const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
            POINT pt = ms->pt;
            RECT mainRc{};
            GetWindowRect(g_mainMenuHwnd, &mainRc);
            bool inside = (PtInRect(&mainRc, pt) != FALSE);
            if (!inside && g_subMenuHwnd && IsWindow(g_subMenuHwnd)) {
                RECT subRc{};
                GetWindowRect(g_subMenuHwnd, &subRc);
                inside = (PtInRect(&subRc, pt) != FALSE);
            }
            if (!inside) {
                PostMessageW(g_mainMenuHwnd, WM_APP_DISMISS_MENU, 0, 0);
            }
        }
    }
    return CallNextHookEx(g_menuMouseHook, nCode, wParam, lParam);
}

static void CloseContextMenu() {
    if (g_menuMouseHook) {
        UnhookWindowsHookEx(g_menuMouseHook);
        g_menuMouseHook = nullptr;
    }
    CloseSubMenu();
    if (g_mainMenuHwnd && IsWindow(g_mainMenuHwnd)) {
        KillTimer(g_mainMenuHwnd, TIMER_MENU_REFRESH);
        DestroyWindow(g_mainMenuHwnd);
    }
    g_mainMenuHwnd = nullptr;
    g_mainItems.clear();
    g_mainHoverIdx = -1;
    g_mainMouseTracking = false;
    g_menuCallback = nullptr;
}

static void TriggerItemAction(std::string action) {
    ActionCallback cb = std::move(g_menuCallback);
    CloseContextMenu();
    if (cb && !action.empty()) {
        cb(action);
    }
}

static int HitTestItems(const std::vector<MenuItem>& items, int y) {
    for (size_t i = 0; i < items.size(); ++i) {
        if (y >= items[i].rect.top && y < items[i].rect.bottom) {
            return items[i].enabled ? static_cast<int>(i) : -1;
        }
    }
    return -1;
}

static void OpenSubMenuForIndex(int parentIdx) {
    if (!g_mainMenuHwnd || parentIdx < 0 || parentIdx >= static_cast<int>(g_mainItems.size())) {
        CloseSubMenu();
        return;
    }
    const auto& parent = g_mainItems[parentIdx];
    if (parent.children.empty()) {
        CloseSubMenu();
        return;
    }
    if (g_openSubParentIdx == parentIdx && g_subMenuHwnd && IsWindow(g_subMenuHwnd)) {
        return;
    }

    CloseSubMenu();
    g_openSubParentIdx = parentIdx;
    g_subItems = parent.children;

    float s = GetScaleForHwnd(g_mainMenuHwnd);
    int subW = static_cast<int>(std::round(232.0f * s));
    SIZE subSz = LayoutMenuItems(g_subItems, subW, s);

    RECT mainRc{};
    GetWindowRect(g_mainMenuHwnd, &mainRc);
    POINT anchor{ mainRc.right, mainRc.top + parent.rect.top };

    HMONITOR hMon = MonitorFromRect(&mainRc, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    int x = mainRc.right - static_cast<int>(std::round(2.0f * s));
    if (x + subSz.cx > mi.rcWork.right - 4) {
        x = mainRc.left - subSz.cx + static_cast<int>(std::round(2.0f * s));
    }
    if (x < mi.rcWork.left + 4) x = mi.rcWork.left + 4;

    int y = anchor.y - static_cast<int>(std::round(6.0f * s));
    if (y + subSz.cy > mi.rcWork.bottom - 4) {
        y = mi.rcWork.bottom - subSz.cy - 4;
    }
    if (y < mi.rcWork.top + 4) y = mi.rcWork.top + 4;

    g_subMenuHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kSubMenuClass,
        L"",
        WS_POPUP,
        x, y, subSz.cx, subSz.cy,
        g_mainMenuHwnd,
        nullptr,
        g_hInst,
        nullptr);

    if (g_subMenuHwnd) {
        ApplyWin11DarkRoundedFrame(g_subMenuHwnd);
        ShowWindow(g_subMenuHwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(g_subMenuHwnd);
    }
}

static LRESULT CALLBACK SubMenuWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        RenderMenuSurface(hwnd, g_subItems, g_subHoverIdx, true);
        return 0;

    case WM_MOUSEMOVE: {
        if (g_mainMenuHwnd) {
            KillTimer(g_mainMenuHwnd, TIMER_SUBMENU_CLOSE);
        }
        if (!g_subMouseTracking) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            g_subMouseTracking = true;
        }
        int y = GET_Y_LPARAM(lParam);
        int idx = HitTestItems(g_subItems, y);
        if (idx != g_subHoverIdx) {
            g_subHoverIdx = idx;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g_subMouseTracking = false;
        if (g_subHoverIdx != -1) {
            g_subHoverIdx = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONUP: {
        int y = GET_Y_LPARAM(lParam);
        int idx = HitTestItems(g_subItems, y);
        if (idx >= 0 && idx < static_cast<int>(g_subItems.size())) {
            TriggerItemAction(g_subItems[idx].action);
        }
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static int NextSelectableIndex(const std::vector<MenuItem>& items, int cur, int dir) {
    int n = static_cast<int>(items.size());
    if (n == 0) return -1;
    int idx = cur;
    for (int step = 0; step < n; ++step) {
        idx = (idx + dir + n) % n;
        if (items[idx].enabled && items[idx].kind != ItemKind::Separator) {
            return idx;
        }
    }
    return -1;
}

static LRESULT CALLBACK MainMenuWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        RenderMenuSurface(hwnd, g_mainItems, g_mainHoverIdx, false);
        return 0;

    case WM_MOUSEMOVE: {
        if (!g_mainMouseTracking) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            g_mainMouseTracking = true;
        }
        int y = GET_Y_LPARAM(lParam);
        int idx = HitTestItems(g_mainItems, y);
        if (idx != g_mainHoverIdx) {
            g_mainHoverIdx = idx;
            InvalidateRect(hwnd, nullptr, FALSE);
            if (idx >= 0 && !g_mainItems[idx].children.empty()) {
                KillTimer(hwnd, TIMER_SUBMENU_CLOSE);
                OpenSubMenuForIndex(idx);
            } else if (g_subMenuHwnd) {
                SetTimer(hwnd, TIMER_SUBMENU_CLOSE, 180, nullptr);
            }
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g_mainMouseTracking = false;
        if (g_subMenuHwnd && IsWindow(g_subMenuHwnd)) {
            POINT pt{};
            GetCursorPos(&pt);
            RECT subRc{};
            GetWindowRect(g_subMenuHwnd, &subRc);
            if (PtInRect(&subRc, pt)) {
                return 0;
            }
        }
        if (g_mainHoverIdx != g_openSubParentIdx) {
            g_mainHoverIdx = g_openSubParentIdx;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONUP: {
        int y = GET_Y_LPARAM(lParam);
        int idx = HitTestItems(g_mainItems, y);
        if (idx >= 0 && idx < static_cast<int>(g_mainItems.size())) {
            if (!g_mainItems[idx].action.empty()) {
                TriggerItemAction(g_mainItems[idx].action);
            } else if (!g_mainItems[idx].children.empty()) {
                OpenSubMenuForIndex(idx);
            }
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            if (g_subMenuHwnd) {
                CloseSubMenu();
            } else {
                CloseContextMenu();
            }
            return 0;
        } else if (wParam == VK_DOWN) {
            g_mainHoverIdx = NextSelectableIndex(g_mainItems, g_mainHoverIdx, +1);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        } else if (wParam == VK_UP) {
            g_mainHoverIdx = NextSelectableIndex(g_mainItems, g_mainHoverIdx < 0 ? 0 : g_mainHoverIdx, -1);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        } else if (wParam == VK_RIGHT) {
            if (g_mainHoverIdx >= 0 && !g_mainItems[g_mainHoverIdx].children.empty()) {
                OpenSubMenuForIndex(g_mainHoverIdx);
            }
            return 0;
        } else if (wParam == VK_LEFT) {
            if (g_subMenuHwnd) CloseSubMenu();
            return 0;
        } else if (wParam == VK_RETURN) {
            if (g_mainHoverIdx >= 0 && g_mainHoverIdx < static_cast<int>(g_mainItems.size())) {
                if (!g_mainItems[g_mainHoverIdx].action.empty()) {
                    TriggerItemAction(g_mainItems[g_mainHoverIdx].action);
                } else if (!g_mainItems[g_mainHoverIdx].children.empty()) {
                    OpenSubMenuForIndex(g_mainHoverIdx);
                }
            }
            return 0;
        }
        break;

    case WM_TIMER:
        if (wParam == TIMER_SUBMENU_CLOSE) {
            KillTimer(hwnd, TIMER_SUBMENU_CLOSE);
            if (g_subMenuHwnd && IsWindow(g_subMenuHwnd)) {
                POINT pt{};
                GetCursorPos(&pt);
                RECT subRc{};
                GetWindowRect(g_subMenuHwnd, &subRc);
                if (!PtInRect(&subRc, pt)) {
                    CloseSubMenu();
                }
            }
            return 0;
        } else if (wParam == TIMER_MENU_REFRESH) {
            if (g_menuProvider && !g_mainItems.empty() && g_mainItems[0].kind == ItemKind::TelemetryHeader) {
                TraySnapshot fresh = g_menuProvider();
                g_mainItems[0].label = FormatTelemetryLine(fresh);
                InvalidateRect(hwnd, &g_mainItems[0].rect, FALSE);
            }
            return 0;
        }
        break;

    case WM_APP_DISMISS_MENU:
        CloseContextMenu();
        return 0;

    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE) {
            HWND other = reinterpret_cast<HWND>(lParam);
            if (other != g_subMenuHwnd && other != hwnd) {
                CloseContextMenu();
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Custom Dark Glass Hover HUD Card (Mouse Over Tray Icon)
// ---------------------------------------------------------------------------

static SIZE ComputeHoverCardSize(const TraySnapshot& snap, float s) {
    int w = static_cast<int>(std::round(296.0f * s));
    int topHeaderH = static_cast<int>(std::round(36.0f * s));
    int telemRowH  = static_cast<int>(std::round(28.0f * s));
    int dividerH   = static_cast<int>(std::round(10.0f * s));
    size_t battCount = snap.batteries.empty() ? 1 : (std::min)(snap.batteries.size(), static_cast<size_t>(6));
    int battRowsH  = static_cast<int>(std::round(static_cast<float>(battCount) * 28.0f * s));
    int padBottom  = static_cast<int>(std::round(10.0f * s));
    return SIZE{ w, topHeaderH + telemRowH + dividerH + battRowsH + padBottom };
}

static void RenderHoverCard(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    float s = GetScaleForHwnd(hwnd);

    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd, &ps);

    HDC memDc = CreateCompatibleDC(hdc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(memDc, hBmp);

    {
        Graphics g(memDc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

        DrawDarkGlassBackground(g, w, h, s);

        auto fontTitle = MakeUiFont(13.0f * s, FontStyleBold);
        auto fontSmall = MakeUiFont(11.6f * s, FontStyleRegular);
        auto fontPill  = MakeUiFont(10.2f * s, FontStyleBold);

        StringFormat sfLeft;
        sfLeft.SetAlignment(StringAlignmentNear);
        sfLeft.SetLineAlignment(StringAlignmentCenter);
        sfLeft.SetTrimming(StringTrimmingEllipsisCharacter);
        sfLeft.SetFormatFlags(StringFormatFlagsNoWrap);

        StringFormat sfCenter;
        sfCenter.SetAlignment(StringAlignmentCenter);
        sfCenter.SetLineAlignment(StringAlignmentCenter);

        float padX = 14.0f * s;
        float y = 6.0f * s;

        // Top Title Row: Alien Cockpit + Lights Status Pill
        float titleH = 28.0f * s;
        float titleMid = y + titleH * 0.5f;
        DrawVectorIcon(g, IconKind::Sparkles, padX + 7.0f * s, titleMid, s * 0.88f, Color(255, 56, 189, 248));
        SolidBrush titleBr(Color(255, 241, 245, 249));
        g.DrawString(L"Alien Cockpit", -1, fontTitle.get(),
            RectF(padX + 20.0f * s, y, 140.0f * s, titleH), &sfLeft, &titleBr);

        // Status pill on right
        std::wstring pillText = g_hoverSnap.lightsEffectiveOn
            ? (g_hoverSnap.lightsDimmed ? L"LIGHTS DIM" : L"LIGHTS ON")
            : L"LIGHTS OFF";
        Color pillCol = g_hoverSnap.lightsEffectiveOn
            ? (g_hoverSnap.lightsDimmed ? Color(255, 245, 158, 11) : Color(255, 34, 197, 94))
            : Color(255, 148, 163, 184);
        float pillW = 78.0f * s;
        float pillH = 19.0f * s;
        float pillX = static_cast<float>(w) - padX - pillW;
        float pillY = titleMid - pillH * 0.5f;
        GraphicsPath pillPath;
        AddRoundedRectPath(pillPath, pillX, pillY, pillW, pillH, pillH * 0.5f);
        SolidBrush pillBg(Color(34, pillCol.GetR(), pillCol.GetG(), pillCol.GetB()));
        Pen pillBorder(Color(95, pillCol.GetR(), pillCol.GetG(), pillCol.GetB()), 1.0f);
        g.FillPath(&pillBg, &pillPath);
        g.DrawPath(&pillBorder, &pillPath);
        SolidBrush pillTxtBr(pillCol);
        g.DrawString(pillText.c_str(), -1, fontPill.get(), RectF(pillX, pillY, pillW, pillH), &sfCenter, &pillTxtBr);

        y += titleH;

        // Live Telemetry Strip
        float telemH = 26.0f * s;
        float telemMid = y + telemH * 0.5f;
        GraphicsPath telemPill;
        AddRoundedRectPath(telemPill, padX - 2.0f * s, y + 2.0f * s,
            static_cast<float>(w) - (padX - 2.0f * s) * 2.0f, telemH - 4.0f * s, 6.0f * s);
        SolidBrush telemBg(Color(145, 20, 30, 48));
        g.FillPath(&telemBg, &telemPill);

        DrawVectorIcon(g, IconKind::TelemetryChip, padX + 9.0f * s, telemMid, s * 0.82f, Color(255, 100, 116, 139));
        std::wstring telemStr = FormatTelemetryLine(g_hoverSnap);
        SolidBrush telemBr(Color(255, 186, 200, 218));
        g.DrawString(telemStr.c_str(), -1, fontSmall.get(),
            RectF(padX + 22.0f * s, y, static_cast<float>(w) - padX * 2.0f - 22.0f * s, telemH),
            &sfLeft, &telemBr);

        y += telemH + 4.0f * s;

        // Divider
        Pen sepPen(Color(255, 31, 43, 62), 1.0f);
        g.DrawLine(&sepPen, padX, y + 3.0f * s, static_cast<float>(w) - padX, y + 3.0f * s);
        y += 8.0f * s;

        // Connected Device Batteries
        float rowH = 28.0f * s;
        if (g_hoverSnap.batteries.empty()) {
            float midY = y + rowH * 0.5f;
            DrawVectorIcon(g, IconKind::Battery, padX + 8.0f * s, midY, s * 0.85f, Color(255, 100, 116, 139));
            SolidBrush mutedBr(Color(255, 115, 130, 152));
            g.DrawString(L"No battery devices detected", -1, fontSmall.get(),
                RectF(padX + 24.0f * s, y, static_cast<float>(w) - padX * 2.0f - 24.0f * s, rowH),
                &sfLeft, &mutedBr);
        } else {
            size_t count = (std::min)(g_hoverSnap.batteries.size(), static_cast<size_t>(6));
            for (size_t i = 0; i < count; ++i) {
                const auto& b = g_hoverSnap.batteries[i];
                float midY = y + rowH * 0.5f;
                DrawVectorIcon(g, IconForDeviceType(b.type), padX + 8.0f * s, midY, s * 0.9f, ColorForDeviceType(b.type));

                std::wstring label = (b.type == "system")
                    ? L"Laptop"
                    : Utf8ToWideSimple(b.name.empty() ? "Wireless Device" : b.name);
                float gaugeReserve = (b.charging || (b.acOnline && b.type == "system"))
                    ? 106.0f * s
                    : 88.0f * s;
                SolidBrush devBr(Color(255, 226, 232, 240));
                g.DrawString(label.c_str(), -1, fontSmall.get(),
                    RectF(padX + 24.0f * s, y,
                        (std::max)(40.0f * s, static_cast<float>(w) - padX * 2.0f - 24.0f * s - gaugeReserve),
                        rowH),
                    &sfLeft, &devBr);

                DrawMiniBatteryGauge(g, static_cast<float>(w) - padX, midY, s,
                    b.percentage, b.charging, b.acOnline, b.type);

                y += rowH;
            }
        }
    }

    BitBlt(hdc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
    SelectObject(memDc, oldBmp);
    DeleteObject(hBmp);
    DeleteDC(memDc);
    EndPaint(hwnd, &ps);
}

static void PositionAndShowHoverCard() {
    if (!g_hoverHwnd || !IsWindow(g_hoverHwnd) || !g_hoverProvider || IsContextMenuOpen()) {
        return;
    }

    g_hoverSnap = g_hoverProvider();

    // Query tray icon rect (works for taskbar and Win11 overflow flyout)
    RECT iconRc{};
    bool gotIconRect = false;
    if (g_hoverOwnerHwnd && g_hoverTrayIconId != 0) {
        NOTIFYICONIDENTIFIER nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = g_hoverOwnerHwnd;
        nid.uID = g_hoverTrayIconId;
        if (SUCCEEDED(Shell_NotifyIconGetRect(&nid, &iconRc)) &&
            (iconRc.right > iconRc.left) && (iconRc.bottom > iconRc.top)) {
            gotIconRect = true;
        }
    }
    POINT cur{};
    GetCursorPos(&cur);
    if (!gotIconRect) {
        iconRc = { cur.x - 16, cur.y - 16, cur.x + 16, cur.y + 16 };
    }
    g_hoverIconRect = iconRc;

    // Verify cursor is still over the tray icon before showing
    RECT hitZone = iconRc;
    InflateRect(&hitZone, 14, 14);
    if (!PtInRect(&hitZone, cur)) {
        g_hoverPending = false;
        return;
    }

    float s = GetScaleForPoint(cur);
    SIZE sz = ComputeHoverCardSize(g_hoverSnap, s);

    HMONITOR hMon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    int gap = static_cast<int>(std::round(10.0f * s));
    int iconMidX = (iconRc.left + iconRc.right) / 2;
    int x = iconMidX - sz.cx / 2;
    int y = iconRc.top - sz.cy - gap;

    // If taskbar is at top of screen, place card below icon
    if (y < mi.rcWork.top + 6) {
        y = iconRc.bottom + gap;
    }
    // Clamp horizontally within work area
    if (x + sz.cx > mi.rcWork.right - 8) x = mi.rcWork.right - sz.cx - 8;
    if (x < mi.rcWork.left + 8) x = mi.rcWork.left + 8;
    if (y + sz.cy > mi.rcWork.bottom - 8) y = mi.rcWork.bottom - sz.cy - 8;

    SetWindowPos(g_hoverHwnd, HWND_TOPMOST, x, y, sz.cx, sz.cy,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);
    ApplyWin11DarkRoundedFrame(g_hoverHwnd);
    InvalidateRect(g_hoverHwnd, nullptr, FALSE);
    UpdateWindow(g_hoverHwnd);

    g_hoverVisible = true;
    g_hoverPending = false;
    SetTimer(g_hoverHwnd, TIMER_HOVER_WATCH, 110, nullptr);
    SetTimer(g_hoverHwnd, TIMER_HOVER_REFRESH, 1200, nullptr);
}

static LRESULT CALLBACK HoverCardWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        RenderHoverCard(hwnd);
        return 0;

    case WM_TIMER:
        if (wParam == TIMER_HOVER_SHOW) {
            KillTimer(hwnd, TIMER_HOVER_SHOW);
            PositionAndShowHoverCard();
            return 0;
        } else if (wParam == TIMER_HOVER_WATCH) {
            if (!g_hoverVisible || IsContextMenuOpen() ||
                (GetAsyncKeyState(VK_LBUTTON) & 0x8000) ||
                (GetAsyncKeyState(VK_RBUTTON) & 0x8000)) {
                HideHoverCard();
                return 0;
            }
            POINT cur{};
            GetCursorPos(&cur);
            RECT hitZone = g_hoverIconRect;
            InflateRect(&hitZone, 14, 14);
            if (!PtInRect(&hitZone, cur)) {
                HideHoverCard();
            }
            return 0;
        } else if (wParam == TIMER_HOVER_REFRESH) {
            if (g_hoverVisible && g_hoverProvider) {
                size_t prevCount = g_hoverSnap.batteries.size();
                g_hoverSnap = g_hoverProvider();
                if (g_hoverSnap.batteries.size() != prevCount) {
                    PositionAndShowHoverCard();
                } else {
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void Init(HINSTANCE hInst) {
    if (g_initialized) return;
    g_hInst = hInst;

    GdiplusStartupInput input;
    GdiplusStartup(&g_gdiplusToken, &input, nullptr);

    WNDCLASSEXW wcMain{};
    wcMain.cbSize = sizeof(wcMain);
    wcMain.style = CS_DROPSHADOW;
    wcMain.lpfnWndProc = MainMenuWndProc;
    wcMain.hInstance = hInst;
    wcMain.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wcMain.lpszClassName = kMainMenuClass;
    RegisterClassExW(&wcMain);

    WNDCLASSEXW wcSub{};
    wcSub.cbSize = sizeof(wcSub);
    wcSub.style = CS_DROPSHADOW;
    wcSub.lpfnWndProc = SubMenuWndProc;
    wcSub.hInstance = hInst;
    wcSub.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wcSub.lpszClassName = kSubMenuClass;
    RegisterClassExW(&wcSub);

    WNDCLASSEXW wcHover{};
    wcHover.cbSize = sizeof(wcHover);
    wcHover.style = CS_DROPSHADOW;
    wcHover.lpfnWndProc = HoverCardWndProc;
    wcHover.hInstance = hInst;
    wcHover.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wcHover.lpszClassName = kHoverCardClass;
    RegisterClassExW(&wcHover);

    g_hoverHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kHoverCardClass,
        L"",
        WS_POPUP,
        0, 0, 10, 10,
        nullptr,
        nullptr,
        hInst,
        nullptr);

    g_initialized = true;
}

void Shutdown() {
    if (!g_initialized) return;
    HideAll();
    if (g_hoverHwnd && IsWindow(g_hoverHwnd)) {
        DestroyWindow(g_hoverHwnd);
    }
    g_hoverHwnd = nullptr;
    UnregisterClassW(kMainMenuClass, g_hInst);
    UnregisterClassW(kSubMenuClass, g_hInst);
    UnregisterClassW(kHoverCardClass, g_hInst);
    if (g_gdiplusToken != 0) {
        GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
    }
    g_initialized = false;
}

void HideHoverCard() {
    g_hoverPending = false;
    g_hoverVisible = false;
    if (g_hoverHwnd && IsWindow(g_hoverHwnd)) {
        KillTimer(g_hoverHwnd, TIMER_HOVER_SHOW);
        KillTimer(g_hoverHwnd, TIMER_HOVER_WATCH);
        KillTimer(g_hoverHwnd, TIMER_HOVER_REFRESH);
        ShowWindow(g_hoverHwnd, SW_HIDE);
    }
}

void HideAll() {
    HideHoverCard();
    CloseContextMenu();
}

bool IsContextMenuOpen() {
    return (g_mainMenuHwnd != nullptr && IsWindow(g_mainMenuHwnd));
}

void NotifyTrayHover(HWND ownerHwnd, UINT trayIconId, SnapshotProvider provider) {
    if (!g_initialized || !g_hoverHwnd || IsContextMenuOpen()) return;
    g_hoverOwnerHwnd = ownerHwnd;
    g_hoverTrayIconId = trayIconId;
    g_hoverProvider = std::move(provider);
    GetCursorPos(&g_hoverCursorPt);

    if (!g_hoverVisible && !g_hoverPending) {
        g_hoverPending = true;
        SetTimer(g_hoverHwnd, TIMER_HOVER_SHOW, 170, nullptr);
    }
}

void ShowContextMenu(HWND ownerHwnd, POINT anchorPt, SnapshotProvider provider, ActionCallback onAction) {
    if (!g_initialized) return;

    HideHoverCard();
    CloseContextMenu();

    g_ownerHwnd = ownerHwnd;
    g_menuProvider = std::move(provider);
    g_menuCallback = std::move(onAction);

    TraySnapshot snap = g_menuProvider ? g_menuProvider() : TraySnapshot{};
    g_mainItems = BuildMainMenuItems(snap);

    float s = GetScaleForPoint(anchorPt);
    int menuW = static_cast<int>(std::round(316.0f * s));
    SIZE sz = LayoutMenuItems(g_mainItems, menuW, s);

    HMONITOR hMon = MonitorFromPoint(anchorPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    int x = anchorPt.x;
    int y = anchorPt.y - sz.cy;

    // Smart clamping to monitor work area (taskbar bottom/top/left/right)
    if (x + sz.cx > mi.rcWork.right - 8) {
        x = anchorPt.x - sz.cx;
    }
    if (x + sz.cx > mi.rcWork.right - 8) x = mi.rcWork.right - sz.cx - 8;
    if (x < mi.rcWork.left + 8) x = mi.rcWork.left + 8;

    if (y < mi.rcWork.top + 8) {
        y = anchorPt.y;
    }
    if (y + sz.cy > mi.rcWork.bottom - 8) y = mi.rcWork.bottom - sz.cy - 8;
    if (y < mi.rcWork.top + 8) y = mi.rcWork.top + 8;

    g_mainMenuHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kMainMenuClass,
        L"",
        WS_POPUP,
        x, y, sz.cx, sz.cy,
        ownerHwnd,
        nullptr,
        g_hInst,
        nullptr);

    if (!g_mainMenuHwnd) return;

    ApplyWin11DarkRoundedFrame(g_mainMenuHwnd);
    if (ownerHwnd) {
        SetForegroundWindow(ownerHwnd);
    }
    ShowWindow(g_mainMenuHwnd, SW_SHOW);
    UpdateWindow(g_mainMenuHwnd);
    SetForegroundWindow(g_mainMenuHwnd);
    SetFocus(g_mainMenuHwnd);
    SetTimer(g_mainMenuHwnd, TIMER_MENU_REFRESH, 1000, nullptr);
    g_menuMouseHook = SetWindowsHookExW(WH_MOUSE_LL, MenuOutsideClickHook, g_hInst, 0);
}

} // namespace TrayMenu

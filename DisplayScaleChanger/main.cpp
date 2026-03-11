// DisplayScaleChanger - Per-monitor DPI scale changer
// Windows 10/11 x64

#define WINVER 0x0A00
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <shellscalingapi.h>
#include <shellapi.h>
#include <vector>
#include <string>
#include <algorithm>
#include <cstdio>

#include "resource.h"

#pragma comment(lib, "Shcore.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")

// ============================================================
// Undocumented DisplayConfig DPI Scale APIs
// Used by Windows Settings internally
// ============================================================

struct DISPLAYCONFIG_GET_DPI {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    int minRel;
    int curRel;
    int maxRel;
};

struct DISPLAYCONFIG_SET_DPI {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    int relativeVal;
};

// DPI percentage steps recognized by Windows
static const int DPI_STEPS[] = { 100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500 };
static const int NUM_DPI_STEPS = _countof(DPI_STEPS);

// Scales shown to user
static const int USER_SCALES[] = { 100, 125, 150, 200, 225, 250, 300 };
static const int NUM_USER_SCALES = _countof(USER_SCALES);

// ============================================================
// Monitor data
// ============================================================

struct Monitor {
    HMONITOR hMon;
    RECT     rect;
    WCHAR    deviceName[CCHDEVICENAME];
    LUID     adapterId;
    UINT32   sourceId;
    bool     pathFound;
    int      recIndex;    // index in DPI_STEPS for recommended (rel=0)
    int      curRel, minRel, maxRel;
    int      curPercent;
};

// ============================================================
// Globals
// ============================================================

static std::vector<Monitor> g_monitors;
static int    g_selectedMon = -1;
static HWND   g_hMainWnd    = nullptr;
static HFONT  g_hFont       = nullptr;
static HFONT  g_hFontBold   = nullptr;
static HFONT  g_hFontBig    = nullptr;
static HWND   g_monBtns[16] = {};
static HWND   g_scaleBtns[NUM_USER_SCALES] = {};
static HWND   g_identifyBtn = nullptr;
static HWND   g_identifyWnds[16] = {};
static int    g_numIdentify = 0;
static UINT_PTR g_identifyTimer = 0;

enum {
    ID_MON_FIRST   = 1000,
    ID_SCALE_FIRST = 2000,
    ID_IDENTIFY    = 3000,
    ID_TRAY_EXIT   = 4000,
    ID_TRAY_ABOUT  = 4001,
};

// Tray icon
#define WM_TRAYICON (WM_USER + 1)
static NOTIFYICONDATAW g_nid = {};
static HINSTANCE g_hInst = nullptr;

// Layout values (set at startup based on DPI)
static int BTN_W       = 52;
static int BTN_H       = 36;   // monitor button height (row 1)
static int SCALE_BTN_W = 60;
static int SCALE_BTN_H = 36;  // scale button height (row 2)
static int PAD         = 6;

// ============================================================
// DPI helper functions
// ============================================================

// Dampened DPI scaling (only 25% of DPI increase applied)
static int ScaleDpi(int base, int dpi) {
    int effective = 96 + (dpi - 96) / 4;
    return MulDiv(base, effective, 96);
}

// Font scaling uses stronger dampening (33%) so text stays legible
static int ScaleDpiFont(int base, int dpi) {
    int effective = 96 + (dpi - 96) / 3;
    return MulDiv(base, effective, 96);
}

static int FindDpiIndex(int percent) {
    for (int i = 0; i < NUM_DPI_STEPS; i++) {
        if (DPI_STEPS[i] == percent) return i;
    }
    return -1;
}

// Get DisplayConfig path info for a GDI device name (e.g. \\.\DISPLAY1)
static bool GetPathForDevice(const WCHAR* deviceName, LUID& adapterId, UINT32& sourceId) {
    UINT32 numPaths = 0, numModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS)
        return false;

    std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(),
                           &numModes, modes.data(), nullptr) != ERROR_SUCCESS)
        return false;

    for (UINT32 i = 0; i < numPaths; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName = {};
        srcName.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        srcName.header.size      = sizeof(srcName);
        srcName.header.adapterId = paths[i].sourceInfo.adapterId;
        srcName.header.id        = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&srcName.header) == ERROR_SUCCESS) {
            if (wcscmp(srcName.viewGdiDeviceName, deviceName) == 0) {
                adapterId = paths[i].sourceInfo.adapterId;
                sourceId  = paths[i].sourceInfo.id;
                return true;
            }
        }
    }
    return false;
}

// Get current DPI scale info via undocumented API
static bool GetDpiScaleInfo(const LUID& adapterId, UINT32 sourceId,
                            int& curRel, int& minRel, int& maxRel) {
    DISPLAYCONFIG_GET_DPI getDpi = {};
    getDpi.header.type      = (DISPLAYCONFIG_DEVICE_INFO_TYPE)(-3);
    getDpi.header.size      = sizeof(getDpi);
    getDpi.header.adapterId = adapterId;
    getDpi.header.id        = sourceId;

    if (DisplayConfigGetDeviceInfo(&getDpi.header) != ERROR_SUCCESS)
        return false;

    curRel = getDpi.curRel;
    minRel = getDpi.minRel;
    maxRel = getDpi.maxRel;
    return true;
}

// Set DPI scale via undocumented API
static bool SetDpiScale(const LUID& adapterId, UINT32 sourceId, int relVal) {
    DISPLAYCONFIG_SET_DPI setDpi = {};
    setDpi.header.type      = (DISPLAYCONFIG_DEVICE_INFO_TYPE)(-3);
    setDpi.header.size      = sizeof(setDpi);
    setDpi.header.adapterId = adapterId;
    setDpi.header.id        = sourceId;
    setDpi.relativeVal      = relVal;

    return DisplayConfigSetDeviceInfo(&setDpi.header) == ERROR_SUCCESS;
}

// ============================================================
// Monitor enumeration
// ============================================================

static BOOL CALLBACK MonitorEnumProc(HMONITOR hMon, HDC, LPRECT lpRect, LPARAM) {
    Monitor mon = {};
    mon.hMon = hMon;
    mon.rect = *lpRect;

    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hMon, &mi))
        wcscpy_s(mon.deviceName, mi.szDevice);

    mon.pathFound = GetPathForDevice(mon.deviceName, mon.adapterId, mon.sourceId);

    if (mon.pathFound) {
        if (GetDpiScaleInfo(mon.adapterId, mon.sourceId,
                            mon.curRel, mon.minRel, mon.maxRel)) {
            UINT dpiX = 96, dpiY = 96;
            GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
            int curPercent = (int)(dpiX * 100 / 96);

            // Find closest match in DPI_STEPS
            int curIdx = 0, bestDiff = 9999;
            for (int i = 0; i < NUM_DPI_STEPS; i++) {
                int diff = abs(DPI_STEPS[i] - curPercent);
                if (diff < bestDiff) { bestDiff = diff; curIdx = i; }
            }
            mon.recIndex  = curIdx - mon.curRel;
            mon.curPercent = DPI_STEPS[curIdx];
        }
    }

    g_monitors.push_back(mon);
    return TRUE;
}

static void RefreshMonitors() {
    g_monitors.clear();
    EnumDisplayMonitors(nullptr, nullptr, MonitorEnumProc, 0);

    // Sort left-to-right, then top-to-bottom
    std::sort(g_monitors.begin(), g_monitors.end(),
              [](const Monitor& a, const Monitor& b) {
                  if (a.rect.left != b.rect.left) return a.rect.left < b.rect.left;
                  return a.rect.top < b.rect.top;
              });
}

// ============================================================
// Identify overlay windows
// ============================================================

static LRESULT CALLBACK IdentifyWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);
        RECT rc;
        GetClientRect(hWnd, &rc);

        HBRUSH hBrush = CreateSolidBrush(RGB(30, 30, 30));
        FillRect(hdc, &rc, hBrush);
        DeleteObject(hBrush);

        int num = (int)GetWindowLongPtr(hWnd, GWLP_USERDATA);
        WCHAR text[4];
        wsprintfW(text, L"%d", num);

        SetTextColor(hdc, RGB(255, 255, 255));
        SetBkMode(hdc, TRANSPARENT);
        HFONT hOld = (HFONT)SelectObject(hdc, g_hFontBig);
        DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, hOld);

        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
        // Click to dismiss early
        SendMessage(g_hMainWnd, WM_TIMER, 9999, 0);
        return 0;
    }
    return DefWindowProc(hWnd, msg, wParam, lParam);
}

static void HideIdentify() {
    for (int i = 0; i < g_numIdentify; i++) {
        if (g_identifyWnds[i]) {
            DestroyWindow(g_identifyWnds[i]);
            g_identifyWnds[i] = nullptr;
        }
    }
    g_numIdentify = 0;
    if (g_identifyTimer) {
        KillTimer(g_hMainWnd, 9999);
        g_identifyTimer = 0;
    }
}

static void ShowIdentify() {
    HideIdentify();
    RefreshMonitors();

    for (int i = 0; i < (int)g_monitors.size() && i < 16; i++) {
        const Monitor& mon = g_monitors[i];
        int w = 300, h = 200;
        int x = mon.rect.left + (mon.rect.right  - mon.rect.left - w) / 2;
        int y = mon.rect.top  + (mon.rect.bottom - mon.rect.top  - h) / 2;

        HWND hWnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
            L"IdentifyWnd", nullptr,
            WS_POPUP | WS_VISIBLE,
            x, y, w, h,
            nullptr, nullptr, GetModuleHandle(nullptr), nullptr);

        SetLayeredWindowAttributes(hWnd, 0, 220, LWA_ALPHA);
        SetWindowLongPtr(hWnd, GWLP_USERDATA, i + 1);
        InvalidateRect(hWnd, nullptr, TRUE);

        g_identifyWnds[i] = hWnd;
        g_numIdentify++;
    }

    g_identifyTimer = SetTimer(g_hMainWnd, 9999, 1500, nullptr);
}

// ============================================================
// Rebuild layout after DPI change
// ============================================================

static void RebuildLayout(int newDpi = 0) {
    // Use provided DPI, or query from window's monitor
    int dpi = newDpi;
    if (dpi == 0) {
        dpi = 96;
        HMONITOR hMon = MonitorFromWindow(g_hMainWnd, MONITOR_DEFAULTTONEAREST);
        if (hMon) {
            UINT dx = 96, dy = 96;
            GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dx, &dy);
            dpi = (int)dx;
        }
    }

    // Recalculate layout constants
    BTN_W       = ScaleDpi(50, dpi);
    BTN_H       = ScaleDpi(26, dpi);
    SCALE_BTN_W = ScaleDpi(58, dpi);
    SCALE_BTN_H = ScaleDpi(36, dpi);
    PAD         = ScaleDpi(6, dpi);

    // Recreate fonts
    HFONT oldFont     = g_hFont;
    HFONT oldFontBold = g_hFontBold;
    HFONT oldFontBig  = g_hFontBig;

    int fontSize    = ScaleDpiFont(15, dpi);
    int fontSizeBig = ScaleDpiFont(120, dpi);
    g_hFont = CreateFontW(-fontSize, 0, 0, 0, FW_NORMAL, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_hFontBold = CreateFontW(-fontSize, 0, 0, 0, FW_BOLD, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_hFontBig = CreateFontW(-fontSizeBig, 0, 0, 0, FW_BOLD, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    int numMon = (int)g_monitors.size();
    if (numMon == 0) numMon = 1;

    // Reposition and resize monitor buttons
    for (int i = 0; i < numMon && i < 16; i++) {
        SetWindowPos(g_monBtns[i], nullptr,
            PAD + i * (BTN_W + PAD), PAD, BTN_W, BTN_H,
            SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessage(g_monBtns[i], WM_SETFONT,
            (WPARAM)(i == g_selectedMon ? g_hFontBold : g_hFont), TRUE);
    }

    // Reposition N button
    SetWindowPos(g_identifyBtn, nullptr,
        PAD + numMon * (BTN_W + PAD), PAD, BTN_W, BTN_H,
        SWP_NOZORDER | SWP_NOACTIVATE);
    SendMessage(g_identifyBtn, WM_SETFONT, (WPARAM)g_hFontBold, TRUE);

    // Reposition and resize scale buttons
    for (int i = 0; i < NUM_USER_SCALES; i++) {
        SetWindowPos(g_scaleBtns[i], nullptr,
            PAD + i * (SCALE_BTN_W + PAD), PAD + BTN_H + PAD,
            SCALE_BTN_W, SCALE_BTN_H,
            SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessage(g_scaleBtns[i], WM_SETFONT, (WPARAM)g_hFont, TRUE);
    }

    // Recalculate and resize window
    int row1Right = PAD + numMon * (BTN_W + PAD) + (BTN_W + PAD);
    int row2Right = PAD + NUM_USER_SCALES * (SCALE_BTN_W + PAD);
    int clientW = (row1Right > row2Right ? row1Right : row2Right) + PAD;
    int clientH = PAD + BTN_H + PAD + SCALE_BTN_H + PAD;

    RECT rcClient, rcWindow;
    GetClientRect(g_hMainWnd, &rcClient);
    GetWindowRect(g_hMainWnd, &rcWindow);
    int frameBorderW = (rcWindow.right - rcWindow.left) - (rcClient.right - rcClient.left);
    int frameBorderH = (rcWindow.bottom - rcWindow.top) - (rcClient.bottom - rcClient.top);
    int finalW = clientW + frameBorderW;
    int finalH = clientH + frameBorderH;

    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    SetWindowPos(g_hMainWnd, nullptr,
        (scrW - finalW) / 2, (scrH - finalH) / 2, finalW, finalH,
        SWP_NOZORDER);

    // Delete old fonts after all controls updated
    DeleteObject(oldFont);
    DeleteObject(oldFontBold);
    DeleteObject(oldFontBig);

    InvalidateRect(g_hMainWnd, nullptr, TRUE);
}

// ============================================================
// Scale button update
// ============================================================

static void UpdateScaleButtons() {
    if (g_selectedMon < 0 || g_selectedMon >= (int)g_monitors.size()) {
        for (int i = 0; i < NUM_USER_SCALES; i++)
            ShowWindow(g_scaleBtns[i], SW_HIDE);
        return;
    }

    const Monitor& mon = g_monitors[g_selectedMon];

    for (int i = 0; i < NUM_USER_SCALES; i++) {
        int scale     = USER_SCALES[i];
        int targetIdx = FindDpiIndex(scale);
        int relVal    = targetIdx - mon.recIndex;

        bool supported = mon.pathFound && (targetIdx >= 0) &&
                         (relVal >= mon.minRel) && (relVal <= mon.maxRel);

        WCHAR text[32];
        if (scale == mon.curPercent) {
            wsprintfW(text, L"*%d%%", scale);
        } else {
            wsprintfW(text, L"%d%%", scale);
        }

        SetWindowTextW(g_scaleBtns[i], text);
        EnableWindow(g_scaleBtns[i], supported && (scale != mon.curPercent));
        ShowWindow(g_scaleBtns[i], SW_SHOW);
    }
}

// ============================================================
// Tray icon
// ============================================================

static void AddTrayIcon() {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd   = g_hMainWnd;
    g_nid.uID    = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon  = LoadIcon(g_hInst, MAKEINTRESOURCE(IDI_APPICON));
    wcscpy_s(g_nid.szTip, L"Display Scale Changer");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

static void RemoveTrayIcon() {
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
}

static void ShowMainWindow() {
    // Refresh state when showing
    RefreshMonitors();

    int numMon = (int)g_monitors.size();
    if (numMon == 1) {
        g_selectedMon = 0;
    }

    RebuildLayout();
    UpdateScaleButtons();

    ShowWindow(g_hMainWnd, SW_SHOW);
    SetForegroundWindow(g_hMainWnd);
}

static void HideMainWindow() {
    ShowWindow(g_hMainWnd, SW_HIDE);
}

static void ShowTrayMenu() {
    HMENU hMenu = CreatePopupMenu();
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_ABOUT, L"About");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT, L"Exit");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hMainWnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hMainWnd, nullptr);
    DestroyMenu(hMenu);
}

// ============================================================
// Main window procedure
// ============================================================

static LRESULT CALLBACK MainWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {

    case WM_COMMAND: {
        int id = LOWORD(wParam);

        // Monitor button clicked
        if (id >= ID_MON_FIRST && id < ID_MON_FIRST + 16) {
            g_selectedMon = id - ID_MON_FIRST;
            // Bold the selected monitor button, normal for others
            for (int i = 0; i < (int)g_monitors.size(); i++) {
                SendMessage(g_monBtns[i], WM_SETFONT,
                    (WPARAM)(i == g_selectedMon ? g_hFontBold : g_hFont), TRUE);
            }
            UpdateScaleButtons();
            return 0;
        }

        // Scale button clicked
        if (id >= ID_SCALE_FIRST && id < ID_SCALE_FIRST + NUM_USER_SCALES) {
            int scaleIdx = id - ID_SCALE_FIRST;
            int targetPercent = USER_SCALES[scaleIdx];

            if (g_selectedMon >= 0 && g_selectedMon < (int)g_monitors.size()) {
                Monitor& mon = g_monitors[g_selectedMon];
                int targetIdx = FindDpiIndex(targetPercent);
                int relVal    = targetIdx - mon.recIndex;

                DISPLAYCONFIG_SET_DPI setDpi = {};
                setDpi.header.type      = (DISPLAYCONFIG_DEVICE_INFO_TYPE)(-4);
                setDpi.header.size      = sizeof(setDpi);
                setDpi.header.adapterId = mon.adapterId;
                setDpi.header.id        = mon.sourceId;
                setDpi.relativeVal      = relVal;
                LONG result = DisplayConfigSetDeviceInfo(&setDpi.header);

                if (result == ERROR_SUCCESS) {
                    SetTimer(hWnd, 8888, 500, nullptr);
                } else {
                    WCHAR dbg[512];
                    wsprintfW(dbg,
                        L"SetDisplayConfigDeviceInfo error=%ld\n\n"
                        L"target=%d%%  targetIdx=%d\n"
                        L"recIndex=%d  relVal=%d\n"
                        L"curPercent=%d  curRel=%d\n"
                        L"minRel=%d  maxRel=%d\n"
                        L"adapterId=%08lx:%08lx  sourceId=%u\n"
                        L"sizeof(SET_DPI)=%d",
                        result, targetPercent, targetIdx,
                        mon.recIndex, relVal,
                        mon.curPercent, mon.curRel,
                        mon.minRel, mon.maxRel,
                        mon.adapterId.HighPart, mon.adapterId.LowPart,
                        mon.sourceId,
                        (int)sizeof(DISPLAYCONFIG_SET_DPI));
                    MessageBoxW(hWnd, dbg, L"Debug Info", MB_OK | MB_ICONERROR);
                }
            }
            return 0;
        }

        // Identify button
        if (id == ID_IDENTIFY) {
            ShowIdentify();
            return 0;
        }

        // Tray menu: About
        if (id == ID_TRAY_ABOUT) {
            WCHAR aboutText[256];
            wsprintfW(aboutText, L"Display Scale Changer\nby Masafumi OE / Build: %S %S", __DATE__, __TIME__);
            MessageBoxW(hWnd, aboutText, L"About", MB_OK | MB_ICONINFORMATION);
            return 0;
        }

        // Tray menu: Exit
        if (id == ID_TRAY_EXIT) {
            DestroyWindow(hWnd);
            return 0;
        }
        break;
    }

    case WM_TRAYICON:
        if (lParam == WM_LBUTTONUP) {
            if (IsWindowVisible(hWnd))
                HideMainWindow();
            else
                ShowMainWindow();
        } else if (lParam == WM_RBUTTONUP) {
            ShowTrayMenu();
        }
        return 0;

    case WM_CLOSE:
        // Hide to tray instead of closing
        HideMainWindow();
        return 0;

    case WM_TIMER:
        if (wParam == 8888) {
            KillTimer(hWnd, 8888);
            RefreshMonitors();
            RebuildLayout();
            UpdateScaleButtons();
            return 0;
        }
        if (wParam == 9999) {
            HideIdentify();
            return 0;
        }
        break;

    case WM_DPICHANGED: {
        // New DPI delivered immediately by the system
        int newDpi = LOWORD(wParam);
        RefreshMonitors();
        RebuildLayout(newDpi);
        UpdateScaleButtons();
        return 0;
    }

    case WM_DISPLAYCHANGE:
        // Display config changed, refresh after a short delay (fallback)
        SetTimer(hWnd, 8888, 500, nullptr);
        return 0;

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            HideMainWindow();
            return 0;
        }
        break;

    case WM_DESTROY:
        HideIdentify();
        RemoveTrayIcon();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProc(hWnd, msg, wParam, lParam);
}

// ============================================================
// Entry point
// ============================================================

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    // Prevent multiple instances
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"DisplayScaleChanger_SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Bring existing instance to foreground
        HWND hExisting = FindWindowW(L"DisplayScaleChanger", nullptr);
        if (hExisting) {
            ShowWindow(hExisting, SW_SHOW);
            SetForegroundWindow(hExisting);
        }
        CloseHandle(hMutex);
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    g_hInst = hInst;

    // Get primary monitor DPI for layout scaling
    int dpi = 96;
    HMONITOR hPrimary = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    if (hPrimary) {
        UINT dx = 96, dy = 96;
        GetDpiForMonitor(hPrimary, MDT_EFFECTIVE_DPI, &dx, &dy);
        dpi = (int)dx;
    }

    // Scale layout constants by DPI (dampened)
    BTN_W       = ScaleDpi(50, dpi);
    BTN_H       = ScaleDpi(26, dpi);
    SCALE_BTN_W = ScaleDpi(58, dpi);
    SCALE_BTN_H = ScaleDpi(36, dpi);
    PAD         = ScaleDpi(6, dpi);

    // Create DPI-scaled fonts (slightly stronger scaling for readability)
    int fontSize     = ScaleDpiFont(15, dpi);
    int fontSizeBig  = ScaleDpiFont(120, dpi);
    g_hFont = CreateFontW(-fontSize, 0, 0, 0, FW_NORMAL, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_hFontBold = CreateFontW(-fontSize, 0, 0, 0, FW_BOLD, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_hFontBig = CreateFontW(-fontSizeBig, 0, 0, 0, FW_BOLD, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    // Register identify overlay window class
    WNDCLASSEXW wcIdent = { sizeof(wcIdent) };
    wcIdent.lpfnWndProc   = IdentifyWndProc;
    wcIdent.hInstance      = hInst;
    wcIdent.lpszClassName  = L"IdentifyWnd";
    wcIdent.hCursor        = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wcIdent);

    // Register main window class
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc   = MainWndProc;
    wc.hInstance      = hInst;
    wc.lpszClassName  = L"DisplayScaleChanger";
    wc.hCursor        = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground  = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon          = LoadIcon(hInst, MAKEINTRESOURCE(IDI_APPICON));
    RegisterClassExW(&wc);

    // Enumerate monitors
    RefreshMonitors();
    int numMon = (int)g_monitors.size();
    if (numMon == 0) numMon = 1;

    // Calculate client area from actual button layout
    // Row 1: [mon1][mon2]...[N]
    int row1Right = PAD + numMon * (BTN_W + PAD) + (BTN_W + PAD);
    // Row 2: [100%][125%][150%][200%]
    int row2Right = PAD + NUM_USER_SCALES * (SCALE_BTN_W + PAD);
    int clientW = (row1Right > row2Right ? row1Right : row2Right) + PAD;
    int clientH = PAD + BTN_H + PAD + SCALE_BTN_H + PAD;

    // Create window using WS_POPUP with caption to control size precisely
    // SetWindowPos after creation to set the client area exactly
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;

    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);

    // Create with temporary size, then resize to exact client area
    g_hMainWnd = CreateWindowExW(
        WS_EX_TOPMOST,
        L"DisplayScaleChanger", L"Display Scale",
        style,
        0, 0, clientW + 100, clientH + 100,
        nullptr, nullptr, hInst, nullptr);

    // Create monitor buttons: 1, 2, 3, ...
    for (int i = 0; i < numMon && i < 16; i++) {
        WCHAR text[8];
        wsprintfW(text, L"%d", i + 1);
        g_monBtns[i] = CreateWindowExW(0, L"BUTTON", text,
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            PAD + i * (BTN_W + PAD), PAD, BTN_W, BTN_H,
            g_hMainWnd, (HMENU)(INT_PTR)(ID_MON_FIRST + i), hInst, nullptr);
        SendMessage(g_monBtns[i], WM_SETFONT, (WPARAM)g_hFont, TRUE);
    }

    // Create N (identify) button at the right end of monitor row
    g_identifyBtn = CreateWindowExW(0, L"BUTTON", L"N",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        PAD + numMon * (BTN_W + PAD), PAD, BTN_W, BTN_H,
        g_hMainWnd, (HMENU)(INT_PTR)ID_IDENTIFY, hInst, nullptr);
    SendMessage(g_identifyBtn, WM_SETFONT, (WPARAM)g_hFontBold, TRUE);

    // Create scale buttons (initially hidden)
    for (int i = 0; i < NUM_USER_SCALES; i++) {
        WCHAR text[16];
        wsprintfW(text, L"%d%%", USER_SCALES[i]);
        g_scaleBtns[i] = CreateWindowExW(0, L"BUTTON", text,
            WS_CHILD | BS_PUSHBUTTON,
            PAD + i * (SCALE_BTN_W + PAD), PAD + BTN_H + PAD,
            SCALE_BTN_W, SCALE_BTN_H,
            g_hMainWnd, (HMENU)(INT_PTR)(ID_SCALE_FIRST + i), hInst, nullptr);
        SendMessage(g_scaleBtns[i], WM_SETFONT, (WPARAM)g_hFont, TRUE);
    }

    // Resize window to fit client area exactly, then center on screen
    {
        RECT rcClient, rcWindow;
        GetClientRect(g_hMainWnd, &rcClient);
        GetWindowRect(g_hMainWnd, &rcWindow);
        int frameBorderW = (rcWindow.right - rcWindow.left) - (rcClient.right - rcClient.left);
        int frameBorderH = (rcWindow.bottom - rcWindow.top) - (rcClient.bottom - rcClient.top);
        int finalW = clientW + frameBorderW;
        int finalH = clientH + frameBorderH;
        SetWindowPos(g_hMainWnd, nullptr,
            (scrW - finalW) / 2, (scrH - finalH) / 2, finalW, finalH,
            SWP_NOZORDER);
    }

    // Start hidden in tray
    ShowWindow(g_hMainWnd, SW_HIDE);
    UpdateWindow(g_hMainWnd);
    AddTrayIcon();

    // Auto-select if only one monitor
    if (g_monitors.size() == 1) {
        g_selectedMon = 0;
        SendMessage(g_monBtns[0], WM_SETFONT, (WPARAM)g_hFontBold, TRUE);
        UpdateScaleButtons();
    }

    // Message loop
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    DeleteObject(g_hFont);
    DeleteObject(g_hFontBold);
    DeleteObject(g_hFontBig);

    ReleaseMutex(hMutex);
    CloseHandle(hMutex);

    return (int)msg.wParam;
}

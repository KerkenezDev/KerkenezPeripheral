#include "peripheral_core.h"
#include "peripheral_ipc.h"

#include <shellapi.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "psapi.lib")

#define WM_TRAYICON            (WM_USER + 1)
#define WM_APP_REFRESH_DONE    (WM_USER + 2)
#define WM_APP_CONFIG_RELOADED (WM_USER + 3)
#define TIMER_ID_REFRESH       1

#define IDM_REFRESH            2003
#define IDM_AUTOSTART          2004
#define IDM_EXIT               2005
#define IDM_OPEN_CONFIG_FOLDER 2020
#define IDM_INTERVAL_1M        2011
#define IDM_INTERVAL_2M        2012
#define IDM_INTERVAL_5M        2013
#define IDM_INTERVAL_10M       2014

#define IDM_DEVICE_BASE        3000
#define IDM_RENAME_BASE        3100
#define IDM_IGNORE_BASE        3200

#define WPD_BATTERY_0_25       710
#define WPD_BATTERY_25_50      711
#define WPD_BATTERY_50_75      712
#define WPD_BATTERY_75_100     713

static HWND g_hWnd = NULL;
static NOTIFYICONDATAW g_nid = {0};
static HICON g_hIcons[4] = { NULL, NULL, NULL, NULL };
static int g_currentIconIdx = -1;
static volatile LONG g_isRefreshing = 0;
static HANDLE g_refreshDoneEvent = NULL;
static UINT g_wmTaskbarCreated = 0;
static HMODULE g_hWpdMod = NULL;

static CRITICAL_SECTION g_deviceLock;
static AppConfig g_config = { DEFAULT_REFRESH_INTERVAL_MS, DEFAULT_LOW_ALERT_PCT };
static PeripheralDevice g_devices[MAX_TRACKED_DEVICES];
static int g_deviceCount = 0;
static char g_lastUpdatedUtc[40] = {0};

static void TrimWorkingSetMemory() {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    EmptyWorkingSet(GetCurrentProcess());
}

static void PersistAllStateLocked() {
    FormatUtcIso8601Now(g_lastUpdatedUtc, sizeof(g_lastUpdatedUtc));
    SaveConfigAndDevices(&g_config, g_devices, g_deviceCount);
    SaveStateSnapshot(&g_config, g_devices, g_deviceCount, GetCurrentProcessId(), g_lastUpdatedUtc);
}

static void PersistAllState() {
    EnterCriticalSection(&g_deviceLock);
    PersistAllStateLocked();
    LeaveCriticalSection(&g_deviceLock);
}

static void SaveRefreshInterval(DWORD intervalMs) {
    if (!IsValidRefreshIntervalMs(intervalMs)) return;
    EnterCriticalSection(&g_deviceLock);
    g_config.refreshIntervalMs = intervalMs;
    PersistAllStateLocked();
    LeaveCriticalSection(&g_deviceLock);
    if (g_hWnd) {
        SetTimer(g_hWnd, TIMER_ID_REFRESH, intervalMs, NULL);
    }
}

static void ToggleAutoStart() {
    WCHAR exePath[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    SetAutoStartEnabled(!IsAutoStartEnabled(), exePath);
    PersistAllState();
}

static void PreloadWpdIcons(HINSTANCE hInstance) {
    HICON hApp = (HICON)LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    if (!hApp) hApp = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    if (!hApp) hApp = LoadIconW(NULL, IDI_APPLICATION);
    for (int i = 0; i < 4; i++) {
        g_hIcons[i] = hApp;
    }

    g_hWpdMod = LoadLibraryW(L"wpdshext.dll");
    int cx = GetSystemMetrics(SM_CXSMICON);
    int cy = GetSystemMetrics(SM_CYSMICON);
    if (cx <= 0) cx = 16;
    if (cy <= 0) cy = 16;

    if (g_hWpdMod) {
        HICON h0 = (HICON)LoadImageW(g_hWpdMod, MAKEINTRESOURCEW(WPD_BATTERY_0_25), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        HICON h1 = (HICON)LoadImageW(g_hWpdMod, MAKEINTRESOURCEW(WPD_BATTERY_25_50), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        HICON h2 = (HICON)LoadImageW(g_hWpdMod, MAKEINTRESOURCEW(WPD_BATTERY_50_75), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        HICON h3 = (HICON)LoadImageW(g_hWpdMod, MAKEINTRESOURCEW(WPD_BATTERY_75_100), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        if (h0) g_hIcons[0] = h0;
        if (h1) g_hIcons[1] = h1;
        if (h2) g_hIcons[2] = h2;
        if (h3) g_hIcons[3] = h3;
    }
}

static unsigned __stdcall RefreshThreadProc(void* lpParam) {
    (void)lpParam;

    PeripheralDevice snapshot[MAX_TRACKED_DEVICES];
    int snapshotCount = 0;

    EnterCriticalSection(&g_deviceLock);
    snapshotCount = g_deviceCount;
    if (snapshotCount > 0) {
        memcpy(snapshot, g_devices, sizeof(PeripheralDevice) * snapshotCount);
    }
    LeaveCriticalSection(&g_deviceLock);

    // Poll hardware outside the lock so IPC STATUS & UI stay responsive
    PollAllPeripherals(snapshot, &snapshotCount, MAX_TRACKED_DEVICES);

    EnterCriticalSection(&g_deviceLock);
    // Preserve any concurrent rename/ignore edits made during the HID poll
    for (int i = 0; i < snapshotCount; i++) {
        for (int g = 0; g < g_deviceCount; g++) {
            if (wcscmp(snapshot[i].persistentId, g_devices[g].persistentId) == 0) {
                wcsncpy_s(snapshot[i].customName, 128, g_devices[g].customName, _TRUNCATE);
                snapshot[i].isIgnored = g_devices[g].isIgnored;
                snapshot[i].lowAlertFired = g_devices[g].lowAlertFired;
                break;
            }
        }
    }
    g_deviceCount = snapshotCount;
    if (snapshotCount > 0) {
        memcpy(g_devices, snapshot, sizeof(PeripheralDevice) * snapshotCount);
    }
    PersistAllStateLocked();
    LeaveCriticalSection(&g_deviceLock);

    InterlockedExchange(&g_isRefreshing, 0);
    if (g_refreshDoneEvent) SetEvent(g_refreshDoneEvent);

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_REFRESH_DONE, 0, 0);
    }
    return 0;
}

static void TriggerRefresh() {
    if (InterlockedCompareExchange(&g_isRefreshing, 1, 0) == 0) {
        if (g_refreshDoneEvent) ResetEvent(g_refreshDoneEvent);
        uintptr_t hThread = _beginthreadex(NULL, 0, RefreshThreadProc, NULL, 0, NULL);
        if (hThread) {
            CloseHandle((HANDLE)hThread);
        } else {
            InterlockedExchange(&g_isRefreshing, 0);
            if (g_refreshDoneEvent) SetEvent(g_refreshDoneEvent);
        }
    }
}

static std::string OnIpcStatus(void* ctx) {
    (void)ctx;
    EnterCriticalSection(&g_deviceLock);
    std::string json = BuildStateJson(
        &g_config, g_devices, g_deviceCount,
        GetCurrentProcessId(), g_lastUpdatedUtc,
        true, "status", "ipc", true
    );
    LeaveCriticalSection(&g_deviceLock);
    return json;
}

static std::string OnIpcRefresh(void* ctx) {
    (void)ctx;
    TriggerRefresh();
    if (g_refreshDoneEvent) {
        DWORD w = WaitForSingleObject(g_refreshDoneEvent, 10000);
        if (w != WAIT_OBJECT_0) {
            return "{\"ok\":false,\"code\":\"TIMEOUT\",\"error\":\"Peripheral refresh timed out.\"}";
        }
    }
    EnterCriticalSection(&g_deviceLock);
    std::string json = BuildStateJson(
        &g_config, g_devices, g_deviceCount,
        GetCurrentProcessId(), g_lastUpdatedUtc,
        true, "refresh", "ipc", true
    );
    LeaveCriticalSection(&g_deviceLock);
    return json;
}

static std::string OnIpcConfigReload(void* ctx) {
    (void)ctx;
    AppConfig loadedCfg = { DEFAULT_REFRESH_INTERVAL_MS, DEFAULT_LOW_ALERT_PCT };
    PeripheralDevice dummyDevs[MAX_TRACKED_DEVICES];
    int dummyCount = 0;
    LoadConfigAndDevices(&loadedCfg, dummyDevs, &dummyCount, MAX_TRACKED_DEVICES);

    EnterCriticalSection(&g_deviceLock);
    g_config.refreshIntervalMs = loadedCfg.refreshIntervalMs;
    g_config.lowAlertPct = loadedCfg.lowAlertPct;
    SaveStateSnapshot(&g_config, g_devices, g_deviceCount, GetCurrentProcessId(), g_lastUpdatedUtc);
    LeaveCriticalSection(&g_deviceLock);

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_CONFIG_RELOADED, 0, 0);
    }
    return "{\"ok\":true}";
}

static void OnIpcStop(void* ctx) {
    (void)ctx;
    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_CLOSE, 0, 0);
    }
}

static void ShowDesktopNotification(const WCHAR* title, const WCHAR* message) {
    g_nid.uFlags = NIF_INFO;
    wcsncpy_s(g_nid.szInfoTitle, 64, title, _TRUNCATE);
    wcsncpy_s(g_nid.szInfo, 256, message, _TRUNCATE);
    g_nid.dwInfoFlags = NIIF_WARNING | NIIF_LARGE_ICON;
    g_nid.uTimeout = 8000;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

static void UpdateTrayDisplay() {
    EnterCriticalSection(&g_deviceLock);

    WCHAR tip[128] = {0};
    wcscpy_s(tip, 128, APP_TITLE);

    int activeCount = 0;
    int representativeLevel = -1;

    for (int i = 0; i < g_deviceCount; i++) {
        if (!g_devices[i].isConnected) continue;
        activeCount++;

        const WCHAR* displayName = GetDeviceDisplayName(&g_devices[i]);
        WCHAR shortName[24];
        wcsncpy_s(shortName, 24, displayName, _TRUNCATE);

        WCHAR line[64];
        if (g_devices[i].currentBattery >= 0) {
            const WCHAR* statusSuffix = L"";
            if (g_devices[i].isIgnored) {
                if (g_devices[i].isCached) statusSuffix = L" (Sleep, Ignored)";
                else if (g_devices[i].chargingState == CHARGING_CHARGING) statusSuffix = L" (Charging, Ignored)";
                else statusSuffix = L" (Ignored)";
            } else if (g_devices[i].isCached) {
                statusSuffix = L" (Sleep)";
            } else if (g_devices[i].chargingState == CHARGING_CHARGING) {
                statusSuffix = L" (Charging)";
            }
            swprintf_s(line, 64, L"\n%s: %d%%%s", shortName, g_devices[i].currentBattery, statusSuffix);

            if (!g_devices[i].isIgnored) {
                if (representativeLevel < 0 || g_devices[i].currentBattery < representativeLevel) {
                    representativeLevel = g_devices[i].currentBattery;
                }
            }
        } else {
            swprintf_s(line, 64, L"\n%s: --%%%s", shortName, g_devices[i].isIgnored ? L" (Ignored)" : L"");
        }

        if (wcslen(tip) + wcslen(line) < 126) {
            wcscat_s(tip, 128, line);
        }
    }

    if (activeCount == 0) {
        wcscat_s(tip, 128, L"\nNo devices detected");
    }

    int iconIdx = 3;
    if (representativeLevel >= 0) {
        if (representativeLevel < 25) iconIdx = 0;
        else if (representativeLevel < 50) iconIdx = 1;
        else if (representativeLevel < 75) iconIdx = 2;
        else iconIdx = 3;
    }

    g_nid.uFlags = NIF_MESSAGE | NIF_TIP | NIF_ICON;
    g_nid.uCallbackMessage = WM_TRAYICON;
    wcsncpy_s(g_nid.szTip, 128, tip, _TRUNCATE);
    g_nid.hIcon = g_hIcons[iconIdx];
    g_currentIconIdx = iconIdx;

    LeaveCriticalSection(&g_deviceLock);

    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

static void CheckLowBatteryAlerts() {
    EnterCriticalSection(&g_deviceLock);

    int threshold = g_config.lowAlertPct;
    int resetAt = threshold + 5;

    for (int i = 0; i < g_deviceCount; i++) {
        if (g_devices[i].isConnected && !g_devices[i].isIgnored && g_devices[i].currentBattery >= 0) {
            if (g_devices[i].chargingState == CHARGING_CHARGING) {
                if (g_devices[i].currentBattery > resetAt) {
                    g_devices[i].lowAlertFired = false;
                }
                continue;
            }
            if (g_devices[i].currentBattery <= threshold) {
                if (!g_devices[i].lowAlertFired) {
                    const WCHAR* name = GetDeviceDisplayName(&g_devices[i]);
                    WCHAR title[64];
                    swprintf_s(title, 64, L"⚠️ KerkenezPeripheral: Low Battery");
                    WCHAR msg[128];
                    swprintf_s(msg, 128, L"%s battery is at %d%%! Please connect the charger.", name, g_devices[i].currentBattery);
                    ShowDesktopNotification(title, msg);
                    g_devices[i].lowAlertFired = true;
                }
            } else if (g_devices[i].currentBattery > resetAt) {
                g_devices[i].lowAlertFired = false;
            }
        }
    }

    LeaveCriticalSection(&g_deviceLock);
}

// Rename Dialog Support
#define IDC_RENAME_EDIT   101
#define IDC_RENAME_SAVE   102
#define IDC_RENAME_RESET  103
#define IDC_RENAME_CANCEL 104

struct RenameDialogData {
    int deviceIndex;
    HWND hEdit;
    HWND hSaveBtn;
    HWND hResetBtn;
    HWND hCancelBtn;
    HFONT hFont;
    HFONT hBoldFont;
    WNDPROC oldEditProc;
};

static LRESULT CALLBACK RenameEditSubclassProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_RETURN) {
            SendMessageW(GetParent(hWnd), WM_COMMAND, MAKEWPARAM(IDC_RENAME_SAVE, BN_CLICKED), (LPARAM)hWnd);
            return 0;
        } else if (wParam == VK_ESCAPE) {
            SendMessageW(GetParent(hWnd), WM_COMMAND, MAKEWPARAM(IDC_RENAME_CANCEL, BN_CLICKED), (LPARAM)hWnd);
            return 0;
        }
    }
    RenameDialogData* pData = (RenameDialogData*)GetWindowLongPtrW(hWnd, GWLP_USERDATA);
    if (pData && pData->oldEditProc) {
        return CallWindowProcW(pData->oldEditProc, hWnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

static LRESULT CALLBACK RenameDlgWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    RenameDialogData* pData = (RenameDialogData*)GetWindowLongPtrW(hWnd, GWLP_USERDATA);

    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW* cs = (CREATESTRUCTW*)lParam;
            pData = (RenameDialogData*)cs->lpCreateParams;
            SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)pData);

            NONCLIENTMETRICSW ncm = { sizeof(NONCLIENTMETRICSW) };
            SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
            pData->hFont = CreateFontIndirectW(&ncm.lfMessageFont);
            ncm.lfMessageFont.lfWeight = FW_BOLD;
            pData->hBoldFont = CreateFontIndirectW(&ncm.lfMessageFont);

            HWND hLblDesc = CreateWindowExW(0, L"STATIC", L"Original Device Model:",
                WS_CHILD | WS_VISIBLE, 20, 15, 360, 18, hWnd, NULL, cs->hInstance, NULL);
            SendMessageW(hLblDesc, WM_SETFONT, (WPARAM)pData->hFont, TRUE);

            EnterCriticalSection(&g_deviceLock);
            WCHAR modelText[256];
            swprintf_s(modelText, 256, L"%s", g_devices[pData->deviceIndex].defaultName);
            const WCHAR* curName = GetDeviceDisplayName(&g_devices[pData->deviceIndex]);

            HWND hLblModel = CreateWindowExW(0, L"STATIC", modelText,
                WS_CHILD | WS_VISIBLE, 20, 35, 360, 20, hWnd, NULL, cs->hInstance, NULL);
            SendMessageW(hLblModel, WM_SETFONT, (WPARAM)pData->hBoldFont, TRUE);

            HWND hLblPrompt = CreateWindowExW(0, L"STATIC", L"Custom Device Name (leave empty to reset):",
                WS_CHILD | WS_VISIBLE, 20, 65, 360, 18, hWnd, NULL, cs->hInstance, NULL);
            SendMessageW(hLblPrompt, WM_SETFONT, (WPARAM)pData->hFont, TRUE);

            pData->hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", curName,
                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 20, 88, 360, 26, hWnd, (HMENU)IDC_RENAME_EDIT, cs->hInstance, NULL);
            SendMessageW(pData->hEdit, WM_SETFONT, (WPARAM)pData->hFont, TRUE);
            LeaveCriticalSection(&g_deviceLock);

            SetWindowLongPtrW(pData->hEdit, GWLP_USERDATA, (LONG_PTR)pData);
            pData->oldEditProc = (WNDPROC)SetWindowLongPtrW(pData->hEdit, GWLP_WNDPROC, (LONG_PTR)RenameEditSubclassProc);

            pData->hSaveBtn = CreateWindowExW(0, L"BUTTON", L"Save",
                WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 20, 130, 95, 28, hWnd, (HMENU)IDC_RENAME_SAVE, cs->hInstance, NULL);
            SendMessageW(pData->hSaveBtn, WM_SETFONT, (WPARAM)pData->hFont, TRUE);

            pData->hResetBtn = CreateWindowExW(0, L"BUTTON", L"Reset to Default",
                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 125, 130, 135, 28, hWnd, (HMENU)IDC_RENAME_RESET, cs->hInstance, NULL);
            SendMessageW(pData->hResetBtn, WM_SETFONT, (WPARAM)pData->hFont, TRUE);

            pData->hCancelBtn = CreateWindowExW(0, L"BUTTON", L"Cancel",
                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 270, 130, 110, 28, hWnd, (HMENU)IDC_RENAME_CANCEL, cs->hInstance, NULL);
            SendMessageW(pData->hCancelBtn, WM_SETFONT, (WPARAM)pData->hFont, TRUE);

            SetFocus(pData->hEdit);
            SendMessageW(pData->hEdit, EM_SETSEL, 0, -1);
            return 0;
        }
        case WM_COMMAND: {
            WORD id = LOWORD(wParam);
            if (id == IDC_RENAME_SAVE) {
                WCHAR newName[128] = {0};
                GetWindowTextW(pData->hEdit, newName, 128);

                WCHAR* start = newName;
                while (*start == L' ' || *start == L'\t') start++;
                WCHAR* end = start + wcslen(start);
                while (end > start && (*(end - 1) == L' ' || *(end - 1) == L'\t')) end--;
                *end = L'\0';

                EnterCriticalSection(&g_deviceLock);
                if (wcscmp(start, g_devices[pData->deviceIndex].defaultName) == 0 || wcslen(start) == 0) {
                    g_devices[pData->deviceIndex].customName[0] = L'\0';
                } else {
                    wcsncpy_s(g_devices[pData->deviceIndex].customName, 128, start, _TRUNCATE);
                }
                PersistAllStateLocked();
                LeaveCriticalSection(&g_deviceLock);

                UpdateTrayDisplay();
                DestroyWindow(hWnd);
            } else if (id == IDC_RENAME_RESET) {
                EnterCriticalSection(&g_deviceLock);
                g_devices[pData->deviceIndex].customName[0] = L'\0';
                PersistAllStateLocked();
                LeaveCriticalSection(&g_deviceLock);

                UpdateTrayDisplay();
                DestroyWindow(hWnd);
            } else if (id == IDC_RENAME_CANCEL) {
                DestroyWindow(hWnd);
            }
            break;
        }
        case WM_DESTROY: {
            if (pData) {
                if (pData->hFont) DeleteObject(pData->hFont);
                if (pData->hBoldFont) DeleteObject(pData->hBoldFont);
            }
            if (g_hWnd) {
                EnableWindow(g_hWnd, TRUE);
                SetForegroundWindow(g_hWnd);
            }
            break;
        }
        default:
            return DefWindowProcW(hWnd, msg, wParam, lParam);
    }
    return 0;
}

static void OpenRenameDialog(HWND hParent, int deviceIndex) {
    if (deviceIndex < 0 || deviceIndex >= g_deviceCount) return;

    static bool s_classRegistered = false;
    HINSTANCE hInst = GetModuleHandleW(NULL);
    if (!s_classRegistered) {
        WNDCLASSEXW rc = {0};
        rc.cbSize = sizeof(WNDCLASSEXW);
        rc.lpfnWndProc = RenameDlgWndProc;
        rc.hInstance = hInst;
        rc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        rc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        rc.lpszClassName = RENAME_WINDOW_CLASS;
        RegisterClassExW(&rc);
        s_classRegistered = true;
    }

    RenameDialogData data = {0};
    data.deviceIndex = deviceIndex;

    int width = 415;
    int height = 215;

    RECT rcWork;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0);
    int x = rcWork.left + ((rcWork.right - rcWork.left) - width) / 2;
    int y = rcWork.top + ((rcWork.bottom - rcWork.top) - height) / 2;

    HWND hDlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME | WS_EX_TOPMOST,
        RENAME_WINDOW_CLASS,
        L"Rename Device - KerkenezPeripheral",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, width, height,
        hParent, NULL, hInst, &data
    );

    if (!hDlg) return;

    EnableWindow(hParent, FALSE);
    SetForegroundWindow(hDlg);

    MSG msg;
    while (IsWindow(hDlg) && GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(hDlg, WM_COMMAND, MAKEWPARAM(IDC_RENAME_CANCEL, BN_CLICKED), 0);
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static void ShowContextMenu(HWND hWnd) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    EnterCriticalSection(&g_deviceLock);

    int activeDevices = 0;
    for (int i = 0; i < g_deviceCount; i++) {
        const WCHAR* iconPrefix = GetDeviceIconPrefix(g_devices[i].type);
        const WCHAR* displayName = GetDeviceDisplayName(&g_devices[i]);

        WCHAR itemText[160];
        if (!g_devices[i].isConnected) {
            if (g_devices[i].lastBattery > 0) {
                swprintf_s(itemText, 160, L"%s%s:  Disconnected (%d%%%s)",
                    iconPrefix, displayName, g_devices[i].lastBattery,
                    g_devices[i].isIgnored ? L", Ignored" : L"");
            } else {
                swprintf_s(itemText, 160, L"%s%s:  Disconnected%s",
                    iconPrefix, displayName,
                    g_devices[i].isIgnored ? L" (Ignored)" : L"");
            }
        } else if (g_devices[i].currentBattery >= 0) {
            const WCHAR* suffix = L"";
            if (g_devices[i].isIgnored) {
                if (g_devices[i].isCached) suffix = L" (Sleep, Ignored)";
                else if (g_devices[i].chargingState == CHARGING_CHARGING) suffix = L" (Charging, Ignored)";
                else suffix = L" (Ignored)";
            } else if (g_devices[i].isCached) {
                suffix = L" (Sleep)";
            } else if (g_devices[i].chargingState == CHARGING_CHARGING) {
                suffix = L" (Charging)";
            }
            swprintf_s(itemText, 160, L"%s%s:  %d%%%s",
                iconPrefix, displayName, g_devices[i].currentBattery, suffix);
        } else {
            swprintf_s(itemText, 160, L"%s%s:  --%%%s",
                iconPrefix, displayName,
                g_devices[i].isIgnored ? L" (Ignored)" : L"");
        }

        AppendMenuW(hMenu, MF_STRING, IDM_DEVICE_BASE + i, itemText);
        activeDevices++;
    }

    if (activeDevices == 0) {
        AppendMenuW(hMenu, MF_GRAYED | MF_DISABLED, 0, L"⚠️  No devices detected");
    }

    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

    HMENU hToolsMenu = CreatePopupMenu();
    HMENU hIntervalMenu = CreatePopupMenu();
    if (hIntervalMenu) {
        AppendMenuW(hIntervalMenu, (g_config.refreshIntervalMs == 60000 ? MF_CHECKED : MF_STRING), IDM_INTERVAL_1M, L"1 Minute (Default)");
        AppendMenuW(hIntervalMenu, (g_config.refreshIntervalMs == 120000 ? MF_CHECKED : MF_STRING), IDM_INTERVAL_2M, L"2 Minutes");
        AppendMenuW(hIntervalMenu, (g_config.refreshIntervalMs == 300000 ? MF_CHECKED : MF_STRING), IDM_INTERVAL_5M, L"5 Minutes");
        AppendMenuW(hIntervalMenu, (g_config.refreshIntervalMs == 600000 ? MF_CHECKED : MF_STRING), IDM_INTERVAL_10M, L"10 Minutes");
    }

    if (hToolsMenu) {
        AppendMenuW(hToolsMenu, MF_STRING, IDM_REFRESH, L"🔄  Refresh Now");
        if (hIntervalMenu) {
            AppendMenuW(hToolsMenu, MF_POPUP, (UINT_PTR)hIntervalMenu, L"⏱️  Refresh Interval");
        }

        if (g_deviceCount > 0) {
            HMENU hRenameSubMenu = CreatePopupMenu();
            if (hRenameSubMenu) {
                for (int i = 0; i < g_deviceCount; i++) {
                    WCHAR renameText[160];
                    swprintf_s(renameText, 160, L"%s%s...",
                        GetDeviceIconPrefix(g_devices[i].type),
                        GetDeviceDisplayName(&g_devices[i]));
                    AppendMenuW(hRenameSubMenu, MF_STRING, IDM_RENAME_BASE + i, renameText);
                }
                AppendMenuW(hToolsMenu, MF_POPUP, (UINT_PTR)hRenameSubMenu, L"✏️  Rename Devices");
            }

            HMENU hIgnoreSubMenu = CreatePopupMenu();
            if (hIgnoreSubMenu) {
                for (int i = 0; i < g_deviceCount; i++) {
                    WCHAR ignoreText[160];
                    swprintf_s(ignoreText, 160, L"%s%s",
                        GetDeviceIconPrefix(g_devices[i].type),
                        GetDeviceDisplayName(&g_devices[i]));
                    UINT flags = MF_STRING | (g_devices[i].isIgnored ? MF_CHECKED : 0);
                    AppendMenuW(hIgnoreSubMenu, flags, IDM_IGNORE_BASE + i, ignoreText);
                }
                AppendMenuW(hToolsMenu, MF_POPUP, (UINT_PTR)hIgnoreSubMenu, L"🚫  Ignore Devices");
            }
        }

        AppendMenuW(hToolsMenu, MF_SEPARATOR, 0, NULL);
        UINT autoStartFlags = MF_STRING | (IsAutoStartEnabled() ? MF_CHECKED : 0);
        AppendMenuW(hToolsMenu, autoStartFlags, IDM_AUTOSTART, L"🚀  Start with Windows");
        AppendMenuW(hToolsMenu, MF_STRING, IDM_OPEN_CONFIG_FOLDER, L"📂  Open Config Folder");
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hToolsMenu, L"🛠️  Tools");
    }

    LeaveCriticalSection(&g_deviceLock);

    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenu, MF_STRING, IDM_EXIT, L"❌  Exit");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hWnd);
    TrackPopupMenuEx(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, hWnd, NULL);
    PostMessageW(hWnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
    TrimWorkingSetMemory();
}

static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == g_wmTaskbarCreated && g_wmTaskbarCreated != 0) {
        Shell_NotifyIconW(NIM_ADD, &g_nid);
        g_nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
        UpdateTrayDisplay();
        return 0;
    }

    switch (msg) {
        case WM_APP_REFRESH_DONE: {
            UpdateTrayDisplay();
            CheckLowBatteryAlerts();
            TrimWorkingSetMemory();
            break;
        }
        case WM_APP_CONFIG_RELOADED: {
            EnterCriticalSection(&g_deviceLock);
            DWORD interval = g_config.refreshIntervalMs;
            LeaveCriticalSection(&g_deviceLock);
            SetTimer(hWnd, TIMER_ID_REFRESH, interval, NULL);
            break;
        }
        case WM_TRAYICON: {
            UINT eventCode = (UINT)(LOWORD(lParam));
            if (eventCode == WM_LBUTTONUP || eventCode == WM_RBUTTONUP ||
                eventCode == WM_CONTEXTMENU || eventCode == NIN_SELECT || eventCode == NIN_KEYSELECT) {
                ShowContextMenu(hWnd);
            }
            break;
        }
        case WM_COMMAND: {
            UINT cmd = LOWORD(wParam);
            if (cmd == IDM_REFRESH) {
                TriggerRefresh();
            } else if (cmd == IDM_INTERVAL_1M) {
                SaveRefreshInterval(60000);
            } else if (cmd == IDM_INTERVAL_2M) {
                SaveRefreshInterval(120000);
            } else if (cmd == IDM_INTERVAL_5M) {
                SaveRefreshInterval(300000);
            } else if (cmd == IDM_INTERVAL_10M) {
                SaveRefreshInterval(600000);
            } else if (cmd == IDM_AUTOSTART) {
                ToggleAutoStart();
            } else if (cmd == IDM_OPEN_CONFIG_FOLDER) {
                WCHAR dirPath[MAX_PATH];
                if (GetConfigDirectory(dirPath, MAX_PATH, true)) {
                    ShellExecuteW(NULL, L"open", dirPath, NULL, NULL, SW_SHOWNORMAL);
                }
            } else if (cmd >= IDM_DEVICE_BASE && cmd < IDM_DEVICE_BASE + MAX_TRACKED_DEVICES) {
                OpenRenameDialog(hWnd, (int)(cmd - IDM_DEVICE_BASE));
            } else if (cmd >= IDM_RENAME_BASE && cmd < IDM_RENAME_BASE + MAX_TRACKED_DEVICES) {
                OpenRenameDialog(hWnd, (int)(cmd - IDM_RENAME_BASE));
            } else if (cmd >= IDM_IGNORE_BASE && cmd < IDM_IGNORE_BASE + MAX_TRACKED_DEVICES) {
                int devIdx = (int)(cmd - IDM_IGNORE_BASE);
                EnterCriticalSection(&g_deviceLock);
                if (devIdx >= 0 && devIdx < g_deviceCount) {
                    g_devices[devIdx].isIgnored = !g_devices[devIdx].isIgnored;
                    PersistAllStateLocked();
                }
                LeaveCriticalSection(&g_deviceLock);
                UpdateTrayDisplay();
            } else if (cmd == IDM_EXIT) {
                DestroyWindow(hWnd);
            }
            break;
        }
        case WM_TIMER: {
            if (wParam == TIMER_ID_REFRESH) {
                TriggerRefresh();
            }
            break;
        }
        case WM_CLOSE: {
            DestroyWindow(hWnd);
            break;
        }
        case WM_DESTROY: {
            KillTimer(hWnd, TIMER_ID_REFRESH);
            StopIpcServer();
            Shell_NotifyIconW(NIM_DELETE, &g_nid);
            for (int i = 0; i < 4; i++) {
                if (g_hIcons[i]) {
                    DestroyIcon(g_hIcons[i]);
                    g_hIcons[i] = NULL;
                }
            }
            if (g_hWpdMod) {
                FreeLibrary(g_hWpdMod);
                g_hWpdMod = NULL;
            }
            PostQuitMessage(0);
            break;
        }
        default:
            return DefWindowProcW(hWnd, msg, wParam, lParam);
    }
    return 0;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    HANDLE hMutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    WCHAR exePath[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    MigrateLegacyAutoStartIfNeeded(exePath);

    InitializeCriticalSection(&g_deviceLock);
    g_refreshDoneEvent = CreateEventW(NULL, TRUE, TRUE, NULL);

    LoadConfigAndDevices(&g_config, g_devices, &g_deviceCount, MAX_TRACKED_DEVICES);
    FormatUtcIso8601Now(g_lastUpdatedUtc, sizeof(g_lastUpdatedUtc));

    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&wc);

    g_hWnd = CreateWindowExW(0, WINDOW_CLASS, APP_TITLE, 0, 0, 0, 0, 0, NULL, NULL, hInstance, NULL);
    if (!g_hWnd) {
        if (g_refreshDoneEvent) CloseHandle(g_refreshDoneEvent);
        DeleteCriticalSection(&g_deviceLock);
        if (hMutex) { ReleaseMutex(hMutex); CloseHandle(hMutex); }
        return 1;
    }

    g_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    PreloadWpdIcons(hInstance);

    g_nid.cbSize = sizeof(NOTIFYICONDATAW);
    g_nid.hWnd = g_hWnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = g_hIcons[3];
    wcsncpy_s(g_nid.szTip, 128, APP_TITLE, _TRUNCATE);

    if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
        g_nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
    }

    IpcServerCallbacks ipcCb = {0};
    ipcCb.context = NULL;
    ipcCb.onStatus = OnIpcStatus;
    ipcCb.onRefresh = OnIpcRefresh;
    ipcCb.onConfigReload = OnIpcConfigReload;
    ipcCb.onStop = OnIpcStop;
    StartIpcServer(&ipcCb);

    UpdateTrayDisplay();
    TriggerRefresh();

    SetTimer(g_hWnd, TIMER_ID_REFRESH, g_config.refreshIntervalMs, NULL);
    TrimWorkingSetMemory();

    MSG msg;
    BOOL bRet;
    while ((bRet = GetMessageW(&msg, NULL, 0, 0)) != 0) {
        if (bRet == -1) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    StopIpcServer();
    if (g_refreshDoneEvent) {
        CloseHandle(g_refreshDoneEvent);
        g_refreshDoneEvent = NULL;
    }
    DeleteCriticalSection(&g_deviceLock);

    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    return (int)msg.wParam;
}

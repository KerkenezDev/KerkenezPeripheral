#include "peripheral_core.h"
#include "peripheral_ipc.h"
#include "peripheral_flyout.h"

#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

#define WM_TRAYICON            (WM_USER + 1)
#define WM_APP_REFRESH_DONE    (WM_USER + 2)
#define WM_APP_CONFIG_RELOADED (WM_USER + 3)
#define TIMER_ID_REFRESH       1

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
static ULONGLONG g_lastFlyoutDismissTick = 0;

static CRITICAL_SECTION g_deviceLock;
static AppConfig g_config = { DEFAULT_REFRESH_INTERVAL_MS, DEFAULT_LOW_ALERT_PCT, THEME_SYSTEM };
static PeripheralDevice g_devices[MAX_TRACKED_DEVICES];
static int g_deviceCount = 0;
static char g_lastUpdatedUtc[40] = {0};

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

static void PreloadWpdIcons(HINSTANCE hInstance) {
    HICON hApp = (HICON)LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    if (!hApp) hApp = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    if (!hApp) hApp = LoadIconW(NULL, IDI_APPLICATION);
    for (int i = 0; i < 4; i++) {
        g_hIcons[i] = hApp;
    }

    HMODULE hWpd = LoadLibraryExW(L"wpdshext.dll", NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    int cx = GetSystemMetrics(SM_CXSMICON);
    int cy = GetSystemMetrics(SM_CYSMICON);
    if (cx <= 0) cx = 16;
    if (cy <= 0) cy = 16;

    if (hWpd) {
        HICON h0 = (HICON)LoadImageW(hWpd, MAKEINTRESOURCEW(WPD_BATTERY_0_25), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        HICON h1 = (HICON)LoadImageW(hWpd, MAKEINTRESOURCEW(WPD_BATTERY_25_50), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        HICON h2 = (HICON)LoadImageW(hWpd, MAKEINTRESOURCEW(WPD_BATTERY_50_75), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        HICON h3 = (HICON)LoadImageW(hWpd, MAKEINTRESOURCEW(WPD_BATTERY_75_100), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        if (h0) g_hIcons[0] = h0;
        if (h1) g_hIcons[1] = h1;
        if (h2) g_hIcons[2] = h2;
        if (h3) g_hIcons[3] = h3;
        FreeLibrary(hWpd);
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

    // Poll hardware outside lock so IPC & flyout stay responsive
    PollAllPeripherals(snapshot, &snapshotCount, MAX_TRACKED_DEVICES);

    EnterCriticalSection(&g_deviceLock);
    // Preserve any concurrent rename/ignore/hide edits made during poll
    for (int i = 0; i < snapshotCount; i++) {
        for (int g = 0; g < g_deviceCount; g++) {
            if (wcscmp(snapshot[i].persistentId, g_devices[g].persistentId) == 0) {
                wcsncpy_s(snapshot[i].customName, 128, g_devices[g].customName, _TRUNCATE);
                snapshot[i].isIgnored = g_devices[g].isIgnored;
                snapshot[i].isHidden = g_devices[g].isHidden;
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
        if (!g_devices[i].isConnected || g_devices[i].isHidden) continue;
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

    g_nid.uFlags = NIF_TIP | NIF_ICON;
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
        if (g_devices[i].isConnected && !g_devices[i].isIgnored && !g_devices[i].isHidden &&
            g_devices[i].currentBattery >= 0) {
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

// ===== IPC Callbacks =====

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
    AppConfig loadedCfg = { DEFAULT_REFRESH_INTERVAL_MS, DEFAULT_LOW_ALERT_PCT, THEME_SYSTEM };
    PeripheralDevice dummyDevs[MAX_TRACKED_DEVICES];
    int dummyCount = 0;
    LoadConfigAndDevices(&loadedCfg, dummyDevs, &dummyCount, MAX_TRACKED_DEVICES);

    EnterCriticalSection(&g_deviceLock);
    g_config.refreshIntervalMs = loadedCfg.refreshIntervalMs;
    g_config.lowAlertPct = loadedCfg.lowAlertPct;
    g_config.themeMode = loadedCfg.themeMode;
    SaveStateSnapshot(&g_config, g_devices, g_deviceCount, GetCurrentProcessId(), g_lastUpdatedUtc);
    LeaveCriticalSection(&g_deviceLock);

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_CONFIG_RELOADED, 0, 0);
    }
    return "{\"ok\":true}";
}

static void OnIpcRename(void* ctx, const char* idUtf8, const char* nameUtf8) {
    (void)ctx;
    if (!idUtf8 || !idUtf8[0]) return;
    std::wstring persistentId = Utf8ToWide(idUtf8);
    std::wstring rawName = nameUtf8 ? Utf8ToWide(nameUtf8) : L"";

    WCHAR trimmed[128] = {0};
    const WCHAR* s = rawName.c_str();
    while (*s == L' ' || *s == L'\t') s++;
    wcsncpy_s(trimmed, 128, s, _TRUNCATE);
    size_t len = wcslen(trimmed);
    while (len > 0 && (trimmed[len - 1] == L' ' || trimmed[len - 1] == L'\t')) {
        trimmed[--len] = L'\0';
    }

    EnterCriticalSection(&g_deviceLock);
    for (int i = 0; i < g_deviceCount; i++) {
        if (wcscmp(g_devices[i].persistentId, persistentId.c_str()) == 0) {
            if (trimmed[0] == L'\0' || wcscmp(trimmed, g_devices[i].defaultName) == 0) {
                g_devices[i].customName[0] = L'\0';
            } else {
                wcsncpy_s(g_devices[i].customName, 128, trimmed, _TRUNCATE);
            }
            PersistAllStateLocked();
            break;
        }
    }
    LeaveCriticalSection(&g_deviceLock);

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_REFRESH_DONE, 0, 0);
    }
}

static void OnIpcToggleIgnore(void* ctx, const char* idUtf8) {
    (void)ctx;
    if (!idUtf8 || !idUtf8[0]) return;
    std::wstring persistentId = Utf8ToWide(idUtf8);

    EnterCriticalSection(&g_deviceLock);
    for (int i = 0; i < g_deviceCount; i++) {
        if (wcscmp(g_devices[i].persistentId, persistentId.c_str()) == 0) {
            g_devices[i].isIgnored = !g_devices[i].isIgnored;
            PersistAllStateLocked();
            break;
        }
    }
    LeaveCriticalSection(&g_deviceLock);

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_REFRESH_DONE, 0, 0);
    }
}

static void OnIpcSetHidden(void* ctx, const char* idUtf8, bool hidden) {
    (void)ctx;
    if (!idUtf8 || !idUtf8[0]) return;
    std::wstring persistentId = Utf8ToWide(idUtf8);

    EnterCriticalSection(&g_deviceLock);
    for (int i = 0; i < g_deviceCount; i++) {
        if (wcscmp(g_devices[i].persistentId, persistentId.c_str()) == 0) {
            g_devices[i].isHidden = hidden;
            PersistAllStateLocked();
            break;
        }
    }
    LeaveCriticalSection(&g_deviceLock);

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_REFRESH_DONE, 0, 0);
    }
}

static void OnIpcClearDevices(void* ctx) {
    (void)ctx;
    EnterCriticalSection(&g_deviceLock);
    g_deviceCount = 0;
    memset(g_devices, 0, sizeof(g_devices));
    PersistAllStateLocked();
    LeaveCriticalSection(&g_deviceLock);

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_REFRESH_DONE, 0, 0);
    }
    TriggerRefresh();
}

static void OnIpcStop(void* ctx) {
    (void)ctx;
    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_CLOSE, 0, 0);
    }
}

// ===== Out-of-process Flyout Launcher =====

static void SpawnFlyoutProcess(int anchorX, int anchorY) {
    WCHAR exePath[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(NULL, exePath, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;

    WCHAR cmdLine[MAX_PATH + 64] = {0};
    swprintf_s(cmdLine, MAX_PATH + 64, L"\"%s\" --flyout %d %d", exePath, anchorX, anchorY);

    STARTUPINFOW si = {0};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {0};
    if (CreateProcessW(exePath, cmdLine, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == g_wmTaskbarCreated && g_wmTaskbarCreated != 0) {
        g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        Shell_NotifyIconW(NIM_ADD, &g_nid);
        UpdateTrayDisplay();
        return 0;
    }

    switch (msg) {
        case WM_APP_REFRESH_DONE: {
            UpdateTrayDisplay();
            CheckLowBatteryAlerts();
            HWND hFly = FindWindowW(FLYOUT_WINDOW_CLASS, NULL);
            if (hFly) {
                PostMessageW(hFly, WM_APP_FLYOUT_REFRESH, 0, 0);
            }
            TrimWorkingSetMemory();
            break;
        }
        case WM_APP_CONFIG_RELOADED: {
            EnterCriticalSection(&g_deviceLock);
            DWORD interval = g_config.refreshIntervalMs;
            LeaveCriticalSection(&g_deviceLock);
            SetTimer(hWnd, TIMER_ID_REFRESH, interval, NULL);
            HWND hFly = FindWindowW(FLYOUT_WINDOW_CLASS, NULL);
            if (hFly) {
                PostMessageW(hFly, WM_APP_FLYOUT_REFRESH, 0, 0);
            }
            break;
        }
        case WM_APP_FLYOUT_CLOSED: {
            g_lastFlyoutDismissTick = GetTickCount64();
            TrimWorkingSetMemory();
            break;
        }
        case WM_TRAYICON: {
            UINT eventCode = (UINT)(lParam & 0xFFFF);
            if (eventCode == WM_LBUTTONUP || eventCode == WM_RBUTTONUP) {
                HWND hFly = FindWindowW(FLYOUT_WINDOW_CLASS, NULL);
                if (hFly) {
                    PostMessageW(hFly, WM_CLOSE, 0, 0);
                    g_lastFlyoutDismissTick = GetTickCount64();
                } else if ((GetTickCount64() - g_lastFlyoutDismissTick) > 220) {
                    POINT pt;
                    GetCursorPos(&pt);
                    SpawnFlyoutProcess(pt.x, pt.y);
                }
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
            HWND hFly = FindWindowW(FLYOUT_WINDOW_CLASS, NULL);
            if (hFly) {
                PostMessageW(hFly, WM_CLOSE, 0, 0);
            }
            StopIpcServer();
            Shell_NotifyIconW(NIM_DELETE, &g_nid);
            for (int i = 0; i < 4; i++) {
                if (g_hIcons[i]) {
                    bool duplicate = false;
                    for (int j = 0; j < i; j++) {
                        if (g_hIcons[j] == g_hIcons[i]) { duplicate = true; break; }
                    }
                    if (!duplicate) DestroyIcon(g_hIcons[i]);
                    g_hIcons[i] = NULL;
                }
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

    typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(DPI_AWARENESS_CONTEXT);
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        PFN_SetProcessDpiAwarenessContext pSetDpi =
            (PFN_SetProcessDpiAwarenessContext)GetProcAddress(hUser32, "SetProcessDpiAwarenessContext");
        if (pSetDpi) {
            pSetDpi((DPI_AWARENESS_CONTEXT)-4);
        }
    }

    const WCHAR* rawCmd = GetCommandLineW();
    if (rawCmd) {
        const WCHAR* flyArg = wcsstr(rawCmd, L"--flyout");
        if (flyArg) {
            int x = 0, y = 0;
            if (swscanf_s(flyArg + 8, L"%d %d", &x, &y) != 2) {
                POINT pt;
                GetCursorPos(&pt);
                x = pt.x;
                y = pt.y;
            }
            return RunFlyoutProcess(hInstance, x, y);
        }
    }

    HANDLE hMutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    WCHAR exePath[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    MigrateLegacyAutoStartIfNeeded(exePath);
    WriteAppRegistryInfo(exePath);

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

    Shell_NotifyIconW(NIM_ADD, &g_nid);

    IpcServerCallbacks ipcCb = {0};
    ipcCb.onStatus = OnIpcStatus;
    ipcCb.onRefresh = OnIpcRefresh;
    ipcCb.onConfigReload = OnIpcConfigReload;
    ipcCb.onRename = OnIpcRename;
    ipcCb.onToggleIgnore = OnIpcToggleIgnore;
    ipcCb.onSetHidden = OnIpcSetHidden;
    ipcCb.onClearDevices = OnIpcClearDevices;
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

#include "peripheral_core.h"
#include "peripheral_ipc.h"
#include "peripheral_flyout.h"

#include <shellapi.h>
#include <shlobj.h>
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
static bool g_shutdownFlushed = false;

static DWORD SaturatingAddDword(DWORD cur, ULONGLONG add) {
    ULONGLONG sum = (ULONGLONG)cur + add;
    return (sum > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)sum;
}

static bool IsDevicesMetadataChanged(const PeripheralDevice* oldDevs, int oldCount, const PeripheralDevice* newDevs, int newCount) {
    if (oldCount != newCount) return true;
    for (int i = 0; i < newCount; i++) {
        const PeripheralDevice* a = &oldDevs[i];
        const PeripheralDevice* b = &newDevs[i];
        if (wcscmp(a->persistentId, b->persistentId) != 0) return true;
        if (wcscmp(a->containerId, b->containerId) != 0) return true;
        if (a->protocol != b->protocol) return true;
        if (a->productId != b->productId) return true;
        if (a->type != b->type) return true;
        if (wcscmp(a->defaultName, b->defaultName) != 0) return true;
        if (wcscmp(a->customName, b->customName) != 0) return true;
        if (a->isIgnored != b->isIgnored) return true;
        if (a->isHidden != b->isHidden) return true;
        if (a->lastBattery != b->lastBattery) return true;
        if (a->isConnected != b->isConnected) return true;
    }
    return false;
}

static bool IsStateSnapshotChanged(const PeripheralDevice* oldDevs, int oldCount, const PeripheralDevice* newDevs, int newCount, bool devicesDirty) {
    if (devicesDirty || oldCount != newCount) return true;
    for (int i = 0; i < newCount; i++) {
        const PeripheralDevice* a = &oldDevs[i];
        const PeripheralDevice* b = &newDevs[i];
        if (a->currentBattery != b->currentBattery) return true;
        if (a->chargingState != b->chargingState) return true;
        if (a->isCached != b->isCached) return true;
        if (a->estimatedRemainingMinutes != b->estimatedRemainingMinutes) return true;
    }
    return false;
}

static void UpdateDeviceBatteryStats(PeripheralDevice* dev, ULONGLONG nowUnix, DWORD refreshIntervalMs) {
    BatteryStatsTracker* st = &dev->stats;
    if (!st->statsLoaded) {
        InitBatteryStatsTracker(st);
        st->statsLoaded = 1;
    }

    ULONGLONG dt = 0;
    bool clockSteppedBack = false;
    if (st->lastPollUnix > 0) {
        if (nowUnix > st->lastPollUnix) {
            dt = nowUnix - st->lastPollUnix;
        } else if (st->lastPollUnix - nowUnix > 60ULL) {
            clockSteppedBack = true;
        }
    }
    st->lastPollUnix = nowUnix;

    ULONGLONG maxGapSec = ((ULONGLONG)(refreshIntervalMs / 1000u)) * 3ULL;
    if (maxGapSec < 86400ULL) maxGapSec = 86400ULL;

    int curBat = dev->currentBattery;
    bool isConnected = dev->isConnected;
    bool isCached = dev->isCached;
    bool isCharging = (dev->chargingState == CHARGING_CHARGING);
    bool unknownCharging = (dev->chargingState == CHARGING_UNKNOWN);

    // Clock jumped backward > 60s: re-anchor cleanly
    if (clockSteppedBack) {
        st->anchorBattery = (isConnected && !isCharging && !isCached && curBat >= 0 && !(unknownCharging && curBat == 100))
            ? (SHORT)curBat : (SHORT)-1;
        st->segmentWallSec = 0;
        st->segmentAwakeSec = 0;
        st->disconnectSec = 0;
        st->chargeJumpStreak = 0;
        if (curBat >= 0) st->prevBattery = (SHORT)curBat;
        dev->awakeSeconds = st->awakeSecSinceCharge;
        dev->estimatedRemainingMinutes = ComputeEstimatedRemainingMinutes(dev);
        return;
    }

    // Offline / drawer gap guardrail: do not count long gaps as drain; re-anchor cleanly
    if (dt > maxGapSec) {
        if (isConnected && curBat >= 0 && (isCharging || (st->prevBattery >= 0 && curBat >= st->prevBattery + 3))) {
            st->awakeSecSinceCharge = 0;
            st->sleepSecSinceCharge = 0;
            st->dirty = 1;
        }
        st->anchorBattery = (isConnected && !isCharging && !isCached && curBat >= 0 && !(unknownCharging && curBat == 100))
            ? (SHORT)curBat : (SHORT)-1;
        st->segmentWallSec = 0;
        st->segmentAwakeSec = 0;
        st->disconnectSec = 0;
        st->chargeJumpStreak = 0;
        if (isConnected && curBat >= 0) st->prevBattery = (SHORT)curBat;
        dev->awakeSeconds = st->awakeSecSinceCharge;
        dev->estimatedRemainingMinutes = ComputeEstimatedRemainingMinutes(dev);
        return;
    }

    // Disconnected (!isConnected): pause tracking; re-anchor after >30 min disconnected
    if (!isConnected) {
        st->disconnectSec = SaturatingAddDword(st->disconnectSec, dt);
        if (st->disconnectSec > 1800u) {
            st->anchorBattery = -1;
            st->segmentWallSec = 0;
            st->segmentAwakeSec = 0;
        }
        st->chargeJumpStreak = 0;
        dev->awakeSeconds = st->awakeSecSinceCharge;
        dev->estimatedRemainingMinutes = -1;
        return;
    }
    st->disconnectSec = 0;

    // Flicker-safe universal charge detection
    bool chargeDetected = false;
    if (isCharging) {
        chargeDetected = true;
        st->chargeJumpStreak = 0;
    } else if (!isCached && curBat >= 0) {
        int prevJump = (st->prevBattery >= 0) ? (curBat - (int)st->prevBattery) : 0;
        int anchorJump = (st->anchorBattery >= 0) ? (curBat - (int)st->anchorBattery) : 0;
        if (unknownCharging) {
            if (prevJump >= 3 || anchorJump >= 3) {
                chargeDetected = true;
                st->chargeJumpStreak = 0;
            } else if (prevJump >= 2) {
                st->chargeJumpStreak++;
                if (st->chargeJumpStreak >= 2) {
                    chargeDetected = true;
                    st->chargeJumpStreak = 0;
                }
            } else {
                st->chargeJumpStreak = 0;
            }
        } else {
            // Protocol reports CHARGING_DISCHARGING: require >= +5% jump to catch wall/wired/offline charges without tripping on sensor bounce
            if (prevJump >= 5 || anchorJump >= 5) {
                chargeDetected = true;
            }
            st->chargeJumpStreak = 0;
        }
    } else {
        st->chargeJumpStreak = 0;
    }

    if (chargeDetected) {
        if (st->awakeSecSinceCharge > 0 || st->sleepSecSinceCharge > 0 || st->segmentWallSec > 0 || st->anchorBattery >= 0) {
            st->dirty = 1;
        }
        st->awakeSecSinceCharge = 0;
        st->sleepSecSinceCharge = 0;
        st->segmentWallSec = 0;
        st->segmentAwakeSec = 0;
        st->anchorBattery = (isCharging || curBat < 0 || (unknownCharging && curBat == 100)) ? (SHORT)-1 : (SHORT)curBat;
        if (curBat >= 0) st->prevBattery = (SHORT)curBat;
        dev->awakeSeconds = 0;
        dev->estimatedRemainingMinutes = isCharging ? -1 : ComputeEstimatedRemainingMinutes(dev);
        return;
    }

    // 100% plateau guardrail for CHARGING_UNKNOWN devices (e.g. Razer headsets sitting plugged in at 100%)
    if (unknownCharging && !isCached && curBat == 100) {
        st->anchorBattery = -1;
        st->segmentWallSec = 0;
        st->segmentAwakeSec = 0;
        st->prevBattery = 100;
        dev->awakeSeconds = st->awakeSecSinceCharge;
        dev->estimatedRemainingMinutes = ComputeEstimatedRemainingMinutes(dev);
        return;
    }

    if (curBat < 0) {
        if (isCached) {
            st->sleepSecSinceCharge = SaturatingAddDword(st->sleepSecSinceCharge, dt);
        }
        dev->awakeSeconds = st->awakeSecSinceCharge;
        dev->estimatedRemainingMinutes = ComputeEstimatedRemainingMinutes(dev);
        return;
    }

    // Accumulate awake/sleep duration
    if (!isCached) {
        st->awakeSecSinceCharge = SaturatingAddDword(st->awakeSecSinceCharge, dt);
        st->segmentAwakeSec = SaturatingAddDword(st->segmentAwakeSec, dt);
    } else {
        st->sleepSecSinceCharge = SaturatingAddDword(st->sleepSecSinceCharge, dt);
    }

    // Anchor and coarse-step safe EWMA rate sampling
    if (st->anchorBattery < 0) {
        st->anchorBattery = (SHORT)curBat;
        st->segmentWallSec = 0;
        st->segmentAwakeSec = 0;
    } else {
        st->segmentWallSec = SaturatingAddDword(st->segmentWallSec, dt);
        st->trackedSpanSec = SaturatingAddDword(st->trackedSpanSec, dt);

        int delta = (int)st->anchorBattery - curBat;
        if ((delta >= 2 && delta <= 15) || (delta == 1 && st->segmentWallSec >= 600u)) {
            double sampleSecPerPct = (double)st->segmentWallSec / (double)delta;
            if (sampleSecPerPct < 30.0) sampleSecPerPct = 30.0;
            if (sampleSecPerPct > 43200.0) sampleSecPerPct = 43200.0;
            if (st->ewmaWallSecPerPct <= 0.0f) {
                st->ewmaWallSecPerPct = (float)sampleSecPerPct;
            } else {
                st->ewmaWallSecPerPct = (float)(0.88 * (double)st->ewmaWallSecPerPct + 0.12 * sampleSecPerPct);
            }
            st->observedPct = SaturatingAddDword(st->observedPct, (ULONGLONG)delta);
            st->anchorBattery = (SHORT)curBat;
            st->segmentWallSec = 0;
            st->segmentAwakeSec = 0;
            st->dirty = 1;
        } else if (delta > 15) {
            // Sudden huge drop: re-anchor cleanly instead of poisoning EWMA
            st->anchorBattery = (SHORT)curBat;
            st->segmentWallSec = 0;
            st->segmentAwakeSec = 0;
        }
    }

    // Keep pre-jump prevBattery while evaluating a +2% streak on Poll 1
    if (st->chargeJumpStreak == 0) {
        st->prevBattery = (SHORT)curBat;
    }
    dev->awakeSeconds = st->awakeSecSinceCharge;
    dev->estimatedRemainingMinutes = ComputeEstimatedRemainingMinutes(dev);
}

static void PersistDevicesAndStateLocked() {
    FormatUtcIso8601Now(g_lastUpdatedUtc, sizeof(g_lastUpdatedUtc));
    SaveDevicesOnly(g_devices, g_deviceCount);
    SaveStateSnapshot(&g_config, g_devices, g_deviceCount, GetCurrentProcessId(), g_lastUpdatedUtc);
}

static void FlushAllOnShutdown() {
    if (g_shutdownFlushed) return;
    g_shutdownFlushed = true;
    EnterCriticalSection(&g_deviceLock);
    FormatUtcIso8601Now(g_lastUpdatedUtc, sizeof(g_lastUpdatedUtc));
    SaveStateSnapshot(&g_config, g_devices, g_deviceCount, GetCurrentProcessId(), g_lastUpdatedUtc);
    SaveBatteryStats(g_devices, g_deviceCount);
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

    bool flushedStats = false;
    ULONGLONG nowUnix = GetUtcUnixSecondsNow();

    EnterCriticalSection(&g_deviceLock);
    // Preserve any concurrent rename/ignore/hide edits and tracker POD state made during poll
    bool anyUnloaded = false;
    for (int i = 0; i < snapshotCount; i++) {
        for (int g = 0; g < g_deviceCount; g++) {
            if (wcscmp(snapshot[i].persistentId, g_devices[g].persistentId) == 0) {
                wcsncpy_s(snapshot[i].customName, 128, g_devices[g].customName, _TRUNCATE);
                snapshot[i].isIgnored = g_devices[g].isIgnored;
                snapshot[i].isHidden = g_devices[g].isHidden;
                snapshot[i].lowAlertFired = g_devices[g].lowAlertFired;
                snapshot[i].stats = g_devices[g].stats;
                break;
            }
        }
        if (!snapshot[i].stats.statsLoaded) anyUnloaded = true;
    }

    if (anyUnloaded) {
        LoadBatteryStats(snapshot, snapshotCount);
    }

    for (int i = 0; i < snapshotCount; i++) {
        UpdateDeviceBatteryStats(&snapshot[i], nowUnix, g_config.refreshIntervalMs);
    }

    bool devicesDirty = IsDevicesMetadataChanged(g_devices, g_deviceCount, snapshot, snapshotCount);
    bool stateDirty = IsStateSnapshotChanged(g_devices, g_deviceCount, snapshot, snapshotCount, devicesDirty);

    g_deviceCount = snapshotCount;
    if (snapshotCount > 0) {
        memcpy(g_devices, snapshot, sizeof(PeripheralDevice) * snapshotCount);
    }
    FormatUtcIso8601Now(g_lastUpdatedUtc, sizeof(g_lastUpdatedUtc));

    if (devicesDirty) {
        SaveDevicesOnly(g_devices, g_deviceCount);
    }
    if (stateDirty) {
        SaveStateSnapshot(&g_config, g_devices, g_deviceCount, GetCurrentProcessId(), g_lastUpdatedUtc);
    }

    // Throttled battery_stats.json flush (at most once per 30 min when dirty)
    bool shouldFlushStats = false;
    for (int i = 0; i < g_deviceCount; i++) {
        const BatteryStatsTracker* st = &g_devices[i].stats;
        if (st->dirty && (st->lastFlushUnix == 0 || (nowUnix >= st->lastFlushUnix && nowUnix - st->lastFlushUnix >= 1800ULL))) {
            shouldFlushStats = true;
            break;
        }
    }
    if (shouldFlushStats) {
        if (SaveBatteryStats(g_devices, g_deviceCount)) {
            for (int i = 0; i < g_deviceCount; i++) {
                g_devices[i].stats.dirty = 0;
                g_devices[i].stats.lastFlushUnix = nowUnix;
            }
            flushedStats = true;
        }
    }
    LeaveCriticalSection(&g_deviceLock);

    if (flushedStats) {
        TrimWorkingSetMemory();
    }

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
    LoadConfigOnly(&loadedCfg);

    EnterCriticalSection(&g_deviceLock);
    bool changed = (g_config.refreshIntervalMs != loadedCfg.refreshIntervalMs ||
                    g_config.lowAlertPct != loadedCfg.lowAlertPct ||
                    g_config.themeMode != loadedCfg.themeMode);
    g_config.refreshIntervalMs = loadedCfg.refreshIntervalMs;
    g_config.lowAlertPct = loadedCfg.lowAlertPct;
    g_config.themeMode = loadedCfg.themeMode;
    if (changed) {
        SaveStateSnapshot(&g_config, g_devices, g_deviceCount, GetCurrentProcessId(), g_lastUpdatedUtc);
    }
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
            PersistDevicesAndStateLocked();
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
            g_devices[i].estimatedRemainingMinutes = ComputeEstimatedRemainingMinutes(&g_devices[i]);
            PersistDevicesAndStateLocked();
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
            PersistDevicesAndStateLocked();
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
    // Intentionally preserve battery_stats.json so re-discovered devices keep their learned rate
    PersistDevicesAndStateLocked();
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
        case WM_ENDSESSION: {
            if (wParam != 0) {
                FlushAllOnShutdown();
            }
            return 0;
        }
        case WM_CLOSE: {
            DestroyWindow(hWnd);
            break;
        }
        case WM_DESTROY: {
            KillTimer(hWnd, TIMER_ID_REFRESH);
            FlushAllOnShutdown();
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

static void RemoveStartMenuAndDesktopShortcuts() {
    WCHAR programsDir[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, SHGFP_TYPE_CURRENT, programsDir))) {
        WCHAR kerkenezDir[MAX_PATH] = {0};
        WCHAR smShortcut[MAX_PATH] = {0};
        WCHAR legacyShortcut[MAX_PATH] = {0};
        if (swprintf_s(kerkenezDir, MAX_PATH, L"%s\\Kerkenez", programsDir) > 0) {
            if (swprintf_s(smShortcut, MAX_PATH, L"%s\\Kerkenez Peripheral.lnk", kerkenezDir) > 0) {
                DeleteFileW(smShortcut);
            }
            RemoveDirectoryW(kerkenezDir);
        }
        if (swprintf_s(legacyShortcut, MAX_PATH, L"%s\\Kerkenez Peripheral.lnk", programsDir) > 0) {
            DeleteFileW(legacyShortcut);
        }
    }

    WCHAR deskDir[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, SHGFP_TYPE_CURRENT, deskDir))) {
        WCHAR deskShortcut[MAX_PATH] = {0};
        if (swprintf_s(deskShortcut, MAX_PATH, L"%s\\Kerkenez Peripheral.lnk", deskDir) > 0) {
            DeleteFileW(deskShortcut);
        }
    }
}

static int RunUninstallHandler(bool quiet) {
    if (!quiet) {
        int answer = MessageBoxW(
            NULL,
            L"This will stop Kerkenez Peripheral and remove its startup entry, Windows Installed Apps and registry entries, "
            L"Start Menu and Desktop shortcuts, and the companion CLI (kperipheral.exe).\n\n"
            L"Your settings under %APPDATA%\\Kerkenez\\peripheral and the executable file itself will be preserved.\n\n"
            L"Continue?",
            L"Uninstall Kerkenez Peripheral",
            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2
        );
        if (answer != IDYES) {
            return 0;
        }
    }

    std::string resp;
    SendIpcCommand("stop", &resp, 2000);

    HWND hFly = FindWindowW(FLYOUT_WINDOW_CLASS, NULL);
    if (hFly) {
        PostMessageW(hFly, WM_CLOSE, 0, 0);
    }

    for (int i = 0; i < 30; i++) {
        HWND hDaemon = FindWindowW(WINDOW_CLASS, NULL);
        if (!hDaemon) {
            break;
        }
        if (i == 5) {
            PostMessageW(hDaemon, WM_CLOSE, 0, 0);
        }
        Sleep(100);
    }

    SetAutoStartEnabled(false, NULL);
    RemoveStartMenuAndDesktopShortcuts();

    WCHAR cliExe[MAX_PATH] = {0};
    if (GetSuiteCliExePath(cliExe, MAX_PATH)) {
        DeleteFileW(cliExe);
    }

    RemoveAppAndUninstallRegistryInfo();

    if (!quiet) {
        MessageBoxW(
            NULL,
            L"Kerkenez Peripheral has been unregistered and cleaned up.\n\n"
            L"You can now delete KerkenezPeripheral.exe if desired.",
            L"Uninstall Kerkenez Peripheral",
            MB_OK | MB_ICONINFORMATION
        );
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
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(rawCmd, &argc);
        if (argv) {
            for (int i = 1; i < argc; i++) {
                if (_wcsicmp(argv[i], L"--flyout") == 0) {
                    int x = 0, y = 0;
                    bool parsed = false;
                    if (i + 2 < argc) {
                        WCHAR* endX = NULL;
                        WCHAR* endY = NULL;
                        long px = wcstol(argv[i + 1], &endX, 10);
                        long py = wcstol(argv[i + 2], &endY, 10);
                        if (endX != argv[i + 1] && *endX == L'\0' &&
                            endY != argv[i + 2] && *endY == L'\0') {
                            x = (int)px;
                            y = (int)py;
                            parsed = true;
                        }
                    }
                    if (!parsed) {
                        POINT pt;
                        GetCursorPos(&pt);
                        x = pt.x;
                        y = pt.y;
                    }
                    LocalFree(argv);
                    return RunFlyoutProcess(hInstance, x, y);
                }
                if (_wcsicmp(argv[i], L"--uninstall") == 0) {
                    bool quiet = false;
                    for (int j = 1; j < argc; j++) {
                        if (_wcsicmp(argv[j], L"--quiet") == 0 ||
                            _wcsicmp(argv[j], L"/quiet") == 0 ||
                            _wcsicmp(argv[j], L"-q") == 0 ||
                            _wcsicmp(argv[j], L"/S") == 0) {
                            quiet = true;
                            break;
                        }
                    }
                    LocalFree(argv);
                    return RunUninstallHandler(quiet);
                }
            }
            LocalFree(argv);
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
    WriteUninstallRegistryInfo(exePath);

    InitializeCriticalSection(&g_deviceLock);
    g_refreshDoneEvent = CreateEventW(NULL, TRUE, TRUE, NULL);

    LoadConfigAndDevices(&g_config, g_devices, &g_deviceCount, MAX_TRACKED_DEVICES);
    LoadBatteryStats(g_devices, g_deviceCount);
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

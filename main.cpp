#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE

#include <windows.h>
#include <shellapi.h>
#include <setupapi.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>

extern "C" {
    #include <hidsdi.h>
    #include <hidpi.h>
}

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "psapi.lib")

#define APP_TITLE L"KerkenezRazer"
#define WINDOW_CLASS L"KerkenezRazerNativeTrayClass"
#define MUTEX_NAME L"KerkenezRazer_Native_SingleInstance_Mutex_9876"
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE_NAME L"KerkenezRazer"
#define LEGACY_RUN_VALUE_NAME L"Razer Charge"

#define WM_TRAYICON (WM_USER + 1)
#define TIMER_ID_REFRESH 1
#define REFRESH_INTERVAL_MS 60000 // 1 minute

#define IDM_MOUSE_INFO      2001
#define IDM_HEADSET_INFO    2002
#define IDM_REFRESH         2003
#define IDM_AUTOSTART       2004
#define IDM_EXIT            2005
#define IDM_INTERVAL_1M     2011
#define IDM_INTERVAL_2M     2012
#define IDM_INTERVAL_5M     2013
#define IDM_INTERVAL_10M    2014

static DWORD g_refreshIntervalMs = 60000; // default 1 min

#define RAZER_VID 0x1532
#define BLACKSHARK_HS_PID 0x0565

#define WPD_BATTERY_0_25   710
#define WPD_BATTERY_25_50  711
#define WPD_BATTERY_50_75  712
#define WPD_BATTERY_75_100 713

static const USHORT KNOWN_MOUSE_PIDS[] = { 0x00B7, 0x00B6, 0x00C3 };

static const BYTE HEADSET_PAYLOAD_64[64] = {
    0x02, 0x00, 0x63, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x80, 0x21, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xc4, 0x00
};

struct HidDeviceInfo {
    WCHAR path[512];
    USHORT vendorId;
    USHORT productId;
    USHORT usagePage;
    USHORT usage;
};

// Global state
static HWND g_hWnd = NULL;
static NOTIFYICONDATAW g_nid = {0};
static HICON g_hIcons[4] = { NULL, NULL, NULL, NULL }; // 0: 0-25%, 1: 25-50%, 2: 50-75%, 3: 75-100%
static int g_currentIconIdx = -1;
static volatile LONG g_isRefreshing = 0;

static int g_lastMouseBattery = -1;
static int g_lastHeadsetBattery = -1;
static int g_currentMouseBattery = -1;
static bool g_mouseIsCached = false;
static int g_currentHeadsetBattery = -1;
static bool g_headsetIsCached = false;

static bool g_mouseLowAlertFired = false;
static bool g_headsetLowAlertFired = false;

static UINT g_wmTaskbarCreated = 0;

#define LogMsg(...) ((void)0)

static void TrimWorkingSetMemory() {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    EmptyWorkingSet(GetCurrentProcess());
}

static bool GetConfigDirectory(WCHAR* outDir, DWORD maxLen) {
    DWORD ret = GetEnvironmentVariableW(L"APPDATA", outDir, maxLen);
    if (ret == 0 || ret >= maxLen - 64) return false;
    wcscat_s(outDir, maxLen, L"\\Kerkenez");
    CreateDirectoryW(outDir, NULL);
    wcscat_s(outDir, maxLen, L"\\razer");
    CreateDirectoryW(outDir, NULL);
    return true;
}

static bool GetConfigFilePath(WCHAR* outPath, DWORD maxLen) {
    if (!GetConfigDirectory(outPath, maxLen)) return false;
    wcscat_s(outPath, maxLen, L"\\config.json");
    return true;
}

static bool IsAutoStartEnabled() {
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        WCHAR path[MAX_PATH];
        DWORD size = sizeof(path);
        DWORD type = 0;
        LSTATUS status = RegQueryValueExW(hKey, RUN_VALUE_NAME, NULL, &type, (LPBYTE)path, &size);
        if (status != ERROR_SUCCESS) {
            status = RegQueryValueExW(hKey, LEGACY_RUN_VALUE_NAME, NULL, &type, (LPBYTE)path, &size);
        }
        RegCloseKey(hKey);
        return (status == ERROR_SUCCESS);
    }
    return false;
}

static void SaveConfigFile() {
    WCHAR filePath[MAX_PATH];
    if (!GetConfigFilePath(filePath, MAX_PATH)) return;

    HANDLE hFile = CreateFileW(filePath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return;

    char buffer[512];
    int len = sprintf_s(buffer, sizeof(buffer),
        "{\n"
        "  \"RefreshIntervalMs\": %lu,\n"
        "  \"LastMouseBattery\": %d,\n"
        "  \"LastHeadsetBattery\": %d,\n"
        "  \"StartWithWindows\": %s\n"
        "}\n",
        g_refreshIntervalMs,
        g_lastMouseBattery,
        g_lastHeadsetBattery,
        IsAutoStartEnabled() ? "true" : "false"
    );

    if (len > 0) {
        DWORD written = 0;
        WriteFile(hFile, buffer, (DWORD)len, &written, NULL);
    }
    CloseHandle(hFile);
}

static void LoadCachedSettings() {
    WCHAR filePath[MAX_PATH];
    if (!GetConfigFilePath(filePath, MAX_PATH)) return;

    HANDLE hFile = CreateFileW(filePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        // Migration check: if config.json doesn't exist, read from old HKCU\Software\RazerCharge registry key if present
        HKEY hKey;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\RazerCharge", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
            DWORD mouseVal = 0, headsetVal = 0, intervalVal = 0, size = sizeof(DWORD);
            if (RegQueryValueExW(hKey, L"LastMouseBattery", NULL, NULL, (LPBYTE)&mouseVal, &size) == ERROR_SUCCESS) {
                if (mouseVal > 0 && mouseVal <= 100) {
                    g_lastMouseBattery = (int)mouseVal;
                    g_currentMouseBattery = g_lastMouseBattery;
                    g_mouseIsCached = true;
                }
            }
            size = sizeof(DWORD);
            if (RegQueryValueExW(hKey, L"LastHeadsetBattery", NULL, NULL, (LPBYTE)&headsetVal, &size) == ERROR_SUCCESS) {
                if (headsetVal > 0 && headsetVal <= 100) {
                    g_lastHeadsetBattery = (int)headsetVal;
                    g_currentHeadsetBattery = g_lastHeadsetBattery;
                    g_headsetIsCached = true;
                }
            }
            size = sizeof(DWORD);
            if (RegQueryValueExW(hKey, L"RefreshIntervalMs", NULL, NULL, (LPBYTE)&intervalVal, &size) == ERROR_SUCCESS) {
                if (intervalVal == 60000 || intervalVal == 120000 || intervalVal == 300000 || intervalVal == 600000) {
                    g_refreshIntervalMs = intervalVal;
                }
            }
            RegCloseKey(hKey);
        }
        SaveConfigFile();
        return;
    }

    DWORD fileSize = GetFileSize(hFile, NULL);
    if (fileSize > 0 && fileSize < 65536) {
        char* buf = (char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, fileSize + 1);
        if (buf) {
            DWORD readBytes = 0;
            if (ReadFile(hFile, buf, fileSize, &readBytes, NULL)) {
                buf[readBytes] = '\0';

                const char* pInterval = strstr(buf, "\"RefreshIntervalMs\"");
                if (pInterval) {
                    const char* colon = strchr(pInterval, ':');
                    if (colon) {
                        DWORD val = (DWORD)strtoul(colon + 1, NULL, 10);
                        if (val == 60000 || val == 120000 || val == 300000 || val == 600000) {
                            g_refreshIntervalMs = val;
                        }
                    }
                }

                const char* pMouse = strstr(buf, "\"LastMouseBattery\"");
                if (pMouse) {
                    const char* colon = strchr(pMouse, ':');
                    if (colon) {
                        int val = (int)strtol(colon + 1, NULL, 10);
                        if (val > 0 && val <= 100) {
                            g_lastMouseBattery = val;
                            g_currentMouseBattery = val;
                            g_mouseIsCached = true;
                        }
                    }
                }

                const char* pHeadset = strstr(buf, "\"LastHeadsetBattery\"");
                if (pHeadset) {
                    const char* colon = strchr(pHeadset, ':');
                    if (colon) {
                        int val = (int)strtol(colon + 1, NULL, 10);
                        if (val > 0 && val <= 100) {
                            g_lastHeadsetBattery = val;
                            g_currentHeadsetBattery = val;
                            g_headsetIsCached = true;
                        }
                    }
                }
            }
            HeapFree(GetProcessHeap(), 0, buf);
        }
    }
    CloseHandle(hFile);
}

static void SaveRefreshInterval(DWORD intervalMs) {
    g_refreshIntervalMs = intervalMs;
    SaveConfigFile();
    if (g_hWnd) {
        SetTimer(g_hWnd, TIMER_ID_REFRESH, g_refreshIntervalMs, NULL);
    }
}

static void SaveCachedBatteryLevels() {
    SaveConfigFile();
}

static void ToggleAutoStart() {
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ | KEY_WRITE, &hKey) == ERROR_SUCCESS) {
        if (IsAutoStartEnabled()) {
            RegDeleteValueW(hKey, RUN_VALUE_NAME);
            RegDeleteValueW(hKey, LEGACY_RUN_VALUE_NAME);
        } else {
            WCHAR exePath[MAX_PATH];
            GetModuleFileNameW(NULL, exePath, MAX_PATH);
            RegSetValueExW(hKey, RUN_VALUE_NAME, 0, REG_SZ, (const BYTE*)exePath, (DWORD)((wcslen(exePath) + 1) * sizeof(WCHAR)));
            RegDeleteValueW(hKey, LEGACY_RUN_VALUE_NAME);
        }
        RegCloseKey(hKey);
    }
    SaveConfigFile();
}

static HMODULE g_hWpdMod = NULL;

static void PreloadWpdIcons(HINSTANCE hInstance) {
    LogMsg("PreloadWpdIcons start\n");
    HICON hRazer = (HICON)LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    if (!hRazer) {
        hRazer = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    }
    if (!hRazer) {
        hRazer = LoadIconW(NULL, IDI_APPLICATION);
    }
    for (int i = 0; i < 4; i++) {
        g_hIcons[i] = hRazer;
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
    LogMsg("PreloadWpdIcons finished\n");
}

static int EnumerateRazerDevices(HidDeviceInfo* outDevices, int maxCount) {
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);

    HDEVINFO hDevInfo = SetupDiGetClassDevsW(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hDevInfo == INVALID_HANDLE_VALUE) return 0;

    SP_DEVICE_INTERFACE_DATA ifData;
    ifData.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

    int count = 0;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(hDevInfo, NULL, &hidGuid, i, &ifData) && count < maxCount; i++) {
        BYTE detailBuffer[1024];
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W pDetail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)detailBuffer;
        pDetail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        DWORD requiredSize = 0;
        if (SetupDiGetDeviceInterfaceDetailW(hDevInfo, &ifData, pDetail, sizeof(detailBuffer), &requiredSize, NULL)) {
            HANDLE hDev = CreateFileW(pDetail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (hDev != INVALID_HANDLE_VALUE) {
                HIDD_ATTRIBUTES attr;
                attr.Size = sizeof(HIDD_ATTRIBUTES);
                if (HidD_GetAttributes(hDev, &attr) && attr.VendorID == RAZER_VID) {
                    USHORT up = 0, u = 0;
                    PHIDP_PREPARSED_DATA pPreparsed = NULL;
                    if (HidD_GetPreparsedData(hDev, &pPreparsed)) {
                        HIDP_CAPS caps;
                        if (HidP_GetCaps(pPreparsed, &caps) == HIDP_STATUS_SUCCESS || caps.UsagePage != 0) {
                            up = caps.UsagePage;
                            u = caps.Usage;
                        }
                        HidD_FreePreparsedData(pPreparsed);
                    }

                    wcsncpy_s(outDevices[count].path, 512, pDetail->DevicePath, _TRUNCATE);
                    outDevices[count].vendorId = attr.VendorID;
                    outDevices[count].productId = attr.ProductID;
                    outDevices[count].usagePage = up;
                    outDevices[count].usage = u;
                    count++;
                }
                CloseHandle(hDev);
            }
        }
    }
    SetupDiDestroyDeviceInfoList(hDevInfo);
    return count;
}

static int QueryHeadsetBattery(bool* outIsCached) {
    HidDeviceInfo* devices = (HidDeviceInfo*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HidDeviceInfo) * 32);
    if (!devices) {
        if (g_lastHeadsetBattery > 0) {
            *outIsCached = true;
            return g_lastHeadsetBattery;
        }
        *outIsCached = false;
        return -1;
    }

    int count = EnumerateRazerDevices(devices, 32);
    WCHAR targetPath[512] = {0};

    for (int i = 0; i < count; i++) {
        if (devices[i].productId == BLACKSHARK_HS_PID) {
            if (devices[i].usagePage == 0xFF14 || wcsstr(devices[i].path, L"Col04") != NULL || wcsstr(devices[i].path, L"col04") != NULL) {
                wcsncpy_s(targetPath, 512, devices[i].path, _TRUNCATE);
                break;
            }
            if (targetPath[0] == L'\0') wcsncpy_s(targetPath, 512, devices[i].path, _TRUNCATE);
        }
    }
    HeapFree(GetProcessHeap(), 0, devices);

    if (targetPath[0] == L'\0') {
        if (g_lastHeadsetBattery > 0) {
            *outIsCached = true;
            return g_lastHeadsetBattery;
        }
        *outIsCached = false;
        return -1;
    }

    HANDLE hDev = CreateFileW(targetPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (hDev == INVALID_HANDLE_VALUE) {
        if (g_lastHeadsetBattery > 0) {
            *outIsCached = true;
            return g_lastHeadsetBattery;
        }
        *outIsCached = false;
        return -1;
    }

    BYTE outBuf[64];
    memcpy(outBuf, HEADSET_PAYLOAD_64, 64);

    OVERLAPPED ovWrite = {0};
    ovWrite.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    DWORD written = 0;
    BOOL wRes = WriteFile(hDev, outBuf, 64, &written, &ovWrite);
    if (!wRes) {
        if (GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(ovWrite.hEvent, 200) == WAIT_OBJECT_0) {
                GetOverlappedResult(hDev, &ovWrite, &written, FALSE);
                wRes = TRUE;
            } else {
                CancelIo(hDev);
                GetOverlappedResult(hDev, &ovWrite, &written, TRUE);
                wRes = FALSE;
            }
        }
    }
    if (ovWrite.hEvent) CloseHandle(ovWrite.hEvent);

    if (wRes) {
        OVERLAPPED ovRead = {0};
        ovRead.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        BYTE inBuf[65] = {0};
        DWORD readBytes = 0;
        BOOL rRes = ReadFile(hDev, inBuf, 65, &readBytes, &ovRead);
        if (!rRes) {
            if (GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(ovRead.hEvent, 300) == WAIT_OBJECT_0) {
                    GetOverlappedResult(hDev, &ovRead, &readBytes, FALSE);
                    rRes = TRUE;
                } else {
                    CancelIo(hDev);
                    GetOverlappedResult(hDev, &ovRead, &readBytes, TRUE);
                    rRes = FALSE;
                }
            }
        }
        if (ovRead.hEvent) CloseHandle(ovRead.hEvent);

        if (rRes && readBytes > 13) {
            BYTE val = inBuf[13];
            if (val > 0 && val <= 100) {
                CloseHandle(hDev);
                g_lastHeadsetBattery = val;
                SaveCachedBatteryLevels();
                *outIsCached = false;
                return val;
            }
        }
    }
    CloseHandle(hDev);

    if (g_lastHeadsetBattery > 0) {
        *outIsCached = true;
        return g_lastHeadsetBattery;
    }
    *outIsCached = false;
    return -1;
}

static void CreateOpenRazerReport(BYTE* buf, BYTE txId) {
    memset(buf, 0, 91);
    buf[0] = 0x00; // Report ID
    buf[1] = 0x00; // Status
    buf[2] = txId; // Transaction ID
    buf[3] = 0x00;
    buf[4] = 0x00;
    buf[5] = 0x00;
    buf[6] = 0x02; // Data size
    buf[7] = 0x07; // Power command class
    buf[8] = 0x80; // Get charge level

    BYTE crc = 0;
    for (int i = 2; i <= 88; i++) {
        crc ^= buf[i];
    }
    buf[89] = crc;
    buf[90] = 0x00;
}

static int QueryMouseBattery(bool* outIsCached) {
    HidDeviceInfo* devices = (HidDeviceInfo*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HidDeviceInfo) * 32);
    if (!devices) {
        if (g_lastMouseBattery > 0) {
            *outIsCached = true;
            return g_lastMouseBattery;
        }
        *outIsCached = false;
        return -1;
    }

    int count = EnumerateRazerDevices(devices, 32);
    BYTE txIds[] = { 0x00, 0x1F, 0x3F };
    int resultBattery = -1;

    // Try devices, prioritizing known mouse PIDs and MI_00
    for (int pass = 0; pass < 2 && resultBattery < 0; pass++) {
        for (int i = 0; i < count; i++) {
            if (devices[i].productId == BLACKSHARK_HS_PID) continue;
            if (wcsstr(devices[i].path, L"\\KBD") != NULL || wcsstr(devices[i].path, L"&KBD") != NULL) continue;

            bool isKnown = false;
            for (int k = 0; k < sizeof(KNOWN_MOUSE_PIDS)/sizeof(KNOWN_MOUSE_PIDS[0]); k++) {
                if (devices[i].productId == KNOWN_MOUSE_PIDS[k]) { isKnown = true; break; }
            }
            bool isMi00 = (wcsstr(devices[i].path, L"MI_00") != NULL || wcsstr(devices[i].path, L"mi_00") != NULL);

            if (pass == 0 && (!isKnown || !isMi00)) continue;

            HANDLE hDev = CreateFileW(devices[i].path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (hDev == INVALID_HANDLE_VALUE) {
                hDev = CreateFileW(devices[i].path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            }
            if (hDev == INVALID_HANDLE_VALUE) continue;

            for (int t = 0; t < 3; t++) {
                BYTE report[91];
                CreateOpenRazerReport(report, txIds[t]);

                if (HidD_SetFeature(hDev, report, 91)) {
                    Sleep(30);
                    BYTE res[91] = {0};
                    if (HidD_GetFeature(hDev, res, 91)) {
                        if (res[1] == 0x02) { // Success status
                            BYTE val9 = res[9];
                            BYTE val10 = res[10];
                            int val = val10 > 0 ? val10 : val9;
                            if (val > 0) {
                                int pct = (val > 100) ? (int)((val / 255.0) * 100.0 + 0.5) : val;
                                resultBattery = pct;
                                break;
                            }
                        }
                    }
                }
            }
            CloseHandle(hDev);
            if (resultBattery >= 0) break;
        }
    }
    HeapFree(GetProcessHeap(), 0, devices);

    if (resultBattery >= 0) {
        g_lastMouseBattery = resultBattery;
        SaveCachedBatteryLevels();
        *outIsCached = false;
        return resultBattery;
    }

    if (g_lastMouseBattery > 0) {
        *outIsCached = true;
        return g_lastMouseBattery;
    }
    *outIsCached = false;
    return -1;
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
    WCHAR mouseStr[32], headsetStr[32];
    if (g_currentMouseBattery >= 0) {
        if (g_mouseIsCached) swprintf_s(mouseStr, 32, L"%d%% (Sleep)", g_currentMouseBattery);
        else swprintf_s(mouseStr, 32, L"%d%%", g_currentMouseBattery);
    } else {
        wcscpy_s(mouseStr, 32, L"--%");
    }

    if (g_currentHeadsetBattery >= 0) {
        if (g_headsetIsCached) swprintf_s(headsetStr, 32, L"%d%% (Sleep)", g_currentHeadsetBattery);
        else swprintf_s(headsetStr, 32, L"%d%%", g_currentHeadsetBattery);
    } else {
        wcscpy_s(headsetStr, 32, L"--%");
    }

    WCHAR tip[128];
    swprintf_s(tip, 128, L"KerkenezRazer\nMouse: %s\nHeadset: %s", mouseStr, headsetStr);

    // Determine representative battery level for tray icon (minimum of connected devices)
    int representativeLevel = -1;
    if (g_currentMouseBattery >= 0 && g_currentHeadsetBattery >= 0) {
        representativeLevel = (g_currentMouseBattery < g_currentHeadsetBattery) ? g_currentMouseBattery : g_currentHeadsetBattery;
    } else if (g_currentMouseBattery >= 0) {
        representativeLevel = g_currentMouseBattery;
    } else if (g_currentHeadsetBattery >= 0) {
        representativeLevel = g_currentHeadsetBattery;
    }

    int iconIdx = 0;
    if (representativeLevel < 0 || representativeLevel < 25) iconIdx = 0;
    else if (representativeLevel < 50) iconIdx = 1;
    else if (representativeLevel < 75) iconIdx = 2;
    else iconIdx = 3;

    g_nid.uFlags = NIF_MESSAGE | NIF_TIP | NIF_ICON;
    g_nid.uCallbackMessage = WM_TRAYICON;
    wcsncpy_s(g_nid.szTip, 128, tip, _TRUNCATE);
    g_nid.hIcon = g_hIcons[iconIdx];
    g_currentIconIdx = iconIdx;

    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

static void CheckLowBatteryAlerts() {
    if (g_currentMouseBattery >= 0) {
        if (g_currentMouseBattery <= 15) {
            if (!g_mouseLowAlertFired) {
                WCHAR msg[128];
                swprintf_s(msg, 128, L"Mouse battery is at %d%%! Please connect the charger.", g_currentMouseBattery);
                ShowDesktopNotification(L"⚠️ KerkenezRazer: Mouse Low Battery", msg);
                g_mouseLowAlertFired = true;
            }
        } else if (g_currentMouseBattery > 20) {
            g_mouseLowAlertFired = false;
        }
    }

    if (g_currentHeadsetBattery >= 0) {
        if (g_currentHeadsetBattery <= 15) {
            if (!g_headsetLowAlertFired) {
                WCHAR msg[128];
                swprintf_s(msg, 128, L"Headset battery is at %d%%! Please connect the charger.", g_currentHeadsetBattery);
                ShowDesktopNotification(L"⚠️ KerkenezRazer: Headset Low Battery", msg);
                g_headsetLowAlertFired = true;
            }
        } else if (g_currentHeadsetBattery > 20) {
            g_headsetLowAlertFired = false;
        }
    }
}

#define WM_APP_REFRESH_DONE (WM_USER + 2)

static unsigned __stdcall RefreshThreadProc(void* lpParam) {
    LogMsg("RefreshThreadProc started\n");
    bool mCached = false, hCached = false;
    LogMsg("Querying mouse...\n");
    int m = QueryMouseBattery(&mCached);
    LogMsg("Mouse returned: %d (cached=%d)\n", m, (int)mCached);

    LogMsg("Querying headset...\n");
    int h = QueryHeadsetBattery(&hCached);
    LogMsg("Headset returned: %d (cached=%d)\n", h, (int)hCached);

    g_currentMouseBattery = m;
    g_mouseIsCached = mCached;
    g_currentHeadsetBattery = h;
    g_headsetIsCached = hCached;

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_REFRESH_DONE, 0, 0);
    }

    InterlockedExchange(&g_isRefreshing, 0);
    LogMsg("Refresh thread completed.\n");
    return 0;
}

static void TriggerRefresh() {
    LogMsg("TriggerRefresh called\n");
    if (InterlockedCompareExchange(&g_isRefreshing, 1, 0) == 0) {
        LogMsg("Creating refresh thread with _beginthreadex\n");
        uintptr_t hThread = _beginthreadex(NULL, 0, RefreshThreadProc, NULL, 0, NULL);
        if (hThread) CloseHandle((HANDLE)hThread);
    } else {
        LogMsg("Refresh already in progress, skipped\n");
    }
}

static void ShowContextMenu(HWND hWnd) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    WCHAR mouseItem[64], headsetItem[64];
    if (g_currentMouseBattery >= 0) {
        if (g_mouseIsCached) swprintf_s(mouseItem, 64, L"🖱️  Mouse:  %d%% (Sleep)", g_currentMouseBattery);
        else swprintf_s(mouseItem, 64, L"🖱️  Mouse:  %d%%", g_currentMouseBattery);
    } else {
        wcscpy_s(mouseItem, 64, L"🖱️  Mouse:  --%");
    }

    if (g_currentHeadsetBattery >= 0) {
        if (g_headsetIsCached) swprintf_s(headsetItem, 64, L"🎧  Headset:  %d%% (Sleep)", g_currentHeadsetBattery);
        else swprintf_s(headsetItem, 64, L"🎧  Headset:  %d%%", g_currentHeadsetBattery);
    } else {
        wcscpy_s(headsetItem, 64, L"🎧  Headset:  --%");
    }

    AppendMenuW(hMenu, MF_STRING, IDM_MOUSE_INFO, mouseItem);
    AppendMenuW(hMenu, MF_STRING, IDM_HEADSET_INFO, headsetItem);
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

    HMENU hToolsMenu = CreatePopupMenu();
    HMENU hIntervalMenu = CreatePopupMenu();
    if (hIntervalMenu) {
        AppendMenuW(hIntervalMenu, (g_refreshIntervalMs == 60000 ? MF_CHECKED : MF_STRING), IDM_INTERVAL_1M, L"1 Minute (Default)");
        AppendMenuW(hIntervalMenu, (g_refreshIntervalMs == 120000 ? MF_CHECKED : MF_STRING), IDM_INTERVAL_2M, L"2 Minutes");
        AppendMenuW(hIntervalMenu, (g_refreshIntervalMs == 300000 ? MF_CHECKED : MF_STRING), IDM_INTERVAL_5M, L"5 Minutes");
        AppendMenuW(hIntervalMenu, (g_refreshIntervalMs == 600000 ? MF_CHECKED : MF_STRING), IDM_INTERVAL_10M, L"10 Minutes");
    }

    if (hToolsMenu) {
        AppendMenuW(hToolsMenu, MF_STRING, IDM_REFRESH, L"🔄  Refresh Now");
        if (hIntervalMenu) {
            AppendMenuW(hToolsMenu, MF_POPUP, (UINT_PTR)hIntervalMenu, L"⏱️  Refresh Interval");
        }
        AppendMenuW(hToolsMenu, MF_SEPARATOR, 0, NULL);
        UINT autoStartFlags = MF_STRING;
        if (IsAutoStartEnabled()) {
            autoStartFlags |= MF_CHECKED;
        }
        AppendMenuW(hToolsMenu, autoStartFlags, IDM_AUTOSTART, L"🚀  Start with Windows");
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hToolsMenu, L"🛠️  Tools");
    }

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
        LogMsg("Taskbar recreated, re-adding tray icon\n");
        Shell_NotifyIconW(NIM_ADD, &g_nid);
        g_nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
        UpdateTrayDisplay();
        return 0;
    }

    switch (msg) {
        case WM_APP_REFRESH_DONE: {
            LogMsg("Handling WM_APP_REFRESH_DONE on main thread\n");
            UpdateTrayDisplay();
            CheckLowBatteryAlerts();
            TrimWorkingSetMemory();
            break;
        }
        case WM_TRAYICON: {
            UINT eventCode = (UINT)(LOWORD(lParam));
            if (eventCode == WM_LBUTTONUP || eventCode == WM_RBUTTONUP || eventCode == WM_CONTEXTMENU || eventCode == NIN_SELECT || eventCode == NIN_KEYSELECT) {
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
            LogMsg("WM_CLOSE received\n");
            DestroyWindow(hWnd);
            break;
        }
        case WM_DESTROY: {
            LogMsg("WM_DESTROY received\n");
            KillTimer(hWnd, TIMER_ID_REFRESH);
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
    HANDLE hMutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        LogMsg("Mutex exists, exiting.\n");
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    LoadCachedSettings();
    LogMsg("Loaded cache: mouse=%d, headset=%d, interval=%lu\n", g_lastMouseBattery, g_lastHeadsetBattery, g_refreshIntervalMs);

    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = WINDOW_CLASS;

    if (!RegisterClassExW(&wc)) {
        LogMsg("RegisterClassExW failed: %lu\n", GetLastError());
    }

    g_hWnd = CreateWindowExW(0, WINDOW_CLASS, APP_TITLE, 0, 0, 0, 0, 0, NULL, NULL, hInstance, NULL);
    if (!g_hWnd) {
        LogMsg("CreateWindowExW failed: %lu\n", GetLastError());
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
    wcsncpy_s(g_nid.szTip, 128, L"KerkenezRazer", _TRUNCATE);

    if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
        g_nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
        LogMsg("Shell_NotifyIconW NIM_ADD succeeded\n");
    } else {
        LogMsg("Shell_NotifyIconW NIM_ADD not ready yet (%lu)\n", GetLastError());
    }

    // Update display with any loaded cache first
    UpdateTrayDisplay();

    // Initial hardware query (asynchronous background thread)
    TriggerRefresh();

    // Configured refresh timer
    SetTimer(g_hWnd, TIMER_ID_REFRESH, g_refreshIntervalMs, NULL);

    TrimWorkingSetMemory();
    LogMsg("Entering message loop...\n");

    MSG msg;
    BOOL bRet;
    while ((bRet = GetMessageW(&msg, NULL, 0, 0)) != 0) {
        if (bRet == -1) {
            LogMsg("GetMessageW returned -1 (error: %lu)\n", GetLastError());
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    LogMsg("Exited message loop (msg.wParam = %lld)\n", (long long)msg.wParam);

    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    return (int)msg.wParam;
}

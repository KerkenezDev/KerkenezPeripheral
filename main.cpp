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
#include <initguid.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <bluetoothapis.h>
#include <bluetoothleapis.h>
#include <bthledef.h>

extern "C" {
    #include <hidsdi.h>
    #include <hidpi.h>
}

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "bthprops.lib")
#pragma comment(lib, "BluetoothApis.lib")

DEFINE_GUID(GUID_BLUETOOTH_GATT_SERVICE, 0x6e3bb679, 0x4372, 0x40c8, 0x9e, 0xaa, 0x45, 0x09, 0xdf, 0x26, 0x0c, 0xd8);

#ifndef DEVPKEY_Device_IsPresent_Fixed
DEFINE_DEVPROPKEY(DEVPKEY_Device_IsPresent_Fixed, 0x83da6326, 0x97a6, 0x4088, 0x94, 0x53, 0xa1, 0x92, 0x3f, 0x57, 0x3b, 0x29, 15);
#endif

#ifndef DEVPKEY_Device_BatteryLevel_Fixed
DEFINE_DEVPROPKEY(DEVPKEY_Device_BatteryLevel_Fixed, 0x104ea319, 0x6ee2, 0x4701, 0xbd, 0x47, 0x8d, 0xdb, 0xf4, 0x25, 0xbb, 0xe5, 2);
#endif

#define APP_TITLE L"KerkenezRazer"
#define WINDOW_CLASS L"KerkenezRazerNativeTrayClass"
#define MUTEX_NAME L"KerkenezRazer_Native_SingleInstance_Mutex_9876"
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE_NAME L"KerkenezRazer"
#define LEGACY_RUN_VALUE_NAME L"Razer Charge"

#define WM_TRAYICON (WM_USER + 1)
#define WM_APP_REFRESH_DONE (WM_USER + 2)
#define TIMER_ID_REFRESH 1

#define IDM_REFRESH             2003
#define IDM_AUTOSTART           2004
#define IDM_EXIT                2005
#define IDM_OPEN_CONFIG_FOLDER  2020
#define IDM_INTERVAL_1M         2011
#define IDM_INTERVAL_2M         2012
#define IDM_INTERVAL_5M         2013
#define IDM_INTERVAL_10M        2014

#define IDM_DEVICE_BASE         3000
#define IDM_RENAME_BASE         3100
#define IDM_IGNORE_BASE         3200

#define RAZER_VID 0x1532
#define KEYCHRON_VID 0x3434
#define KEYCHRON_M6_DONGLE_PID 0xD026

#define WPD_BATTERY_0_25   710
#define WPD_BATTERY_25_50  711
#define WPD_BATTERY_50_75  712
#define WPD_BATTERY_75_100 713

#define MAX_TRACKED_DEVICES 32
#define MAX_CANDIDATE_PATHS 8

static const BYTE HEADSET_PAYLOAD_64[64] = {
    0x02, 0x00, 0x63, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x80, 0x21, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xc4, 0x00
};

enum ProtocolType {
    PROTOCOL_RAZER = 0,
    PROTOCOL_BLE_GATT = 1,
    PROTOCOL_STANDARD_HID = 2,
    PROTOCOL_KEYCHRON = 3
};

enum DeviceType {
    DEVICE_TYPE_UNKNOWN = 0,
    DEVICE_TYPE_MOUSE = 1,
    DEVICE_TYPE_HEADSET = 2,
    DEVICE_TYPE_KEYBOARD = 3,
    DEVICE_TYPE_CONTROLLER = 4,
    DEVICE_TYPE_GENERIC = 5
};

struct RazerDevice {
    WCHAR persistentId[128];
    WCHAR containerId[64];
    WCHAR defaultName[128];
    WCHAR customName[128];
    DeviceType type;
    ProtocolType protocol;
    USHORT vendorId;
    USHORT productId;
    USHORT reportId;
    USHORT usagePage;
    USHORT usage;
    LONG logicalMin;
    LONG logicalMax;
    bool isFeatureReport;
    int currentBattery;
    int lastBattery;
    bool isCached;
    bool isConnected;
    bool lowAlertFired;
    bool isIgnored;
    WCHAR queryPath[512];
    WCHAR candidatePaths[MAX_CANDIDATE_PATHS][512];
    int candidatePathCount;
};

// Global state
static HWND g_hWnd = NULL;
static NOTIFYICONDATAW g_nid = {0};
static HICON g_hIcons[4] = { NULL, NULL, NULL, NULL };
static int g_currentIconIdx = -1;
static volatile LONG g_isRefreshing = 0;
static DWORD g_refreshIntervalMs = 60000; // default 1 min
static UINT g_wmTaskbarCreated = 0;
static HMODULE g_hWpdMod = NULL;

static CRITICAL_SECTION g_deviceLock;
static RazerDevice g_devices[MAX_TRACKED_DEVICES];
static int g_deviceCount = 0;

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

static bool GetDevicesFilePath(WCHAR* outPath, DWORD maxLen) {
    if (!GetConfigDirectory(outPath, maxLen)) return false;
    wcscat_s(outPath, maxLen, L"\\devices.json");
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

static void EscapeJsonString(const WCHAR* src, char* dst, size_t dstMax) {
    size_t d = 0;
    for (size_t s = 0; src[s] != L'\0' && d + 4 < dstMax; s++) {
        WCHAR ch = src[s];
        if (ch == L'\"') { dst[d++] = '\\'; dst[d++] = '\"'; }
        else if (ch == L'\\') { dst[d++] = '\\'; dst[d++] = '\\'; }
        else if (ch == L'\n') { dst[d++] = '\\'; dst[d++] = 'n'; }
        else if (ch == L'\r') { dst[d++] = '\\'; dst[d++] = 'r'; }
        else if (ch == L'\t') { dst[d++] = '\\'; dst[d++] = 't'; }
        else if (ch < 128) { dst[d++] = (char)ch; }
        else {
            char utf8[8] = {0};
            WideCharToMultiByte(CP_UTF8, 0, &ch, 1, utf8, sizeof(utf8), NULL, NULL);
            for (int k = 0; utf8[k] != '\0' && d + 1 < dstMax; k++) {
                dst[d++] = utf8[k];
            }
        }
    }
    dst[d] = '\0';
}

static bool ExtractJsonStringValue(const char* objStart, const char* objEnd, const char* key, WCHAR* outVal, size_t maxLen) {
    outVal[0] = L'\0';
    char searchKey[128];
    sprintf_s(searchKey, sizeof(searchKey), "\"%s\"", key);

    const char* pKey = strstr(objStart, searchKey);
    if (!pKey || pKey >= objEnd) return false;

    const char* colon = strchr(pKey, ':');
    if (!colon || colon >= objEnd) return false;

    const char* quote1 = strchr(colon, '\"');
    if (!quote1 || quote1 >= objEnd) return false;

    const char* p = quote1 + 1;
    char temp[512];
    size_t t = 0;
    while (*p && p < objEnd && t + 1 < sizeof(temp)) {
        if (*p == '\\') {
            p++;
            if (*p == '\"') temp[t++] = '\"';
            else if (*p == '\\') temp[t++] = '\\';
            else if (*p == 'n') temp[t++] = '\n';
            else if (*p == 'r') temp[t++] = '\r';
            else if (*p == 't') temp[t++] = '\t';
            else if (*p) temp[t++] = *p;
            p++;
        } else if (*p == '\"') {
            break;
        } else {
            temp[t++] = *p++;
        }
    }
    temp[t] = '\0';
    MultiByteToWideChar(CP_UTF8, 0, temp, -1, outVal, (int)maxLen);
    return true;
}

static bool ExtractJsonIntValue(const char* objStart, const char* objEnd, const char* key, int* outVal) {
    char searchKey[128];
    sprintf_s(searchKey, sizeof(searchKey), "\"%s\"", key);

    const char* pKey = strstr(objStart, searchKey);
    if (!pKey || pKey >= objEnd) return false;

    const char* colon = strchr(pKey, ':');
    if (!colon || colon >= objEnd) return false;

    const char* valStart = colon + 1;
    while (*valStart == ' ' || *valStart == '\t' || *valStart == '\"') valStart++;

    *outVal = (int)strtol(valStart, NULL, 0);
    return true;
}

static bool ExtractJsonBoolValue(const char* objStart, const char* objEnd, const char* key, bool* outVal) {
    char searchKey[128];
    sprintf_s(searchKey, sizeof(searchKey), "\"%s\"", key);

    const char* pKey = strstr(objStart, searchKey);
    if (!pKey || pKey >= objEnd) return false;

    const char* colon = strchr(pKey, ':');
    if (!colon || colon >= objEnd) return false;

    const char* valStart = colon + 1;
    while (*valStart == ' ' || *valStart == '\t' || *valStart == '\r' || *valStart == '\n') valStart++;

    if (_strnicmp(valStart, "true", 4) == 0) {
        *outVal = true;
        return true;
    } else if (_strnicmp(valStart, "false", 5) == 0) {
        *outVal = false;
        return true;
    }
    return false;
}

static const WCHAR* GetDeviceIconPrefix(DeviceType type) {
    switch (type) {
        case DEVICE_TYPE_CONTROLLER: return L"🎮  ";
        case DEVICE_TYPE_KEYBOARD:   return L"⌨️  ";
        case DEVICE_TYPE_HEADSET:    return L"🎧  ";
        case DEVICE_TYPE_MOUSE:      return L"🖱️  ";
        case DEVICE_TYPE_GENERIC:    return L"🔋  ";
        default:                     return L"🔌  ";
    }
}

static const char* GetDeviceTypeString(DeviceType type) {
    switch (type) {
        case DEVICE_TYPE_CONTROLLER: return "controller";
        case DEVICE_TYPE_KEYBOARD:   return "keyboard";
        case DEVICE_TYPE_HEADSET:    return "headset";
        case DEVICE_TYPE_MOUSE:      return "mouse";
        case DEVICE_TYPE_GENERIC:    return "generic";
        default:                     return "unknown";
    }
}

static const char* GetProtocolString(ProtocolType proto) {
    switch (proto) {
        case PROTOCOL_BLE_GATT: return "ble";
        case PROTOCOL_STANDARD_HID: return "standard_hid";
        case PROTOCOL_KEYCHRON: return "keychron";
        default: return "razer";
    }
}

static void SaveDevicesFile() {
    WCHAR devFilePath[MAX_PATH];
    WCHAR cfgFilePath[MAX_PATH];
    if (!GetDevicesFilePath(devFilePath, MAX_PATH)) return;
    GetConfigFilePath(cfgFilePath, MAX_PATH);

    EnterCriticalSection(&g_deviceLock);

    // Build JSON representation
    char buffer[16384];
    char* p = buffer;
    size_t rem = sizeof(buffer);

    int n = sprintf_s(p, rem, "{\n  \"devices\": [\n");
    if (n > 0) { p += n; rem -= n; }

    int firstMouseBattery = -1;
    int firstHeadsetBattery = -1;
    int firstKeyboardBattery = -1;

    for (int i = 0; i < g_deviceCount; i++) {
        if (g_devices[i].type == DEVICE_TYPE_MOUSE && firstMouseBattery < 0) {
            firstMouseBattery = (g_devices[i].currentBattery >= 0) ? g_devices[i].currentBattery : g_devices[i].lastBattery;
        } else if (g_devices[i].type == DEVICE_TYPE_HEADSET && firstHeadsetBattery < 0) {
            firstHeadsetBattery = (g_devices[i].currentBattery >= 0) ? g_devices[i].currentBattery : g_devices[i].lastBattery;
        } else if (g_devices[i].type == DEVICE_TYPE_KEYBOARD && firstKeyboardBattery < 0) {
            firstKeyboardBattery = (g_devices[i].currentBattery >= 0) ? g_devices[i].currentBattery : g_devices[i].lastBattery;
        }

        char escId[256], escCont[128], escDef[256], escCust[256];
        EscapeJsonString(g_devices[i].persistentId, escId, sizeof(escId));
        EscapeJsonString(g_devices[i].containerId, escCont, sizeof(escCont));
        EscapeJsonString(g_devices[i].defaultName, escDef, sizeof(escDef));
        EscapeJsonString(g_devices[i].customName, escCust, sizeof(escCust));

        const char* typeStr = GetDeviceTypeString(g_devices[i].type);

        n = sprintf_s(p, rem,
            "    {\n"
            "      \"id\": \"%s\",\n"
            "      \"containerId\": \"%s\",\n"
            "      \"protocol\": \"%s\",\n"
            "      \"pid\": \"0x%04X\",\n"
            "      \"type\": \"%s\",\n"
            "      \"defaultName\": \"%s\",\n"
            "      \"customName\": \"%s\",\n"
            "      \"isIgnored\": %s,\n"
            "      \"lastBattery\": %d,\n"
            "      \"isConnected\": %s\n"
            "    }%s\n",
            escId, escCont, GetProtocolString(g_devices[i].protocol), g_devices[i].productId,
            typeStr, escDef, escCust,
            g_devices[i].isIgnored ? "true" : "false",
            g_devices[i].lastBattery,
            g_devices[i].isConnected ? "true" : "false",
            (i + 1 < g_deviceCount) ? "," : ""
        );
        if (n > 0) { p += n; rem -= n; }
    }

    n = sprintf_s(p, rem, "  ]\n}\n");
    if (n > 0) { p += n; rem -= n; }

    // Save devices.json
    HANDLE hDevFile = CreateFileW(devFilePath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hDevFile != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hDevFile, buffer, (DWORD)strlen(buffer), &written, NULL);
        CloseHandle(hDevFile);
    }

    // Save config.json (also contains device list + app-wide settings)
    HANDLE hCfgFile = CreateFileW(cfgFilePath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hCfgFile != INVALID_HANDLE_VALUE) {
        char cfgBuf[16384];
        char* cp = cfgBuf;
        size_t crem = sizeof(cfgBuf);

        int cn = sprintf_s(cp, crem,
            "{\n"
            "  \"RefreshIntervalMs\": %lu,\n"
            "  \"LastMouseBattery\": %d,\n"
            "  \"LastHeadsetBattery\": %d,\n"
            "  \"LastKeyboardBattery\": %d,\n"
            "  \"StartWithWindows\": %s,\n"
            "  \"devices\": [\n",
            g_refreshIntervalMs,
            firstMouseBattery,
            firstHeadsetBattery,
            firstKeyboardBattery,
            IsAutoStartEnabled() ? "true" : "false"
        );
        if (cn > 0) { cp += cn; crem -= cn; }

        for (int i = 0; i < g_deviceCount; i++) {
            char escId[256], escDef[256], escCust[256];
            EscapeJsonString(g_devices[i].persistentId, escId, sizeof(escId));
            EscapeJsonString(g_devices[i].defaultName, escDef, sizeof(escDef));
            EscapeJsonString(g_devices[i].customName, escCust, sizeof(escCust));
            const char* typeStr = GetDeviceTypeString(g_devices[i].type);

            cn = sprintf_s(cp, crem,
                "    {\n"
                "      \"id\": \"%s\",\n"
                "      \"protocol\": \"%s\",\n"
                "      \"pid\": \"0x%04X\",\n"
                "      \"type\": \"%s\",\n"
                "      \"defaultName\": \"%s\",\n"
                "      \"customName\": \"%s\",\n"
                "      \"isIgnored\": %s,\n"
                "      \"lastBattery\": %d\n"
                "    }%s\n",
                escId, GetProtocolString(g_devices[i].protocol), g_devices[i].productId, typeStr, escDef, escCust,
                g_devices[i].isIgnored ? "true" : "false",
                g_devices[i].lastBattery,
                (i + 1 < g_deviceCount) ? "," : ""
            );
            if (cn > 0) { cp += cn; crem -= cn; }
        }

        cn = sprintf_s(cp, crem, "  ]\n}\n");
        if (cn > 0) { cp += cn; crem -= cn; }

        DWORD written = 0;
        WriteFile(hCfgFile, cfgBuf, (DWORD)strlen(cfgBuf), &written, NULL);
        CloseHandle(hCfgFile);
    }

    LeaveCriticalSection(&g_deviceLock);
}

static void ParseDevicesFromJson(const char* buf) {
    const char* devArr = strstr(buf, "\"devices\"");
    if (!devArr) return;

    const char* startBracket = strchr(devArr, '[');
    const char* endBracket = strrchr(devArr, ']');
    if (!startBracket || !endBracket || endBracket <= startBracket) return;

    const char* cur = startBracket;
    while (cur < endBracket && g_deviceCount < MAX_TRACKED_DEVICES) {
        const char* objStart = strchr(cur, '{');
        if (!objStart || objStart >= endBracket) break;

        const char* p = objStart + 1;
        int depth = 1;
        bool inStr = false;
        bool escape = false;
        while (*p && depth > 0 && p < endBracket) {
            if (escape) {
                escape = false;
            } else if (*p == '\\') {
                escape = true;
            } else if (*p == '\"') {
                inStr = !inStr;
            } else if (!inStr) {
                if (*p == '{') depth++;
                else if (*p == '}') depth--;
            }
            p++;
        }
        if (depth != 0) break;
        const char* objEnd = p - 1;

        WCHAR id[128] = {0}, contId[64] = {0}, defName[128] = {0}, custName[128] = {0}, typeStr[32] = {0}, protoStr[32] = {0};
        int pidVal = 0, bat = -1;

        ExtractJsonStringValue(objStart, objEnd, "id", id, 128);
        ExtractJsonStringValue(objStart, objEnd, "containerId", contId, 64);
        ExtractJsonStringValue(objStart, objEnd, "protocol", protoStr, 32);
        ExtractJsonStringValue(objStart, objEnd, "defaultName", defName, 128);
        ExtractJsonStringValue(objStart, objEnd, "customName", custName, 128);
        ExtractJsonStringValue(objStart, objEnd, "type", typeStr, 32);
        ExtractJsonIntValue(objStart, objEnd, "pid", &pidVal);
        ExtractJsonIntValue(objStart, objEnd, "lastBattery", &bat);

        if (id[0] != L'\0' || defName[0] != L'\0') {
            // Check if already in list
            int foundIdx = -1;
            for (int k = 0; k < g_deviceCount; k++) {
                if (wcscmp(g_devices[k].persistentId, id) == 0) {
                    foundIdx = k;
                    break;
                }
            }

            int idx = (foundIdx >= 0) ? foundIdx : g_deviceCount++;
            wcsncpy_s(g_devices[idx].persistentId, 128, id, _TRUNCATE);
            wcsncpy_s(g_devices[idx].containerId, 64, contId, _TRUNCATE);
            wcsncpy_s(g_devices[idx].defaultName, 128, defName, _TRUNCATE);
            wcsncpy_s(g_devices[idx].customName, 128, custName, _TRUNCATE);
            bool isIgnoredVal = false;
            if (ExtractJsonBoolValue(objStart, objEnd, "isIgnored", &isIgnoredVal)) {
                g_devices[idx].isIgnored = isIgnoredVal;
            }
            g_devices[idx].productId = (USHORT)pidVal;
            g_devices[idx].lastBattery = bat;
            g_devices[idx].currentBattery = bat;
            g_devices[idx].isCached = (bat > 0);
            g_devices[idx].isConnected = false;

            if (_wcsicmp(protoStr, L"ble") == 0) {
                g_devices[idx].protocol = PROTOCOL_BLE_GATT;
            } else if (_wcsicmp(protoStr, L"standard_hid") == 0) {
                g_devices[idx].protocol = PROTOCOL_STANDARD_HID;
            } else if (_wcsicmp(protoStr, L"keychron") == 0) {
                g_devices[idx].protocol = PROTOCOL_KEYCHRON;
            } else {
                g_devices[idx].protocol = PROTOCOL_RAZER;
            }

            if (_wcsicmp(typeStr, L"headset") == 0) {
                g_devices[idx].type = DEVICE_TYPE_HEADSET;
            } else if (_wcsicmp(typeStr, L"mouse") == 0) {
                g_devices[idx].type = DEVICE_TYPE_MOUSE;
            } else if (_wcsicmp(typeStr, L"keyboard") == 0) {
                g_devices[idx].type = DEVICE_TYPE_KEYBOARD;
            } else if (_wcsicmp(typeStr, L"controller") == 0) {
                g_devices[idx].type = DEVICE_TYPE_CONTROLLER;
            } else if (_wcsicmp(typeStr, L"generic") == 0) {
                g_devices[idx].type = DEVICE_TYPE_GENERIC;
            } else {
                g_devices[idx].type = DEVICE_TYPE_UNKNOWN;
            }
        }

        cur = objEnd + 1;
    }
}

static void LoadCachedSettings() {
    EnterCriticalSection(&g_deviceLock);

    WCHAR cfgFilePath[MAX_PATH];
    if (GetConfigFilePath(cfgFilePath, MAX_PATH)) {
        HANDLE hFile = CreateFileW(cfgFilePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hFile != INVALID_HANDLE_VALUE) {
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
                        ParseDevicesFromJson(buf);
                    }
                    HeapFree(GetProcessHeap(), 0, buf);
                }
            }
            CloseHandle(hFile);
        }
    }

    // Also load devices.json if present (has priority for device custom names)
    WCHAR devFilePath[MAX_PATH];
    if (GetDevicesFilePath(devFilePath, MAX_PATH)) {
        HANDLE hDevFile = CreateFileW(devFilePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hDevFile != INVALID_HANDLE_VALUE) {
            DWORD devSize = GetFileSize(hDevFile, NULL);
            if (devSize > 0 && devSize < 65536) {
                char* dbuf = (char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, devSize + 1);
                if (dbuf) {
                    DWORD dRead = 0;
                    if (ReadFile(hDevFile, dbuf, devSize, &dRead, NULL)) {
                        dbuf[dRead] = '\0';
                        ParseDevicesFromJson(dbuf);
                    }
                    HeapFree(GetProcessHeap(), 0, dbuf);
                }
            }
            CloseHandle(hDevFile);
        }
    }

    LeaveCriticalSection(&g_deviceLock);
}

static void SaveRefreshInterval(DWORD intervalMs) {
    g_refreshIntervalMs = intervalMs;
    SaveDevicesFile();
    if (g_hWnd) {
        SetTimer(g_hWnd, TIMER_ID_REFRESH, g_refreshIntervalMs, NULL);
    }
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
    SaveDevicesFile();
}

static void PreloadWpdIcons(HINSTANCE hInstance) {
    HICON hRazer = (HICON)LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    if (!hRazer) hRazer = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    if (!hRazer) hRazer = LoadIconW(NULL, IDI_APPLICATION);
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
}

static bool IsHeadsetPid(USHORT pid) {
    switch (pid) {
        case 0x0565: // BlackShark V2 HyperSpeed
        case 0x0527: // BlackShark V2 Pro (2020)
        case 0x0555: // BlackShark V2 Pro (2023)
        case 0x0567: // BlackShark V2 Pro (Console)
        case 0x0529: // Barracuda X
        case 0x053A: // Barracuda X (2022)
        case 0x0546: // Barracuda Pro
        case 0x0547: // Barracuda
        case 0x0524: // Kraken BT
        case 0x0520: // Nari
        case 0x0521: // Nari Ultimate
            return true;
        default:
            return false;
    }
}

static bool IsMousePid(USHORT pid) {
    switch (pid) {
        case 0x00B7: // DeathAdder V3 Pro
        case 0x00B6: // DeathAdder V3 Pro Wired
        case 0x00C3: // Viper V3 Pro
        case 0x00A5: // Viper V2 Pro
        case 0x0090: // DeathAdder V2 Pro
        case 0x0078: // Viper Ultimate
        case 0x0083: // Basilisk Ultimate
        case 0x00B9: // Basilisk V3 Pro
        case 0x009C: // Orochi V2
        case 0x00B2: // Naga V2 Pro
        case 0x00C0: // Cobra Pro
        case 0x007B: // DeathAdder V2
        case 0x0084: // Basilisk V2
        case 0x008F: // DeathAdder Essential
        case 0x00A4: // DeathAdder V3
            return true;
        default:
            return false;
    }
}

static bool IsKeyboardPid(USHORT pid) {
    switch (pid) {
        case 0x0256: // BlackWidow V3 Pro (Wireless)
        case 0x0282: // DeathStalker V2 Pro (Wireless)
        case 0x0284: // DeathStalker V2 Pro TKL (Wireless)
        case 0x0258: // BlackWidow V3 Mini HyperSpeed (Wireless)
        case 0x0296: // BlackWidow V4 Pro
        case 0x0252: // BlackWidow V3
        case 0x026B: // Huntsman V2
        case 0x0266: // Huntsman Mini
        case 0x0286: // Huntsman V2 TKL
        case 0x02A5: // Huntsman V3 Pro
        case 0x02A6: // Huntsman V3 Pro TKL
        case 0x02A7: // Huntsman V3 Pro Mini
        case 0x0245: // Cynosa V2
        case 0x026F: // Ornata V3
        case 0x02A2: // Ornata V3 X
        case 0x026C: // Tartarus Pro
            return true;
        default:
            return false;
    }
}

static DeviceType ClassifyDevice(USHORT pid, const WCHAR* prodString, const WCHAR* devPath) {
    if (pid == KEYCHRON_M6_DONGLE_PID) return DEVICE_TYPE_MOUSE;
    if (IsHeadsetPid(pid)) return DEVICE_TYPE_HEADSET;
    if (IsMousePid(pid)) return DEVICE_TYPE_MOUSE;
    if (IsKeyboardPid(pid)) return DEVICE_TYPE_KEYBOARD;

    if (prodString && prodString[0] != L'\0') {
        WCHAR lower[256];
        wcsncpy_s(lower, 256, prodString, _TRUNCATE);
        _wcslwr_s(lower, 256);
        if (wcsstr(lower, L"controller") || wcsstr(lower, L"gamepad") || wcsstr(lower, L"xbox") || wcsstr(lower, L"dualsense") || wcsstr(lower, L"joystick")) {
            return DEVICE_TYPE_CONTROLLER;
        }
        if (wcsstr(lower, L"headset") || wcsstr(lower, L"blackshark") || wcsstr(lower, L"barracuda") || wcsstr(lower, L"kraken") || wcsstr(lower, L"nari") || wcsstr(lower, L"headphone") || wcsstr(lower, L"earbuds") || wcsstr(lower, L"airpods") || wcsstr(lower, L"buds")) {
            return DEVICE_TYPE_HEADSET;
        }
        if (wcsstr(lower, L"keychron") && (wcsstr(lower, L"mouse") || wcsstr(lower, L"m6") || wcsstr(lower, L"m1") || wcsstr(lower, L"m2") || wcsstr(lower, L"m3") || wcsstr(lower, L"m4") || wcsstr(lower, L"m7"))) {
            return DEVICE_TYPE_MOUSE;
        }
        if (wcsstr(lower, L"mouse") || wcsstr(lower, L"deathadder") || wcsstr(lower, L"viper") || wcsstr(lower, L"basilisk") || wcsstr(lower, L"naga") || wcsstr(lower, L"cobra") || wcsstr(lower, L"orochi") || wcsstr(lower, L"mamba") || wcsstr(lower, L"m6")) {
            return DEVICE_TYPE_MOUSE;
        }
        if (wcsstr(lower, L"keyboard") || wcsstr(lower, L"blackwidow") || wcsstr(lower, L"huntsman") || wcsstr(lower, L"deathstalker") || wcsstr(lower, L"ornata") || wcsstr(lower, L"cynosa") || wcsstr(lower, L"tartarus") || wcsstr(lower, L"keychron")) {
            return DEVICE_TYPE_KEYBOARD;
        }
    }

    if (devPath) {
        if (wcsstr(devPath, L"col04") || wcsstr(devPath, L"Col04")) return DEVICE_TYPE_HEADSET;
    }

    return DEVICE_TYPE_GENERIC;
}

static int QuerySingleBleBattery(const RazerDevice* dev) {
    HANDLE hService = CreateFileW(dev->queryPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hService == INVALID_HANDLE_VALUE) return -1;

    int resultBattery = -1;
    USHORT charCount = 0;
    HRESULT hr = BluetoothGATTGetCharacteristics(hService, NULL, 0, NULL, &charCount, BLUETOOTH_GATT_FLAG_NONE);
    if (hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA) && charCount > 0) {
        PBTH_LE_GATT_CHARACTERISTIC pChars = (PBTH_LE_GATT_CHARACTERISTIC)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(BTH_LE_GATT_CHARACTERISTIC) * charCount);
        if (pChars) {
            USHORT actualCount = 0;
            hr = BluetoothGATTGetCharacteristics(hService, NULL, charCount, pChars, &actualCount, BLUETOOTH_GATT_FLAG_NONE);
            if (SUCCEEDED(hr)) {
                for (USHORT c = 0; c < actualCount; c++) {
                    if (pChars[c].CharacteristicUuid.IsShortUuid && pChars[c].CharacteristicUuid.Value.ShortUuid == 0x2A19) {
                        USHORT valSize = 0;
                        hr = BluetoothGATTGetCharacteristicValue(hService, &pChars[c], 0, NULL, &valSize, BLUETOOTH_GATT_FLAG_NONE);
                        if (hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA) && valSize > 0) {
                            PBTH_LE_GATT_CHARACTERISTIC_VALUE pVal = (PBTH_LE_GATT_CHARACTERISTIC_VALUE)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, valSize);
                            if (pVal) {
                                hr = BluetoothGATTGetCharacteristicValue(hService, &pChars[c], valSize, pVal, NULL, BLUETOOTH_GATT_FLAG_NONE);
                                if (SUCCEEDED(hr) && pVal->DataSize >= 1) {
                                    resultBattery = (int)pVal->Data[0];
                                }
                                HeapFree(GetProcessHeap(), 0, pVal);
                            }
                        }
                        break;
                    }
                }
            }
            HeapFree(GetProcessHeap(), 0, pChars);
        }
    }
    CloseHandle(hService);
    return resultBattery;
}

static int QuerySingleStandardHidBattery(const RazerDevice* dev) {
    HANDLE hDev = CreateFileW(dev->queryPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hDev == INVALID_HANDLE_VALUE) {
        hDev = CreateFileW(dev->queryPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (hDev == INVALID_HANDLE_VALUE) {
        hDev = CreateFileW(dev->queryPath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (hDev == INVALID_HANDLE_VALUE) return -1;

    int resultBattery = -1;
    PHIDP_PREPARSED_DATA pPreparsed = NULL;
    if (HidD_GetPreparsedData(hDev, &pPreparsed)) {
        HIDP_CAPS caps;
        if (HidP_GetCaps(pPreparsed, &caps) == HIDP_STATUS_SUCCESS) {
            if (dev->isFeatureReport && caps.FeatureReportByteLength > 0) {
                BYTE* report = (BYTE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, caps.FeatureReportByteLength);
                if (report) {
                    report[0] = (BYTE)dev->reportId;
                    if (HidD_GetFeature(hDev, report, caps.FeatureReportByteLength)) {
                        ULONG val = 0;
                        if (HidP_GetUsageValue(HidP_Feature, dev->usagePage, 0, dev->usage, &val, pPreparsed, (PCHAR)report, caps.FeatureReportByteLength) == HIDP_STATUS_SUCCESS) {
                            if (dev->logicalMax > dev->logicalMin && dev->logicalMax != 100) {
                                int scaled = (int)(((val - dev->logicalMin) * 100.0) / (dev->logicalMax - dev->logicalMin) + 0.5);
                                if (scaled >= 0 && scaled <= 100) resultBattery = scaled;
                            } else {
                                if (val <= 100) resultBattery = (int)val;
                            }
                        }
                    }
                    HeapFree(GetProcessHeap(), 0, report);
                }
            }
            if (resultBattery < 0 && caps.InputReportByteLength > 0) {
                BYTE* report = (BYTE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, caps.InputReportByteLength);
                if (report) {
                    report[0] = (BYTE)dev->reportId;
                    if (HidD_GetInputReport(hDev, report, caps.InputReportByteLength)) {
                        ULONG val = 0;
                        if (HidP_GetUsageValue(HidP_Input, dev->usagePage, 0, dev->usage, &val, pPreparsed, (PCHAR)report, caps.InputReportByteLength) == HIDP_STATUS_SUCCESS) {
                            if (dev->logicalMax > dev->logicalMin && dev->logicalMax != 100) {
                                int scaled = (int)(((val - dev->logicalMin) * 100.0) / (dev->logicalMax - dev->logicalMin) + 0.5);
                                if (scaled >= 0 && scaled <= 100) resultBattery = scaled;
                            } else {
                                if (val <= 100) resultBattery = (int)val;
                            }
                        }
                    }
                    HeapFree(GetProcessHeap(), 0, report);
                }
            }
        }
        HidD_FreePreparsedData(pPreparsed);
    }
    CloseHandle(hDev);
    return resultBattery;
}

static int QuerySingleKeychronBattery(const RazerDevice* dev) {
    int pathCount = 0;
    const WCHAR* paths[MAX_CANDIDATE_PATHS + 1];
    if (dev->queryPath[0] != L'\0') {
        paths[pathCount++] = dev->queryPath;
    }
    for (int c = 0; c < dev->candidatePathCount; c++) {
        if (dev->candidatePaths[c][0] != L'\0' && wcscmp(dev->candidatePaths[c], dev->queryPath) != 0) {
            paths[pathCount++] = dev->candidatePaths[c];
        }
    }

    for (int p = 0; p < pathCount; p++) {
        HANDLE hDev = CreateFileW(paths[p], GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (hDev == INVALID_HANDLE_VALUE) continue;

        BYTE outBuf[64] = {0};
        outBuf[0] = 0xB3;
        outBuf[1] = 0x06;

        OVERLAPPED ovWrite = {0};
        ovWrite.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        DWORD written = 0;
        BOOL wRes = WriteFile(hDev, outBuf, 64, &written, &ovWrite);
        if (!wRes && GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(ovWrite.hEvent, 300) == WAIT_OBJECT_0) {
                GetOverlappedResult(hDev, &ovWrite, &written, FALSE);
                wRes = TRUE;
            } else {
                CancelIo(hDev);
                GetOverlappedResult(hDev, &ovWrite, &written, TRUE);
                wRes = FALSE;
            }
        }
        if (ovWrite.hEvent) CloseHandle(ovWrite.hEvent);

        if (wRes) {
            BYTE inBuf[65] = {0};
            OVERLAPPED ovRead = {0};
            ovRead.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            DWORD readBytes = 0;
            BOOL rRes = ReadFile(hDev, inBuf, 64, &readBytes, &ovRead);
            if (!rRes && GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(ovRead.hEvent, 400) == WAIT_OBJECT_0) {
                    GetOverlappedResult(hDev, &ovRead, &readBytes, FALSE);
                    rRes = TRUE;
                } else {
                    CancelIo(hDev);
                    GetOverlappedResult(hDev, &ovRead, &readBytes, TRUE);
                    rRes = FALSE;
                }
            }
            if (ovRead.hEvent) CloseHandle(ovRead.hEvent);

            if (rRes && readBytes >= 21) {
                int bat = -1;
                if (inBuf[0] == 0xB4 && inBuf[1] == 0x06 && inBuf[2] == 0x00) {
                    bat = (int)inBuf[20];
                } else if (inBuf[1] == 0xB4 && inBuf[2] == 0x06 && inBuf[3] == 0x00 && readBytes >= 22) {
                    bat = (int)inBuf[21];
                }

                if (bat > 0 && bat <= 100) {
                    CloseHandle(hDev);
                    return bat;
                }
            }
        }
        CloseHandle(hDev);
    }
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

static int QuerySingleKeyboardBattery(const RazerDevice* dev) {
    BYTE txIds[] = { 0x00, 0x1F, 0x3F };

    int pathCount = 0;
    const WCHAR* paths[MAX_CANDIDATE_PATHS + 1];
    if (dev->queryPath[0] != L'\0') {
        paths[pathCount++] = dev->queryPath;
    }
    for (int c = 0; c < dev->candidatePathCount; c++) {
        if (dev->candidatePaths[c][0] != L'\0' && wcscmp(dev->candidatePaths[c], dev->queryPath) != 0) {
            paths[pathCount++] = dev->candidatePaths[c];
        }
    }

    for (int p = 0; p < pathCount; p++) {
        HANDLE hDev = CreateFileW(paths[p], GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (hDev == INVALID_HANDLE_VALUE) {
            hDev = CreateFileW(paths[p], 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        }
        if (hDev == INVALID_HANDLE_VALUE) continue;

        for (int t = 0; t < 3; t++) {
            BYTE report[91];
            CreateOpenRazerReport(report, txIds[t]);

            if (HidD_SetFeature(hDev, report, 91)) {
                Sleep(30);
                BYTE res[91] = {0};
                if (HidD_GetFeature(hDev, res, 91)) {
                    if (res[1] == 0x02) { // Success
                        BYTE val9 = res[9];
                        BYTE val10 = res[10];
                        int val = val10 > 0 ? val10 : val9;
                        if (val > 0) {
                            int pct = (val > 100) ? (int)((val / 255.0) * 100.0 + 0.5) : val;
                            CloseHandle(hDev);
                            return pct;
                        }
                    }
                }
            }
        }
        CloseHandle(hDev);
    }
    return -1;
}

static int QuerySingleMouseBattery(const RazerDevice* dev) {
    BYTE txIds[] = { 0x00, 0x1F, 0x3F };

    // Try queryPath first, then candidate paths
    int pathCount = 0;
    const WCHAR* paths[MAX_CANDIDATE_PATHS + 1];
    if (dev->queryPath[0] != L'\0') {
        paths[pathCount++] = dev->queryPath;
    }
    for (int c = 0; c < dev->candidatePathCount; c++) {
        if (dev->candidatePaths[c][0] != L'\0' && wcscmp(dev->candidatePaths[c], dev->queryPath) != 0) {
            paths[pathCount++] = dev->candidatePaths[c];
        }
    }

    for (int p = 0; p < pathCount; p++) {
        HANDLE hDev = CreateFileW(paths[p], GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (hDev == INVALID_HANDLE_VALUE) {
            hDev = CreateFileW(paths[p], 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        }
        if (hDev == INVALID_HANDLE_VALUE) continue;

        for (int t = 0; t < 3; t++) {
            BYTE report[91];
            CreateOpenRazerReport(report, txIds[t]);

            if (HidD_SetFeature(hDev, report, 91)) {
                Sleep(30);
                BYTE res[91] = {0};
                if (HidD_GetFeature(hDev, res, 91)) {
                    if (res[1] == 0x02) { // Success
                        BYTE val9 = res[9];
                        BYTE val10 = res[10];
                        int val = val10 > 0 ? val10 : val9;
                        if (val > 0) {
                            int pct = (val > 100) ? (int)((val / 255.0) * 100.0 + 0.5) : val;
                            CloseHandle(hDev);
                            return pct;
                        }
                    }
                }
            }
        }
        CloseHandle(hDev);
    }
    return -1;
}

static int QuerySingleHeadsetBattery(const RazerDevice* dev) {
    int pathCount = 0;
    const WCHAR* paths[MAX_CANDIDATE_PATHS + 1];
    if (dev->queryPath[0] != L'\0') {
        paths[pathCount++] = dev->queryPath;
    }
    for (int c = 0; c < dev->candidatePathCount; c++) {
        if (dev->candidatePaths[c][0] != L'\0' && wcscmp(dev->candidatePaths[c], dev->queryPath) != 0) {
            paths[pathCount++] = dev->candidatePaths[c];
        }
    }

    for (int p = 0; p < pathCount; p++) {
        HANDLE hDev = CreateFileW(paths[p], GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (hDev == INVALID_HANDLE_VALUE) continue;

        BYTE outBuf[64];
        memcpy(outBuf, HEADSET_PAYLOAD_64, 64);

        OVERLAPPED ovWrite = {0};
        ovWrite.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        DWORD written = 0;
        BOOL wRes = WriteFile(hDev, outBuf, 64, &written, &ovWrite);
        if (!wRes && GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(ovWrite.hEvent, 200) == WAIT_OBJECT_0) {
                GetOverlappedResult(hDev, &ovWrite, &written, FALSE);
                wRes = TRUE;
            } else {
                CancelIo(hDev);
                GetOverlappedResult(hDev, &ovWrite, &written, TRUE);
                wRes = FALSE;
            }
        }
        if (ovWrite.hEvent) CloseHandle(ovWrite.hEvent);

        if (wRes) {
            OVERLAPPED ovRead = {0};
            ovRead.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            BYTE inBuf[65] = {0};
            DWORD readBytes = 0;
            BOOL rRes = ReadFile(hDev, inBuf, 65, &readBytes, &ovRead);
            if (!rRes && GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(ovRead.hEvent, 300) == WAIT_OBJECT_0) {
                    GetOverlappedResult(hDev, &ovRead, &readBytes, FALSE);
                    rRes = TRUE;
                } else {
                    CancelIo(hDev);
                    GetOverlappedResult(hDev, &ovRead, &readBytes, TRUE);
                    rRes = FALSE;
                }
            }
            if (ovRead.hEvent) CloseHandle(ovRead.hEvent);

            if (rRes && readBytes > 13) {
                BYTE val = inBuf[13];
                if (val > 0 && val <= 100) {
                    CloseHandle(hDev);
                    return (int)val;
                }
            }
        }
        CloseHandle(hDev);
    }
    return -1;
}

static void DiscoverBleBatteryDevices(RazerDevice* outDevs, int* outCount, int maxDevs) {
    HDEVINFO hDevInfo = SetupDiGetClassDevsW(&GUID_BLUETOOTH_GATT_SERVICE, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hDevInfo == INVALID_HANDLE_VALUE) return;

    SP_DEVICE_INTERFACE_DATA ifData;
    ifData.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(hDevInfo, NULL, &GUID_BLUETOOTH_GATT_SERVICE, i, &ifData); i++) {
        BYTE detailBuffer[2048];
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W pDetail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)detailBuffer;
        pDetail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        SP_DEVINFO_DATA devInfoData;
        devInfoData.cbSize = sizeof(SP_DEVINFO_DATA);

        DWORD requiredSize = 0;
        if (SetupDiGetDeviceInterfaceDetailW(hDevInfo, &ifData, pDetail, sizeof(detailBuffer), &requiredSize, &devInfoData)) {
            // Check if this interface is the Battery Service (UUID 0x180F)
            if (!wcsstr(pDetail->DevicePath, L"0000180f") && !wcsstr(pDetail->DevicePath, L"0000180F")) {
                continue;
            }

            DEVPROPTYPE propType;
            GUID containerId = {0};
            SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_ContainerId, &propType, (PBYTE)&containerId, sizeof(containerId), NULL, 0);

            WCHAR contIdStr[64] = {0};
            swprintf_s(contIdStr, 64, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                containerId.Data1, containerId.Data2, containerId.Data3,
                containerId.Data4[0], containerId.Data4[1], containerId.Data4[2], containerId.Data4[3],
                containerId.Data4[4], containerId.Data4[5], containerId.Data4[6], containerId.Data4[7]);

            // Parent DevNode friendly name & connection state
            WCHAR friendlyName[128] = {0};
            WCHAR parentId[512] = {0};
            SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_Parent, &propType, (PBYTE)parentId, sizeof(parentId), NULL, 0);

            DEVPROP_BOOLEAN isPres = DEVPROP_FALSE;
            bool isBleConnected = false;
            int initialBattery = -1;

            if (parentId[0] != L'\0') {
                DEVNODE parentDevNode = 0;
                if (CM_Locate_DevNodeW(&parentDevNode, parentId, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
                    DEVPROPTYPE cType;
                    ULONG cSize = sizeof(isPres);
                    if (CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_Device_IsPresent_Fixed, &cType, (PBYTE)&isPres, &cSize, 0) == CR_SUCCESS) {
                        if (isPres != DEVPROP_FALSE) {
                            isBleConnected = true;
                        }
                    }

                    ULONG devStatus = 0, devProb = 0;
                    if (CM_Get_DevNode_Status(&devStatus, &devProb, parentDevNode, 0) == CR_SUCCESS) {
                        if (devStatus & 0x02000000) {
                            // Device disconnected bit is set!
                            isBleConnected = false;
                        } else if (devStatus & 0x00000008) { // DN_STARTED
                            isBleConnected = true;
                        }
                    }

                    if (isBleConnected) {
                        BYTE bLevel = 0;
                        ULONG bSize = sizeof(bLevel);
                        if (CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_Device_BatteryLevel_Fixed, &cType, (PBYTE)&bLevel, &bSize, 0) == CR_SUCCESS) {
                            if (bLevel <= 100) {
                                initialBattery = (int)bLevel;
                            }
                        }
                    }

                    DEVPROPTYPE nameType;
                    ULONG nameSize = sizeof(friendlyName);
                    if (CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_Device_FriendlyName, &nameType, (PBYTE)friendlyName, &nameSize, 0) != CR_SUCCESS || friendlyName[0] == L'\0') {
                        nameSize = sizeof(friendlyName);
                        CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_NAME, &nameType, (PBYTE)friendlyName, &nameSize, 0);
                    }
                    if (friendlyName[0] == L'\0') {
                        nameSize = sizeof(friendlyName);
                        CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_Device_DeviceDesc, &nameType, (PBYTE)friendlyName, &nameSize, 0);
                    }

                    // If friendlyName is generic (e.g. "Bluetooth LE Device"), try its parent
                    if (wcsstr(friendlyName, L"Bluetooth LE") || friendlyName[0] == L'\0') {
                        DEVNODE grandParentDevNode = 0;
                        if (CM_Get_Parent(&grandParentDevNode, parentDevNode, 0) == CR_SUCCESS) {
                            WCHAR grandName[128] = {0};
                            ULONG grandSize = sizeof(grandName);
                            if (CM_Get_DevNode_PropertyW(grandParentDevNode, &DEVPKEY_Device_FriendlyName, &nameType, (PBYTE)grandName, &grandSize, 0) == CR_SUCCESS && grandName[0] != L'\0') {
                                wcscpy_s(friendlyName, 128, grandName);
                            } else {
                                grandSize = sizeof(grandName);
                                if (CM_Get_DevNode_PropertyW(grandParentDevNode, &DEVPKEY_NAME, &nameType, (PBYTE)grandName, &grandSize, 0) == CR_SUCCESS && grandName[0] != L'\0') {
                                    wcscpy_s(friendlyName, 128, grandName);
                                }
                            }
                        }
                    }
                }
            }

            if (friendlyName[0] == L'\0') {
                DEVPROPTYPE nameType;
                DWORD nameSize = sizeof(friendlyName);
                if (!SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_FriendlyName, &nameType, (PBYTE)friendlyName, sizeof(friendlyName), &nameSize, 0) || friendlyName[0] == L'\0') {
                    SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_NAME, &nameType, (PBYTE)friendlyName, sizeof(friendlyName), &nameSize, 0);
                }
            }

            if (friendlyName[0] == L'\0') {
                wcscpy_s(friendlyName, 128, L"Bluetooth LE Device");
            }

            WCHAR persistentId[128] = {0};
            if (wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) {
                swprintf_s(persistentId, 128, L"BLE_%s", contIdStr);
            } else if (parentId[0] != L'\0') {
                WCHAR cleanParent[128] = {0};
                const WCHAR* pSlash = wcsrchr(parentId, L'\\');
                wcsncpy_s(cleanParent, 128, pSlash ? (pSlash + 1) : parentId, _TRUNCATE);
                for (int c = 0; cleanParent[c] != L'\0'; c++) {
                    if (cleanParent[c] == L'&' || cleanParent[c] == L'#' || cleanParent[c] == L'{' || cleanParent[c] == L'}') cleanParent[c] = L'_';
                }
                swprintf_s(persistentId, 128, L"BLE_%s", cleanParent);
            } else {
                swprintf_s(persistentId, 128, L"BLE_%lu", i);
            }

            int devIdx = -1;
            for (int d = 0; d < *outCount; d++) {
                if (wcscmp(outDevs[d].containerId, contIdStr) == 0 && wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) {
                    devIdx = d;
                    break;
                }
                if (wcscmp(outDevs[d].persistentId, persistentId) == 0) {
                    devIdx = d;
                    break;
                }
            }

            if (devIdx < 0 && *outCount < maxDevs) {
                devIdx = (*outCount)++;
                memset(&outDevs[devIdx], 0, sizeof(RazerDevice));
                wcsncpy_s(outDevs[devIdx].persistentId, 128, persistentId, _TRUNCATE);
                wcsncpy_s(outDevs[devIdx].containerId, 64, contIdStr, _TRUNCATE);
                wcsncpy_s(outDevs[devIdx].defaultName, 128, friendlyName, _TRUNCATE);
                outDevs[devIdx].protocol = PROTOCOL_BLE_GATT;
                outDevs[devIdx].isConnected = isBleConnected;
                outDevs[devIdx].currentBattery = isBleConnected ? initialBattery : -1;
                outDevs[devIdx].lastBattery = (isBleConnected && initialBattery >= 0) ? initialBattery : -1;
                outDevs[devIdx].type = ClassifyDevice(0, friendlyName, pDetail->DevicePath);
                wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
            } else if (devIdx >= 0) {
                wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                outDevs[devIdx].isConnected = isBleConnected;
                outDevs[devIdx].protocol = PROTOCOL_BLE_GATT;
                if (isBleConnected && initialBattery >= 0) {
                    outDevs[devIdx].currentBattery = initialBattery;
                    outDevs[devIdx].lastBattery = initialBattery;
                } else if (!isBleConnected) {
                    outDevs[devIdx].currentBattery = -1;
                }
                if (outDevs[devIdx].defaultName[0] == L'\0' || wcsstr(outDevs[devIdx].defaultName, L"0x")) {
                    wcsncpy_s(outDevs[devIdx].defaultName, 128, friendlyName, _TRUNCATE);
                }
                if (outDevs[devIdx].type == DEVICE_TYPE_UNKNOWN || outDevs[devIdx].type == DEVICE_TYPE_GENERIC) {
                    outDevs[devIdx].type = ClassifyDevice(0, friendlyName, pDetail->DevicePath);
                }
            }
        }
    }
    SetupDiDestroyDeviceInfoList(hDevInfo);
}

// Discovers and groups connected Razer, standard USB HID, and Bluetooth LE devices
static void DiscoverConnectedDevices(RazerDevice* outDevs, int* outCount, int maxDevs) {
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);

    HDEVINFO hDevInfo = SetupDiGetClassDevsW(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hDevInfo == INVALID_HANDLE_VALUE) {
        *outCount = 0;
        return;
    }

    SP_DEVICE_INTERFACE_DATA ifData;
    ifData.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

    int count = 0;

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(hDevInfo, NULL, &hidGuid, i, &ifData); i++) {
        BYTE detailBuffer[2048];
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W pDetail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)detailBuffer;
        pDetail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        SP_DEVINFO_DATA devInfoData;
        devInfoData.cbSize = sizeof(SP_DEVINFO_DATA);

        DWORD requiredSize = 0;
        if (SetupDiGetDeviceInterfaceDetailW(hDevInfo, &ifData, pDetail, sizeof(detailBuffer), &requiredSize, &devInfoData)) {
            HANDLE hDev = CreateFileW(pDetail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (hDev == INVALID_HANDLE_VALUE) {
                hDev = CreateFileW(pDetail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            }
            if (hDev == INVALID_HANDLE_VALUE) {
                hDev = CreateFileW(pDetail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            }
            if (hDev != INVALID_HANDLE_VALUE) {
                HIDD_ATTRIBUTES attr;
                attr.Size = sizeof(HIDD_ATTRIBUTES);
                if (HidD_GetAttributes(hDev, &attr)) {
                    if (attr.VendorID == RAZER_VID) {
                        // Container ID
                        DEVPROPTYPE propType;
                        GUID containerId = {0};
                        SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_ContainerId, &propType, (PBYTE)&containerId, sizeof(containerId), NULL, 0);

                        WCHAR contIdStr[64] = {0};
                        swprintf_s(contIdStr, 64, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                            containerId.Data1, containerId.Data2, containerId.Data3,
                            containerId.Data4[0], containerId.Data4[1], containerId.Data4[2], containerId.Data4[3],
                            containerId.Data4[4], containerId.Data4[5], containerId.Data4[6], containerId.Data4[7]);

                        // Parent device instance ID
                        WCHAR parentId[512] = {0};
                        SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_Parent, &propType, (PBYTE)parentId, sizeof(parentId), NULL, 0);

                        // Product & Serial string
                        WCHAR prodString[256] = {0};
                        WCHAR serialString[256] = {0};
                        HidD_GetProductString(hDev, prodString, sizeof(prodString));
                        HidD_GetSerialNumberString(hDev, serialString, sizeof(serialString));

                        // Check if serial is non-empty and non-zero
                        bool hasValidSerial = false;
                        if (wcslen(serialString) > 3) {
                            for (size_t s = 0; s < wcslen(serialString); s++) {
                                if (serialString[s] != L'0') { hasValidSerial = true; break; }
                            }
                        }

                        // Extract parent USB instance token (e.g. 8&1fc6dfb7&0)
                        WCHAR usbInstance[128] = {0};
                        const WCHAR* pSlash = wcsrchr(parentId, L'\\');
                        if (pSlash) {
                            wcsncpy_s(usbInstance, 128, pSlash + 1, _TRUNCATE);
                            WCHAR* pAmp = wcsrchr(usbInstance, L'&');
                            if (pAmp && (pAmp - usbInstance > 4)) {
                                *pAmp = L'\0';
                            }
                        }

                        // Generate persistent ID
                        WCHAR persistentId[128] = {0};
                        if (hasValidSerial) {
                            swprintf_s(persistentId, 128, L"SN_%s", serialString);
                        } else if (usbInstance[0] != L'\0') {
                            for (int c = 0; usbInstance[c] != L'\0'; c++) {
                                if (usbInstance[c] == L'&' || usbInstance[c] == L'#') usbInstance[c] = L'_';
                            }
                            swprintf_s(persistentId, 128, L"VID_%04X_PID_%04X_%s", attr.VendorID, attr.ProductID, usbInstance);
                        } else {
                            swprintf_s(persistentId, 128, L"VID_%04X_PID_%04X_%s", attr.VendorID, attr.ProductID, contIdStr);
                        }

                        // Find if physical device is already in outDevs
                        int devIdx = -1;
                        for (int d = 0; d < count; d++) {
                            if (wcscmp(outDevs[d].containerId, contIdStr) == 0 && wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) {
                                devIdx = d;
                                break;
                            }
                            if (wcscmp(outDevs[d].persistentId, persistentId) == 0) {
                                devIdx = d;
                                break;
                            }
                        }

                        if (devIdx < 0 && count < maxDevs) {
                            devIdx = count++;
                            memset(&outDevs[devIdx], 0, sizeof(RazerDevice));
                            wcsncpy_s(outDevs[devIdx].persistentId, 128, persistentId, _TRUNCATE);
                            wcsncpy_s(outDevs[devIdx].containerId, 64, contIdStr, _TRUNCATE);
                            outDevs[devIdx].vendorId = attr.VendorID;
                            outDevs[devIdx].productId = attr.ProductID;
                            outDevs[devIdx].protocol = PROTOCOL_RAZER;
                            outDevs[devIdx].isConnected = true;
                            outDevs[devIdx].currentBattery = -1;
                            outDevs[devIdx].lastBattery = -1;

                            if (prodString[0] != L'\0') {
                                wcsncpy_s(outDevs[devIdx].defaultName, 128, prodString, _TRUNCATE);
                            } else {
                                if (IsHeadsetPid(attr.ProductID)) {
                                    swprintf_s(outDevs[devIdx].defaultName, 128, L"Razer Headset (0x%04X)", attr.ProductID);
                                } else if (IsKeyboardPid(attr.ProductID)) {
                                    swprintf_s(outDevs[devIdx].defaultName, 128, L"Razer Keyboard (0x%04X)", attr.ProductID);
                                } else {
                                    swprintf_s(outDevs[devIdx].defaultName, 128, L"Razer Mouse (0x%04X)", attr.ProductID);
                                }
                            }

                            outDevs[devIdx].type = ClassifyDevice(attr.ProductID, prodString, pDetail->DevicePath);
                        }

                        if (devIdx >= 0) {
                            outDevs[devIdx].protocol = PROTOCOL_RAZER;
                            // Store candidate path
                            if (outDevs[devIdx].candidatePathCount < MAX_CANDIDATE_PATHS) {
                                wcsncpy_s(outDevs[devIdx].candidatePaths[outDevs[devIdx].candidatePathCount++], 512, pDetail->DevicePath, _TRUNCATE);
                            }

                            // Determine if this path is the preferred queryPath
                            if (outDevs[devIdx].type == DEVICE_TYPE_HEADSET) {
                                if (wcsstr(pDetail->DevicePath, L"col04") || wcsstr(pDetail->DevicePath, L"Col04") || outDevs[devIdx].queryPath[0] == L'\0') {
                                    wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                                }
                            } else {
                                if (wcsstr(pDetail->DevicePath, L"MI_00") || wcsstr(pDetail->DevicePath, L"mi_00") || outDevs[devIdx].queryPath[0] == L'\0') {
                                    wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                                }
                            }
                        }
                    } else if (attr.VendorID == KEYCHRON_VID) {
                        // Keychron wireless hardware
                        DEVPROPTYPE propType;
                        GUID containerId = {0};
                        SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_ContainerId, &propType, (PBYTE)&containerId, sizeof(containerId), NULL, 0);

                        WCHAR contIdStr[64] = {0};
                        swprintf_s(contIdStr, 64, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                            containerId.Data1, containerId.Data2, containerId.Data3,
                            containerId.Data4[0], containerId.Data4[1], containerId.Data4[2], containerId.Data4[3],
                            containerId.Data4[4], containerId.Data4[5], containerId.Data4[6], containerId.Data4[7]);

                        WCHAR prodString[256] = {0};
                        WCHAR serialString[256] = {0};
                        HidD_GetProductString(hDev, prodString, sizeof(prodString));
                        HidD_GetSerialNumberString(hDev, serialString, sizeof(serialString));

                        WCHAR persistentId[128] = {0};
                        if (wcslen(serialString) > 3) {
                            swprintf_s(persistentId, 128, L"SN_%s", serialString);
                        } else if (wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) {
                            swprintf_s(persistentId, 128, L"KEYCHRON_VID_%04X_PID_%04X_%s", attr.VendorID, attr.ProductID, contIdStr);
                        } else {
                            swprintf_s(persistentId, 128, L"KEYCHRON_VID_%04X_PID_%04X", attr.VendorID, attr.ProductID);
                        }

                        int devIdx = -1;
                        for (int d = 0; d < count; d++) {
                            if (wcscmp(outDevs[d].containerId, contIdStr) == 0 && wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) {
                                devIdx = d;
                                break;
                            }
                            if (wcscmp(outDevs[d].persistentId, persistentId) == 0) {
                                devIdx = d;
                                break;
                            }
                        }

                        if (devIdx < 0 && count < maxDevs) {
                            devIdx = count++;
                            memset(&outDevs[devIdx], 0, sizeof(RazerDevice));
                            wcsncpy_s(outDevs[devIdx].persistentId, 128, persistentId, _TRUNCATE);
                            wcsncpy_s(outDevs[devIdx].containerId, 64, contIdStr, _TRUNCATE);
                            outDevs[devIdx].vendorId = attr.VendorID;
                            outDevs[devIdx].productId = attr.ProductID;
                            outDevs[devIdx].protocol = PROTOCOL_KEYCHRON;
                            outDevs[devIdx].isConnected = true;
                            outDevs[devIdx].currentBattery = -1;
                            outDevs[devIdx].lastBattery = -1;

                            if (attr.ProductID == KEYCHRON_M6_DONGLE_PID) {
                                wcsncpy_s(outDevs[devIdx].defaultName, 128, L"Keychron M6", _TRUNCATE);
                            } else if (prodString[0] != L'\0') {
                                wcsncpy_s(outDevs[devIdx].defaultName, 128, prodString, _TRUNCATE);
                            } else {
                                swprintf_s(outDevs[devIdx].defaultName, 128, L"Keychron Mouse (0x%04X)", attr.ProductID);
                            }

                            outDevs[devIdx].type = ClassifyDevice(attr.ProductID, outDevs[devIdx].defaultName, pDetail->DevicePath);
                        }

                        if (devIdx >= 0) {
                            outDevs[devIdx].protocol = PROTOCOL_KEYCHRON;
                            bool isStatusInterface = false;
                            PHIDP_PREPARSED_DATA pPrep = NULL;
                            if (HidD_GetPreparsedData(hDev, &pPrep)) {
                                HIDP_CAPS caps;
                                if (HidP_GetCaps(pPrep, &caps) == HIDP_STATUS_SUCCESS) {
                                    if (caps.UsagePage == 0xFFC1) {
                                        isStatusInterface = true;
                                    }
                                }
                                HidD_FreePreparsedData(pPrep);
                            }
                            if (!isStatusInterface && (wcsstr(pDetail->DevicePath, L"mi_01") || wcsstr(pDetail->DevicePath, L"MI_01")) &&
                                (wcsstr(pDetail->DevicePath, L"col02") || wcsstr(pDetail->DevicePath, L"Col02"))) {
                                isStatusInterface = true;
                            }

                            if (outDevs[devIdx].candidatePathCount < MAX_CANDIDATE_PATHS) {
                                wcsncpy_s(outDevs[devIdx].candidatePaths[outDevs[devIdx].candidatePathCount++], 512, pDetail->DevicePath, _TRUNCATE);
                            }

                            if (isStatusInterface || outDevs[devIdx].queryPath[0] == L'\0') {
                                wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                            }
                        }
                    } else {
                        // Check if non-Razer device supports standard USB HID Battery
                        PHIDP_PREPARSED_DATA pPreparsed = NULL;
                        if (HidD_GetPreparsedData(hDev, &pPreparsed)) {
                            HIDP_CAPS caps;
                            if (HidP_GetCaps(pPreparsed, &caps) == HIDP_STATUS_SUCCESS) {
                                bool foundBattery = false;
                                bool isFeature = false;
                                USHORT uPage = 0;
                                USHORT uUsage = 0;
                                UCHAR repId = 0;
                                LONG lMin = 0, lMax = 100;

                                // Check Feature Value Caps first
                                if (caps.NumberFeatureValueCaps > 0) {
                                    USHORT numCaps = caps.NumberFeatureValueCaps;
                                    PHIDP_VALUE_CAPS valCaps = (PHIDP_VALUE_CAPS)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HIDP_VALUE_CAPS) * numCaps);
                                    if (valCaps) {
                                        if (HidP_GetValueCaps(HidP_Feature, valCaps, &numCaps, pPreparsed) == HIDP_STATUS_SUCCESS) {
                                            for (USHORT v = 0; v < numCaps; v++) {
                                                if (valCaps[v].UsagePage == 0x84 || valCaps[v].UsagePage == 0x85 ||
                                                   (valCaps[v].UsagePage == 0x0C && (valCaps[v].NotRange.Usage == 0x83 || valCaps[v].NotRange.Usage == 0x44 || valCaps[v].NotRange.Usage == 0x84))) {
                                                    foundBattery = true;
                                                    isFeature = true;
                                                    uPage = valCaps[v].UsagePage;
                                                    uUsage = valCaps[v].NotRange.Usage;
                                                    repId = valCaps[v].ReportID;
                                                    lMin = valCaps[v].LogicalMin;
                                                    lMax = valCaps[v].LogicalMax;
                                                    break;
                                                }
                                            }
                                        }
                                        HeapFree(GetProcessHeap(), 0, valCaps);
                                    }
                                }

                                // Check Input Value Caps
                                if (!foundBattery && caps.NumberInputValueCaps > 0) {
                                    USHORT numCaps = caps.NumberInputValueCaps;
                                    PHIDP_VALUE_CAPS valCaps = (PHIDP_VALUE_CAPS)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HIDP_VALUE_CAPS) * numCaps);
                                    if (valCaps) {
                                        if (HidP_GetValueCaps(HidP_Input, valCaps, &numCaps, pPreparsed) == HIDP_STATUS_SUCCESS) {
                                            for (USHORT v = 0; v < numCaps; v++) {
                                                if (valCaps[v].UsagePage == 0x84 || valCaps[v].UsagePage == 0x85 ||
                                                   (valCaps[v].UsagePage == 0x0C && (valCaps[v].NotRange.Usage == 0x83 || valCaps[v].NotRange.Usage == 0x44 || valCaps[v].NotRange.Usage == 0x84))) {
                                                    foundBattery = true;
                                                    isFeature = false;
                                                    uPage = valCaps[v].UsagePage;
                                                    uUsage = valCaps[v].NotRange.Usage;
                                                    repId = valCaps[v].ReportID;
                                                    lMin = valCaps[v].LogicalMin;
                                                    lMax = valCaps[v].LogicalMax;
                                                    break;
                                                }
                                            }
                                        }
                                        HeapFree(GetProcessHeap(), 0, valCaps);
                                    }
                                }

                                if (foundBattery) {
                                    DEVPROPTYPE propType;
                                    GUID containerId = {0};
                                    SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_ContainerId, &propType, (PBYTE)&containerId, sizeof(containerId), NULL, 0);

                                    WCHAR contIdStr[64] = {0};
                                    swprintf_s(contIdStr, 64, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                                        containerId.Data1, containerId.Data2, containerId.Data3,
                                        containerId.Data4[0], containerId.Data4[1], containerId.Data4[2], containerId.Data4[3],
                                        containerId.Data4[4], containerId.Data4[5], containerId.Data4[6], containerId.Data4[7]);

                                    WCHAR prodString[256] = {0};
                                    WCHAR serialString[256] = {0};
                                    HidD_GetProductString(hDev, prodString, sizeof(prodString));
                                    HidD_GetSerialNumberString(hDev, serialString, sizeof(serialString));

                                    if (prodString[0] == L'\0') {
                                        DEVPROPTYPE nameType;
                                        DWORD nameSize = sizeof(prodString);
                                        if (!SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_FriendlyName, &nameType, (PBYTE)prodString, sizeof(prodString), &nameSize, 0) || prodString[0] == L'\0') {
                                            SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_NAME, &nameType, (PBYTE)prodString, sizeof(prodString), &nameSize, 0);
                                        }
                                    }

                                    bool hasValidSerial = false;
                                    if (wcslen(serialString) > 3) {
                                        for (size_t s = 0; s < wcslen(serialString); s++) {
                                            if (serialString[s] != L'0') { hasValidSerial = true; break; }
                                        }
                                    }

                                    WCHAR persistentId[128] = {0};
                                    if (hasValidSerial) {
                                        swprintf_s(persistentId, 128, L"SN_%s", serialString);
                                    } else if (wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) {
                                        swprintf_s(persistentId, 128, L"HID_VID_%04X_PID_%04X_%s", attr.VendorID, attr.ProductID, contIdStr);
                                    } else {
                                        swprintf_s(persistentId, 128, L"HID_VID_%04X_PID_%04X_%lu", attr.VendorID, attr.ProductID, i);
                                    }

                                    int devIdx = -1;
                                    for (int d = 0; d < count; d++) {
                                        if (wcscmp(outDevs[d].containerId, contIdStr) == 0 && wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) {
                                            devIdx = d;
                                            break;
                                        }
                                        if (wcscmp(outDevs[d].persistentId, persistentId) == 0) {
                                            devIdx = d;
                                            break;
                                        }
                                    }

                                    if (devIdx < 0 && count < maxDevs) {
                                        devIdx = count++;
                                        memset(&outDevs[devIdx], 0, sizeof(RazerDevice));
                                        wcsncpy_s(outDevs[devIdx].persistentId, 128, persistentId, _TRUNCATE);
                                        wcsncpy_s(outDevs[devIdx].containerId, 64, contIdStr, _TRUNCATE);
                                        outDevs[devIdx].vendorId = attr.VendorID;
                                        outDevs[devIdx].productId = attr.ProductID;
                                        outDevs[devIdx].protocol = PROTOCOL_STANDARD_HID;
                                        DEVPROP_BOOLEAN isHidConn = DEVPROP_TRUE;
                                        DEVPROPTYPE hPropType;
                                        if (SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_IsPresent_Fixed, &hPropType, (PBYTE)&isHidConn, sizeof(isHidConn), NULL, 0)) {
                                            outDevs[devIdx].isConnected = (isHidConn != DEVPROP_FALSE);
                                        } else {
                                            outDevs[devIdx].isConnected = true;
                                        }
                                        outDevs[devIdx].currentBattery = -1;
                                        outDevs[devIdx].lastBattery = -1;
                                        outDevs[devIdx].usagePage = uPage;
                                        outDevs[devIdx].usage = uUsage;
                                        outDevs[devIdx].reportId = repId;
                                        outDevs[devIdx].logicalMin = lMin;
                                        outDevs[devIdx].logicalMax = lMax;
                                        outDevs[devIdx].isFeatureReport = isFeature;

                                        if (prodString[0] != L'\0') {
                                            wcsncpy_s(outDevs[devIdx].defaultName, 128, prodString, _TRUNCATE);
                                        } else {
                                            swprintf_s(outDevs[devIdx].defaultName, 128, L"HID Device (0x%04X:0x%04X)", attr.VendorID, attr.ProductID);
                                        }
                                        outDevs[devIdx].type = ClassifyDevice(attr.ProductID, outDevs[devIdx].defaultName, pDetail->DevicePath);
                                        wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                                    } else if (devIdx >= 0) {
                                        outDevs[devIdx].protocol = PROTOCOL_STANDARD_HID;
                                        outDevs[devIdx].usagePage = uPage;
                                        outDevs[devIdx].usage = uUsage;
                                        outDevs[devIdx].reportId = repId;
                                        outDevs[devIdx].logicalMin = lMin;
                                        outDevs[devIdx].logicalMax = lMax;
                                        outDevs[devIdx].isFeatureReport = isFeature;
                                        DEVPROP_BOOLEAN isHidConn = DEVPROP_TRUE;
                                        DEVPROPTYPE hPropType;
                                        if (SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_IsPresent_Fixed, &hPropType, (PBYTE)&isHidConn, sizeof(isHidConn), NULL, 0)) {
                                            outDevs[devIdx].isConnected = (isHidConn != DEVPROP_FALSE);
                                        } else {
                                            outDevs[devIdx].isConnected = true;
                                        }
                                        wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                                    }
                                }
                            }
                            HidD_FreePreparsedData(pPreparsed);
                        }
                    }
                }
                CloseHandle(hDev);
            }
        }
    }
    SetupDiDestroyDeviceInfoList(hDevInfo);

    // Discover Bluetooth LE Battery Service (0x180F) devices
    DiscoverBleBatteryDevices(outDevs, &count, maxDevs);

    *outCount = count;
}

static unsigned __stdcall RefreshThreadProc(void* lpParam) {
    (void)lpParam;
    RazerDevice detected[MAX_TRACKED_DEVICES];
    int detectedCount = 0;
    DiscoverConnectedDevices(detected, &detectedCount, MAX_TRACKED_DEVICES);

    // Query battery on each detected device
    for (int i = 0; i < detectedCount; i++) {
        if (detected[i].protocol == PROTOCOL_BLE_GATT) {
            if (detected[i].isConnected) {
                int bat = QuerySingleBleBattery(&detected[i]);
                if (bat >= 0) {
                    detected[i].currentBattery = bat;
                    detected[i].lastBattery = bat;
                    detected[i].isCached = false;
                } else if (detected[i].currentBattery >= 0) {
                    detected[i].lastBattery = detected[i].currentBattery;
                    detected[i].isCached = false;
                }
            } else {
                detected[i].currentBattery = -1;
                detected[i].isCached = false;
            }
        } else if (detected[i].protocol == PROTOCOL_STANDARD_HID) {
            int bat = QuerySingleStandardHidBattery(&detected[i]);
            if (bat >= 0) {
                detected[i].currentBattery = bat;
                detected[i].lastBattery = bat;
                detected[i].isCached = false;
            }
        } else if (detected[i].protocol == PROTOCOL_KEYCHRON) {
            int bat = QuerySingleKeychronBattery(&detected[i]);
            if (bat >= 0) {
                detected[i].currentBattery = bat;
                detected[i].lastBattery = bat;
                detected[i].isCached = false;
            }
        } else {
            // Razer protocols
            if (detected[i].type == DEVICE_TYPE_MOUSE || detected[i].type == DEVICE_TYPE_UNKNOWN) {
                int bat = QuerySingleMouseBattery(&detected[i]);
                if (bat >= 0) {
                    detected[i].currentBattery = bat;
                    detected[i].lastBattery = bat;
                    detected[i].isCached = false;
                    if (detected[i].type == DEVICE_TYPE_UNKNOWN) detected[i].type = DEVICE_TYPE_MOUSE;
                }
            }
            if (detected[i].type == DEVICE_TYPE_KEYBOARD && detected[i].currentBattery < 0) {
                int bat = QuerySingleKeyboardBattery(&detected[i]);
                if (bat >= 0) {
                    detected[i].currentBattery = bat;
                    detected[i].lastBattery = bat;
                    detected[i].isCached = false;
                }
            }
            if (detected[i].type == DEVICE_TYPE_HEADSET && detected[i].currentBattery < 0) {
                int bat = QuerySingleHeadsetBattery(&detected[i]);
                if (bat >= 0) {
                    detected[i].currentBattery = bat;
                    detected[i].lastBattery = bat;
                    detected[i].isCached = false;
                }
            }
        }
    }

    // Merge detected devices with global devices
    EnterCriticalSection(&g_deviceLock);

    // Reset isConnected for existing
    for (int g = 0; g < g_deviceCount; g++) {
        g_devices[g].isConnected = false;
    }

    for (int d = 0; d < detectedCount; d++) {
        int matchIdx = -1;

        // 1. Match by persistentId
        for (int g = 0; g < g_deviceCount; g++) {
            if (wcscmp(g_devices[g].persistentId, detected[d].persistentId) == 0) {
                matchIdx = g;
                break;
            }
        }

        // 2. Match by containerId if not matched
        if (matchIdx < 0 && wcscmp(detected[d].containerId, L"{00000000-0000-0000-0000-000000000000}") != 0) {
            for (int g = 0; g < g_deviceCount; g++) {
                if (wcscmp(g_devices[g].containerId, detected[d].containerId) == 0) {
                    matchIdx = g;
                    break;
                }
            }
        }

        // 3. Match by PID if unique
        if (matchIdx < 0 && detected[d].productId != 0) {
            int pidCountGlobal = 0, pidGlobalIdx = -1;
            for (int g = 0; g < g_deviceCount; g++) {
                if (g_devices[g].productId == detected[d].productId) {
                    pidCountGlobal++;
                    pidGlobalIdx = g;
                }
            }
            int pidCountDetected = 0;
            for (int k = 0; k < detectedCount; k++) {
                if (detected[k].productId == detected[d].productId) pidCountDetected++;
            }
            if (pidCountGlobal == 1 && pidCountDetected == 1) {
                matchIdx = pidGlobalIdx;
            }
        }

        if (matchIdx >= 0) {
            // Update matched existing entry
            wcsncpy_s(g_devices[matchIdx].containerId, 64, detected[d].containerId, _TRUNCATE);
            wcsncpy_s(g_devices[matchIdx].defaultName, 128, detected[d].defaultName, _TRUNCATE);
            wcsncpy_s(g_devices[matchIdx].queryPath, 512, detected[d].queryPath, _TRUNCATE);
            g_devices[matchIdx].candidatePathCount = detected[d].candidatePathCount;
            for (int c = 0; c < detected[d].candidatePathCount; c++) {
                wcsncpy_s(g_devices[matchIdx].candidatePaths[c], 512, detected[d].candidatePaths[c], _TRUNCATE);
            }
            g_devices[matchIdx].type = detected[d].type;
            g_devices[matchIdx].protocol = detected[d].protocol;
            g_devices[matchIdx].usagePage = detected[d].usagePage;
            g_devices[matchIdx].usage = detected[d].usage;
            g_devices[matchIdx].reportId = detected[d].reportId;
            g_devices[matchIdx].logicalMin = detected[d].logicalMin;
            g_devices[matchIdx].logicalMax = detected[d].logicalMax;
            g_devices[matchIdx].isFeatureReport = detected[d].isFeatureReport;
            g_devices[matchIdx].isConnected = detected[d].isConnected;

            if (detected[d].isConnected) {
                if (detected[d].currentBattery >= 0) {
                    g_devices[matchIdx].currentBattery = detected[d].currentBattery;
                    g_devices[matchIdx].lastBattery = detected[d].currentBattery;
                    g_devices[matchIdx].isCached = false;
                } else {
                    // Connected (e.g. transceiver present) but device is sleeping
                    if (g_devices[matchIdx].lastBattery > 0) {
                        g_devices[matchIdx].currentBattery = g_devices[matchIdx].lastBattery;
                        g_devices[matchIdx].isCached = true;
                    } else {
                        g_devices[matchIdx].currentBattery = -1;
                        g_devices[matchIdx].isCached = false;
                    }
                }
            } else {
                // Device not connected
                g_devices[matchIdx].currentBattery = -1;
                g_devices[matchIdx].isCached = false;
            }
        } else {
            // New device
            if (g_deviceCount < MAX_TRACKED_DEVICES) {
                int newIdx = g_deviceCount++;
                memcpy(&g_devices[newIdx], &detected[d], sizeof(RazerDevice));
                g_devices[newIdx].isConnected = detected[d].isConnected;
                if (!detected[d].isConnected) {
                    g_devices[newIdx].currentBattery = -1;
                    g_devices[newIdx].isCached = false;
                } else if (detected[d].currentBattery < 0 && g_devices[newIdx].lastBattery > 0) {
                    g_devices[newIdx].currentBattery = g_devices[newIdx].lastBattery;
                    g_devices[newIdx].isCached = true;
                }
            }
        }
    }

    // For any device not currently connected, ensure currentBattery is -1 and isCached is false
    for (int g = 0; g < g_deviceCount; g++) {
        if (!g_devices[g].isConnected) {
            g_devices[g].currentBattery = -1;
            g_devices[g].isCached = false;
        }
    }

    LeaveCriticalSection(&g_deviceLock);

    if (g_hWnd) {
        PostMessageW(g_hWnd, WM_APP_REFRESH_DONE, 0, 0);
    }

    InterlockedExchange(&g_isRefreshing, 0);
    return 0;
}

static void TriggerRefresh() {
    if (InterlockedCompareExchange(&g_isRefreshing, 1, 0) == 0) {
        uintptr_t hThread = _beginthreadex(NULL, 0, RefreshThreadProc, NULL, 0, NULL);
        if (hThread) CloseHandle((HANDLE)hThread);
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
    wcscpy_s(tip, 128, L"KerkenezRazer");

    int activeCount = 0;
    int representativeLevel = -1;

    for (int i = 0; i < g_deviceCount; i++) {
        if (g_devices[i].isConnected) {
            activeCount++;
            const WCHAR* displayName = (g_devices[i].customName[0] != L'\0') ? g_devices[i].customName : g_devices[i].defaultName;

            WCHAR shortName[24];
            wcsncpy_s(shortName, 24, displayName, _TRUNCATE);

            WCHAR line[64];
            if (g_devices[i].currentBattery >= 0) {
                if (g_devices[i].isIgnored) {
                    if (g_devices[i].isCached) {
                        swprintf_s(line, 64, L"\n%s: %d%% (Sleep, Ignored)", shortName, g_devices[i].currentBattery);
                    } else {
                        swprintf_s(line, 64, L"\n%s: %d%% (Ignored)", shortName, g_devices[i].currentBattery);
                    }
                } else if (g_devices[i].isCached) {
                    swprintf_s(line, 64, L"\n%s: %d%% (Sleep)", shortName, g_devices[i].currentBattery);
                } else {
                    swprintf_s(line, 64, L"\n%s: %d%%", shortName, g_devices[i].currentBattery);
                }

                if (!g_devices[i].isIgnored) {
                    if (representativeLevel < 0 || g_devices[i].currentBattery < representativeLevel) {
                        representativeLevel = g_devices[i].currentBattery;
                    }
                }
            } else {
                if (g_devices[i].isIgnored) {
                    swprintf_s(line, 64, L"\n%s: --%% (Ignored)", shortName);
                } else {
                    swprintf_s(line, 64, L"\n%s: --%%", shortName);
                }
            }

            if (wcslen(tip) + wcslen(line) < 126) {
                wcscat_s(tip, 128, line);
            }
        }
    }

    if (activeCount == 0) {
        wcscat_s(tip, 128, L"\nNo devices detected");
    }

    int iconIdx = 0;
    if (representativeLevel >= 0) {
        if (representativeLevel < 25) iconIdx = 0;
        else if (representativeLevel < 50) iconIdx = 1;
        else if (representativeLevel < 75) iconIdx = 2;
        else iconIdx = 3;
    } else {
        iconIdx = 3;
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

    for (int i = 0; i < g_deviceCount; i++) {
        if (g_devices[i].isConnected && !g_devices[i].isIgnored && g_devices[i].currentBattery >= 0) {
            if (g_devices[i].currentBattery <= 15) {
                if (!g_devices[i].lowAlertFired) {
                    const WCHAR* name = (g_devices[i].customName[0] != L'\0') ? g_devices[i].customName : g_devices[i].defaultName;
                    WCHAR title[64];
                    swprintf_s(title, 64, L"⚠️ KerkenezRazer: Low Battery");
                    WCHAR msg[128];
                    swprintf_s(msg, 128, L"%s battery is at %d%%! Please connect the charger.", name, g_devices[i].currentBattery);
                    ShowDesktopNotification(title, msg);
                    g_devices[i].lowAlertFired = true;
                }
            } else if (g_devices[i].currentBattery > 20) {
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
            HWND hParent = GetParent(hWnd);
            SendMessageW(hParent, WM_COMMAND, MAKEWPARAM(IDC_RENAME_SAVE, BN_CLICKED), (LPARAM)hWnd);
            return 0;
        } else if (wParam == VK_ESCAPE) {
            HWND hParent = GetParent(hWnd);
            SendMessageW(hParent, WM_COMMAND, MAKEWPARAM(IDC_RENAME_CANCEL, BN_CLICKED), (LPARAM)hWnd);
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
            const WCHAR* curName = (g_devices[pData->deviceIndex].customName[0] != L'\0')
                ? g_devices[pData->deviceIndex].customName
                : g_devices[pData->deviceIndex].defaultName;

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

                // Trim whitespace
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
                LeaveCriticalSection(&g_deviceLock);

                SaveDevicesFile();
                UpdateTrayDisplay();
                DestroyWindow(hWnd);
            } else if (id == IDC_RENAME_RESET) {
                EnterCriticalSection(&g_deviceLock);
                g_devices[pData->deviceIndex].customName[0] = L'\0';
                LeaveCriticalSection(&g_deviceLock);

                SaveDevicesFile();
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
        rc.lpszClassName = L"KerkenezRazerRenameClass";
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
        L"KerkenezRazerRenameClass",
        L"Rename Device - KerkenezRazer",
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
        const WCHAR* displayName = (g_devices[i].customName[0] != L'\0') ? g_devices[i].customName : g_devices[i].defaultName;

        WCHAR itemText[128];
        if (!g_devices[i].isConnected) {
            if (g_devices[i].lastBattery > 0) {
                if (g_devices[i].isIgnored) {
                    swprintf_s(itemText, 128, L"%s%s:  Disconnected (%d%%, Ignored)", iconPrefix, displayName, g_devices[i].lastBattery);
                } else {
                    swprintf_s(itemText, 128, L"%s%s:  Disconnected (%d%%)", iconPrefix, displayName, g_devices[i].lastBattery);
                }
            } else {
                if (g_devices[i].isIgnored) {
                    swprintf_s(itemText, 128, L"%s%s:  Disconnected (Ignored)", iconPrefix, displayName);
                } else {
                    swprintf_s(itemText, 128, L"%s%s:  Disconnected", iconPrefix, displayName);
                }
            }
        } else if (g_devices[i].currentBattery >= 0) {
            if (g_devices[i].isIgnored) {
                if (g_devices[i].isCached) {
                    swprintf_s(itemText, 128, L"%s%s:  %d%% (Sleep, Ignored)", iconPrefix, displayName, g_devices[i].currentBattery);
                } else {
                    swprintf_s(itemText, 128, L"%s%s:  %d%% (Ignored)", iconPrefix, displayName, g_devices[i].currentBattery);
                }
            } else if (g_devices[i].isCached) {
                swprintf_s(itemText, 128, L"%s%s:  %d%% (Sleep)", iconPrefix, displayName, g_devices[i].currentBattery);
            } else {
                swprintf_s(itemText, 128, L"%s%s:  %d%%", iconPrefix, displayName, g_devices[i].currentBattery);
            }
        } else {
            if (g_devices[i].isIgnored) {
                swprintf_s(itemText, 128, L"%s%s:  --%% (Ignored)", iconPrefix, displayName);
            } else {
                swprintf_s(itemText, 128, L"%s%s:  --%%", iconPrefix, displayName);
            }
        }

        AppendMenuW(hMenu, MF_STRING, IDM_DEVICE_BASE + i, itemText);
        activeDevices++;
    }

    if (activeDevices == 0) {
        AppendMenuW(hMenu, MF_GRAYED | MF_DISABLED, 0, L"⚠️  No devices detected");
    }

    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

    // Tools Submenu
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

        // Submenus for renaming and ignoring devices under Tools
        if (g_deviceCount > 0) {
            HMENU hRenameSubMenu = CreatePopupMenu();
            if (hRenameSubMenu) {
                for (int i = 0; i < g_deviceCount; i++) {
                    const WCHAR* iconPrefix = GetDeviceIconPrefix(g_devices[i].type);
                    const WCHAR* displayName = (g_devices[i].customName[0] != L'\0') ? g_devices[i].customName : g_devices[i].defaultName;

                    WCHAR renameText[128];
                    swprintf_s(renameText, 128, L"%s%s...", iconPrefix, displayName);
                    AppendMenuW(hRenameSubMenu, MF_STRING, IDM_RENAME_BASE + i, renameText);
                }
                AppendMenuW(hToolsMenu, MF_POPUP, (UINT_PTR)hRenameSubMenu, L"✏️  Rename Devices");
            }

            HMENU hIgnoreSubMenu = CreatePopupMenu();
            if (hIgnoreSubMenu) {
                for (int i = 0; i < g_deviceCount; i++) {
                    const WCHAR* iconPrefix = GetDeviceIconPrefix(g_devices[i].type);
                    const WCHAR* displayName = (g_devices[i].customName[0] != L'\0') ? g_devices[i].customName : g_devices[i].defaultName;

                    WCHAR ignoreText[128];
                    swprintf_s(ignoreText, 128, L"%s%s", iconPrefix, displayName);
                    UINT flags = MF_STRING;
                    if (g_devices[i].isIgnored) {
                        flags |= MF_CHECKED;
                    }
                    AppendMenuW(hIgnoreSubMenu, flags, IDM_IGNORE_BASE + i, ignoreText);
                }
                AppendMenuW(hToolsMenu, MF_POPUP, (UINT_PTR)hIgnoreSubMenu, L"🚫  Ignore Devices");
            }
        }

        AppendMenuW(hToolsMenu, MF_SEPARATOR, 0, NULL);
        UINT autoStartFlags = MF_STRING;
        if (IsAutoStartEnabled()) {
            autoStartFlags |= MF_CHECKED;
        }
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
            SaveDevicesFile();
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
            } else if (cmd == IDM_OPEN_CONFIG_FOLDER) {
                WCHAR dirPath[MAX_PATH];
                if (GetConfigDirectory(dirPath, MAX_PATH)) {
                    ShellExecuteW(NULL, L"open", dirPath, NULL, NULL, SW_SHOWNORMAL);
                }
            } else if (cmd >= IDM_DEVICE_BASE && cmd < IDM_DEVICE_BASE + MAX_TRACKED_DEVICES) {
                int devIdx = cmd - IDM_DEVICE_BASE;
                OpenRenameDialog(hWnd, devIdx);
            } else if (cmd >= IDM_RENAME_BASE && cmd < IDM_RENAME_BASE + MAX_TRACKED_DEVICES) {
                int devIdx = cmd - IDM_RENAME_BASE;
                OpenRenameDialog(hWnd, devIdx);
            } else if (cmd >= IDM_IGNORE_BASE && cmd < IDM_IGNORE_BASE + MAX_TRACKED_DEVICES) {
                int devIdx = cmd - IDM_IGNORE_BASE;
                EnterCriticalSection(&g_deviceLock);
                if (devIdx >= 0 && devIdx < g_deviceCount) {
                    g_devices[devIdx].isIgnored = !g_devices[devIdx].isIgnored;
                }
                LeaveCriticalSection(&g_deviceLock);
                SaveDevicesFile();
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

    InitializeCriticalSection(&g_deviceLock);

    LoadCachedSettings();

    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = WINDOW_CLASS;

    RegisterClassExW(&wc);

    g_hWnd = CreateWindowExW(0, WINDOW_CLASS, APP_TITLE, 0, 0, 0, 0, 0, NULL, NULL, hInstance, NULL);
    if (!g_hWnd) {
        if (hMutex) { ReleaseMutex(hMutex); CloseHandle(hMutex); }
        DeleteCriticalSection(&g_deviceLock);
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
    }

    UpdateTrayDisplay();
    TriggerRefresh();

    SetTimer(g_hWnd, TIMER_ID_REFRESH, g_refreshIntervalMs, NULL);
    TrimWorkingSetMemory();

    MSG msg;
    BOOL bRet;
    while ((bRet = GetMessageW(&msg, NULL, 0, 0)) != 0) {
        if (bRet == -1) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DeleteCriticalSection(&g_deviceLock);

    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    return (int)msg.wParam;
}

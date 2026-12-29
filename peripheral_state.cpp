#include "peripheral_core.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psapi.h>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "psapi.lib")

static WCHAR g_dataDirOverride[MAX_PATH] = {0};
static bool g_migrationChecked = false;

void SetDataDirOverride(const WCHAR* dir) {
    if (dir && dir[0] != L'\0') {
        wcsncpy_s(g_dataDirOverride, MAX_PATH, dir, _TRUNCATE);
        size_t len = wcslen(g_dataDirOverride);
        while (len > 3 && (g_dataDirOverride[len - 1] == L'\\' || g_dataDirOverride[len - 1] == L'/')) {
            g_dataDirOverride[--len] = L'\0';
        }
    } else {
        g_dataDirOverride[0] = L'\0';
    }
}

static bool FileExistsW(const WCHAR* path) {
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
}

static bool DirExistsW(const WCHAR* path) {
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY));
}

static void EnsureDirectoryRecursiveW(const WCHAR* dirPath) {
    if (!dirPath || dirPath[0] == L'\0') return;
    WCHAR tmp[MAX_PATH];
    wcsncpy_s(tmp, MAX_PATH, dirPath, _TRUNCATE);
    size_t len = wcslen(tmp);
    for (size_t i = 0; i < len; i++) {
        if ((tmp[i] == L'\\' || tmp[i] == L'/') && i > 2) {
            WCHAR ch = tmp[i];
            tmp[i] = L'\0';
            CreateDirectoryW(tmp, NULL);
            tmp[i] = ch;
        }
    }
    CreateDirectoryW(tmp, NULL);
}

static void MigrateLegacyConfigDirIfNeeded(const WCHAR* appDataRoot, const WCHAR* newDir) {
    if (g_migrationChecked) return;
    g_migrationChecked = true;

    WCHAR newCfg[MAX_PATH], newDev[MAX_PATH];
    swprintf_s(newCfg, MAX_PATH, L"%s\\config.json", newDir);
    swprintf_s(newDev, MAX_PATH, L"%s\\devices.json", newDir);
    if (FileExistsW(newCfg) || FileExistsW(newDev)) {
        return;
    }

    WCHAR oldDir[MAX_PATH];
    swprintf_s(oldDir, MAX_PATH, L"%s\\Kerkenez\\razer", appDataRoot);
    if (!DirExistsW(oldDir)) {
        return;
    }

    EnsureDirectoryRecursiveW(newDir);

    WCHAR oldCfg[MAX_PATH], oldDev[MAX_PATH];
    swprintf_s(oldCfg, MAX_PATH, L"%s\\config.json", oldDir);
    swprintf_s(oldDev, MAX_PATH, L"%s\\devices.json", oldDir);

    if (FileExistsW(oldCfg)) {
        CopyFileW(oldCfg, newCfg, TRUE);
    }
    if (FileExistsW(oldDev)) {
        CopyFileW(oldDev, newDev, TRUE);
    }
}

bool GetConfigDirectory(WCHAR* outDir, DWORD maxLen, bool createIfMissing) {
    if (g_dataDirOverride[0] != L'\0') {
        wcsncpy_s(outDir, maxLen, g_dataDirOverride, _TRUNCATE);
        if (createIfMissing) EnsureDirectoryRecursiveW(outDir);
        return true;
    }

    WCHAR envDir[MAX_PATH] = {0};
    DWORD envLen = GetEnvironmentVariableW(L"KERKENEZ_PERIPHERAL_DATA_DIR", envDir, MAX_PATH);
    if (envLen > 0 && envLen < MAX_PATH - 32) {
        wcsncpy_s(outDir, maxLen, envDir, _TRUNCATE);
        size_t len = wcslen(outDir);
        while (len > 3 && (outDir[len - 1] == L'\\' || outDir[len - 1] == L'/')) {
            outDir[--len] = L'\0';
        }
        if (createIfMissing) EnsureDirectoryRecursiveW(outDir);
        return true;
    }

    WCHAR appData[MAX_PATH] = {0};
    DWORD ret = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (ret == 0 || ret >= maxLen - 64) return false;

    swprintf_s(outDir, maxLen, L"%s\\Kerkenez\\peripheral", appData);
    MigrateLegacyConfigDirIfNeeded(appData, outDir);
    if (createIfMissing) EnsureDirectoryRecursiveW(outDir);
    return true;
}

bool GetDevicesFilePath(WCHAR* outPath, DWORD maxLen, bool createDir) {
    if (!GetConfigDirectory(outPath, maxLen, createDir)) return false;
    wcscat_s(outPath, maxLen, L"\\devices.json");
    return true;
}

bool GetConfigFilePath(WCHAR* outPath, DWORD maxLen, bool createDir) {
    if (!GetConfigDirectory(outPath, maxLen, createDir)) return false;
    wcscat_s(outPath, maxLen, L"\\config.json");
    return true;
}

bool GetStateFilePath(WCHAR* outPath, DWORD maxLen, bool createDir) {
    if (!GetConfigDirectory(outPath, maxLen, createDir)) return false;
    wcscat_s(outPath, maxLen, L"\\state.json");
    return true;
}

bool GetBatteryStatsFilePath(WCHAR* outPath, DWORD maxLen, bool createDir) {
    if (!GetConfigDirectory(outPath, maxLen, createDir)) return false;
    wcscat_s(outPath, maxLen, L"\\battery_stats.json");
    return true;
}

void TrimWorkingSetMemory() {
    HeapCompact(GetProcessHeap(), 0);
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    EmptyWorkingSet(GetCurrentProcess());
}

bool GetSuiteCliBinDir(WCHAR* outDir, DWORD maxLen) {
    WCHAR localApp[MAX_PATH] = {0};
    DWORD ret = GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH);
    if (ret == 0 || ret >= maxLen - 32) return false;
    swprintf_s(outDir, maxLen, L"%s\\Programs\\Kerkenez\\bin", localApp);
    return true;
}

bool GetSuiteCliExePath(WCHAR* outPath, DWORD maxLen) {
    WCHAR dir[MAX_PATH] = {0};
    if (!GetSuiteCliBinDir(dir, MAX_PATH)) return false;
    swprintf_s(outPath, maxLen, L"%s\\kperipheral.exe", dir);
    return true;
}

void WriteAppRegistryInfo(const WCHAR* exePath) {
    HKEY hKey = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, APP_REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return;
    }
    RegSetValueExW(hKey, L"AppVersion", 0, REG_SZ, (const BYTE*)APP_VERSION_W,
        (DWORD)((wcslen(APP_VERSION_W) + 1) * sizeof(WCHAR)));
    if (exePath && exePath[0] != L'\0') {
        RegSetValueExW(hKey, L"AppPath", 0, REG_SZ, (const BYTE*)exePath,
            (DWORD)((wcslen(exePath) + 1) * sizeof(WCHAR)));
    }
    RegCloseKey(hKey);
}

static void SetRegSzValue(HKEY hKey, const WCHAR* name, const WCHAR* value) {
    if (!value) return;
    RegSetValueExW(hKey, name, 0, REG_SZ, (const BYTE*)value,
        (DWORD)((wcslen(value) + 1) * sizeof(WCHAR)));
}

static void SetRegDwordValue(HKEY hKey, const WCHAR* name, DWORD value) {
    RegSetValueExW(hKey, name, 0, REG_DWORD, (const BYTE*)&value, sizeof(DWORD));
}

void WriteUninstallRegistryInfo(const WCHAR* exePath) {
    if (!exePath || exePath[0] == L'\0') return;

    WCHAR installDir[MAX_PATH] = {0};
    wcsncpy_s(installDir, MAX_PATH, exePath, _TRUNCATE);
    WCHAR* lastSep = NULL;
    for (WCHAR* p = installDir; *p != L'\0'; p++) {
        if (*p == L'\\' || *p == L'/') lastSep = p;
    }
    if (lastSep) {
        if (lastSep == installDir + 2 && installDir[1] == L':') {
            lastSep[1] = L'\0';
        } else {
            *lastSep = L'\0';
        }
    }

    HKEY hKey = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, UNINSTALL_REG_KEY, 0, NULL, 0,
            KEY_READ | KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return;
    }

    WCHAR displayIcon[MAX_PATH + 8] = {0};
    WCHAR uninstallCmd[MAX_PATH + 32] = {0};
    WCHAR quietUninstallCmd[MAX_PATH + 48] = {0};
    swprintf_s(displayIcon, _countof(displayIcon), L"%s,0", exePath);
    swprintf_s(uninstallCmd, _countof(uninstallCmd), L"\"%s\" --uninstall", exePath);
    swprintf_s(quietUninstallCmd, _countof(quietUninstallCmd), L"\"%s\" --uninstall --quiet", exePath);

    SetRegSzValue(hKey, L"DisplayName", APP_DISPLAY_NAME_W);
    SetRegSzValue(hKey, L"DisplayVersion", APP_VERSION_W);
    SetRegSzValue(hKey, L"Publisher", APP_PUBLISHER_W);
    SetRegSzValue(hKey, L"InstallLocation", installDir);
    SetRegSzValue(hKey, L"DisplayIcon", displayIcon);
    SetRegSzValue(hKey, L"UninstallString", uninstallCmd);
    SetRegSzValue(hKey, L"QuietUninstallString", quietUninstallCmd);
    SetRegSzValue(hKey, L"URLInfoAbout", APP_URL_INFO_ABOUT_W);
    SetRegDwordValue(hKey, L"NoModify", 1);
    SetRegDwordValue(hKey, L"NoRepair", 1);

    unsigned int maj = 0, min = 0;
    if (swscanf_s(APP_VERSION_W, L"%u.%u", &maj, &min) == 2) {
        SetRegDwordValue(hKey, L"MajorVersion", (DWORD)maj);
        SetRegDwordValue(hKey, L"MinorVersion", (DWORD)min);
    }

    WIN32_FILE_ATTRIBUTE_DATA fad = {0};
    if (GetFileAttributesExW(exePath, GetFileExInfoStandard, &fad)) {
        ULARGE_INTEGER sz;
        sz.LowPart = fad.nFileSizeLow;
        sz.HighPart = fad.nFileSizeHigh;
        ULONGLONG kb = (sz.QuadPart + 1023ULL) / 1024ULL;
        if (kb < 1ULL) kb = 1ULL;
        if (kb > 0xFFFFFFFFULL) kb = 0xFFFFFFFFULL;
        SetRegDwordValue(hKey, L"EstimatedSize", (DWORD)kb);
    }

    WCHAR existingDate[32] = {0};
    DWORD type = 0;
    DWORD byteSize = sizeof(existingDate);
    LSTATUS st = RegQueryValueExW(hKey, L"InstallDate", NULL, &type, (LPBYTE)existingDate, &byteSize);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || existingDate[0] == L'\0') {
        SYSTEMTIME lt;
        GetLocalTime(&lt);
        WCHAR dateBuf[16] = {0};
        swprintf_s(dateBuf, _countof(dateBuf), L"%04u%02u%02u", lt.wYear, lt.wMonth, lt.wDay);
        SetRegSzValue(hKey, L"InstallDate", dateBuf);
    }

    RegCloseKey(hKey);
}

void RemoveAppAndUninstallRegistryInfo() {
    RegDeleteTreeW(HKEY_CURRENT_USER, UNINSTALL_REG_KEY);
    RegDeleteTreeW(HKEY_CURRENT_USER, APP_REG_KEY);
}

static bool ReadAppRegString(const WCHAR* valueName, WCHAR* outVal, DWORD maxLen) {
    if (!outVal || maxLen == 0) return false;
    outVal[0] = L'\0';
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, APP_REG_KEY, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD byteSize = maxLen * sizeof(WCHAR);
    LSTATUS st = RegQueryValueExW(hKey, valueName, NULL, &type, (LPBYTE)outVal, &byteSize);
    RegCloseKey(hKey);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        outVal[0] = L'\0';
        return false;
    }
    outVal[maxLen - 1] = L'\0';
    return outVal[0] != L'\0';
}

bool ReadRegisteredAppPath(WCHAR* outPath, DWORD maxLen) {
    return ReadAppRegString(L"AppPath", outPath, maxLen);
}

bool ReadInstalledCliVersion(WCHAR* outVer, DWORD maxLen) {
    return ReadAppRegString(L"CliVersion", outVer, maxLen);
}

bool WriteInstalledCliVersion(const WCHAR* ver) {
    if (!ver) return false;
    HKEY hKey = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, APP_REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st = RegSetValueExW(hKey, L"CliVersion", 0, REG_SZ, (const BYTE*)ver,
        (DWORD)((wcslen(ver) + 1) * sizeof(WCHAR)));
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

bool IsAutoStartEnabled() {
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        WCHAR path[MAX_PATH];
        DWORD size = sizeof(path);
        DWORD type = 0;
        LSTATUS status = RegQueryValueExW(hKey, RUN_VALUE_NAME, NULL, &type, (LPBYTE)path, &size);
        if (status != ERROR_SUCCESS) {
            size = sizeof(path);
            status = RegQueryValueExW(hKey, LEGACY_RUN_VALUE_RAZER, NULL, &type, (LPBYTE)path, &size);
        }
        if (status != ERROR_SUCCESS) {
            size = sizeof(path);
            status = RegQueryValueExW(hKey, LEGACY_RUN_VALUE_CHARGE, NULL, &type, (LPBYTE)path, &size);
        }
        RegCloseKey(hKey);
        return (status == ERROR_SUCCESS);
    }
    return false;
}

void MigrateLegacyAutoStartIfNeeded(const WCHAR* currentExePath) {
    if (!currentExePath || currentExePath[0] == L'\0') return;
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ | KEY_WRITE, &hKey) != ERROR_SUCCESS) {
        return;
    }

    WCHAR path[MAX_PATH];
    DWORD size = sizeof(path);
    DWORD type = 0;
    bool hasNew = (RegQueryValueExW(hKey, RUN_VALUE_NAME, NULL, &type, (LPBYTE)path, &size) == ERROR_SUCCESS);

    size = sizeof(path);
    bool hasLegacyRazer = (RegQueryValueExW(hKey, LEGACY_RUN_VALUE_RAZER, NULL, &type, (LPBYTE)path, &size) == ERROR_SUCCESS);

    size = sizeof(path);
    bool hasLegacyCharge = (RegQueryValueExW(hKey, LEGACY_RUN_VALUE_CHARGE, NULL, &type, (LPBYTE)path, &size) == ERROR_SUCCESS);

    if (!hasNew && (hasLegacyRazer || hasLegacyCharge)) {
        RegSetValueExW(hKey, RUN_VALUE_NAME, 0, REG_SZ, (const BYTE*)currentExePath,
            (DWORD)((wcslen(currentExePath) + 1) * sizeof(WCHAR)));
        RegDeleteValueW(hKey, LEGACY_RUN_VALUE_RAZER);
        RegDeleteValueW(hKey, LEGACY_RUN_VALUE_CHARGE);
    } else if (hasNew && (hasLegacyRazer || hasLegacyCharge)) {
        RegDeleteValueW(hKey, LEGACY_RUN_VALUE_RAZER);
        RegDeleteValueW(hKey, LEGACY_RUN_VALUE_CHARGE);
    }

    RegCloseKey(hKey);
}

bool SetAutoStartEnabled(bool enable, const WCHAR* exePath) {
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ | KEY_WRITE, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    bool ok = true;
    if (!enable) {
        RegDeleteValueW(hKey, RUN_VALUE_NAME);
        RegDeleteValueW(hKey, LEGACY_RUN_VALUE_RAZER);
        RegDeleteValueW(hKey, LEGACY_RUN_VALUE_CHARGE);
    } else {
        if (!exePath || exePath[0] == L'\0') {
            ok = false;
        } else {
            LSTATUS st = RegSetValueExW(hKey, RUN_VALUE_NAME, 0, REG_SZ, (const BYTE*)exePath,
                (DWORD)((wcslen(exePath) + 1) * sizeof(WCHAR)));
            ok = (st == ERROR_SUCCESS);
            RegDeleteValueW(hKey, LEGACY_RUN_VALUE_RAZER);
            RegDeleteValueW(hKey, LEGACY_RUN_VALUE_CHARGE);
        }
    }

    RegCloseKey(hKey);
    return ok;
}

const WCHAR* GetDeviceIconPrefix(DeviceType type) {
    switch (type) {
        case DEVICE_TYPE_CONTROLLER: return L"🎮  ";
        case DEVICE_TYPE_KEYBOARD:   return L"⌨️  ";
        case DEVICE_TYPE_HEADSET:    return L"🎧  ";
        case DEVICE_TYPE_MOUSE:      return L"🖱️  ";
        case DEVICE_TYPE_GENERIC:    return L"🔋  ";
        default:                     return L"🔌  ";
    }
}

const char* GetDeviceTypeString(DeviceType type) {
    switch (type) {
        case DEVICE_TYPE_CONTROLLER: return "controller";
        case DEVICE_TYPE_KEYBOARD:   return "keyboard";
        case DEVICE_TYPE_HEADSET:    return "headset";
        case DEVICE_TYPE_MOUSE:      return "mouse";
        case DEVICE_TYPE_GENERIC:    return "generic";
        default:                     return "unknown";
    }
}

DeviceType ParseDeviceTypeString(const char* str) {
    if (!str) return DEVICE_TYPE_UNKNOWN;
    if (_stricmp(str, "headset") == 0) return DEVICE_TYPE_HEADSET;
    if (_stricmp(str, "mouse") == 0) return DEVICE_TYPE_MOUSE;
    if (_stricmp(str, "keyboard") == 0) return DEVICE_TYPE_KEYBOARD;
    if (_stricmp(str, "controller") == 0) return DEVICE_TYPE_CONTROLLER;
    if (_stricmp(str, "generic") == 0) return DEVICE_TYPE_GENERIC;
    return DEVICE_TYPE_UNKNOWN;
}

const char* GetProtocolString(ProtocolType proto) {
    switch (proto) {
        case PROTOCOL_BLE_GATT:     return "ble";
        case PROTOCOL_STANDARD_HID: return "standard_hid";
        case PROTOCOL_KEYCHRON:     return "keychron";
        default:                    return "razer";
    }
}

ProtocolType ParseProtocolString(const char* str) {
    if (!str) return PROTOCOL_RAZER;
    if (_stricmp(str, "ble") == 0) return PROTOCOL_BLE_GATT;
    if (_stricmp(str, "standard_hid") == 0) return PROTOCOL_STANDARD_HID;
    if (_stricmp(str, "keychron") == 0) return PROTOCOL_KEYCHRON;
    return PROTOCOL_RAZER;
}

const char* GetChargingString(ChargingState state) {
    switch (state) {
        case CHARGING_CHARGING:    return "charging";
        case CHARGING_DISCHARGING: return "discharging";
        default:                   return "unknown";
    }
}

ChargingState ParseChargingString(const char* str) {
    if (!str) return CHARGING_UNKNOWN;
    if (_stricmp(str, "charging") == 0) return CHARGING_CHARGING;
    if (_stricmp(str, "discharging") == 0) return CHARGING_DISCHARGING;
    return CHARGING_UNKNOWN;
}

const char* GetDeviceStateString(const PeripheralDevice* dev) {
    if (!dev->isConnected) return "disconnected";
    if (dev->isCached || dev->currentBattery < 0) return "sleep";
    return "awake";
}

const WCHAR* GetDeviceDisplayName(const PeripheralDevice* dev) {
    if (dev->customName[0] != L'\0') return dev->customName;
    if (dev->defaultName[0] != L'\0') return dev->defaultName;
    return L"Peripheral";
}

const char* GetIntervalLabel(DWORD intervalMs) {
    switch (intervalMs) {
        case 60000:  return "1m";
        case 120000: return "2m";
        case 300000: return "5m";
        case 600000: return "10m";
        default:     return "1m";
    }
}

bool IsValidRefreshIntervalMs(DWORD intervalMs) {
    return (intervalMs == 60000 || intervalMs == 120000 || intervalMs == 300000 || intervalMs == 600000);
}

const char* GetThemeModeString(ThemeMode mode) {
    switch (mode) {
        case THEME_DARK:  return "dark";
        case THEME_LIGHT: return "light";
        default:          return "system";
    }
}

ThemeMode ParseThemeModeString(const char* str) {
    if (!str) return THEME_SYSTEM;
    if (_stricmp(str, "dark") == 0) return THEME_DARK;
    if (_stricmp(str, "light") == 0) return THEME_LIGHT;
    return THEME_SYSTEM;
}

std::string WideToUtf8(const WCHAR* src) {
    if (!src || src[0] == L'\0') return std::string();
    int needed = WideCharToMultiByte(CP_UTF8, 0, src, -1, NULL, 0, NULL, NULL);
    if (needed <= 1) return std::string();
    std::string out(needed - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, src, -1, &out[0], needed, NULL, NULL);
    return out;
}

std::wstring Utf8ToWide(const char* src) {
    if (!src || src[0] == '\0') return std::wstring();
    int needed = MultiByteToWideChar(CP_UTF8, 0, src, -1, NULL, 0);
    if (needed <= 1) return std::wstring();
    std::wstring out(needed - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, src, -1, &out[0], needed);
    return out;
}

void EscapeJsonStringA(const char* src, char* dst, size_t dstMax) {
    if (!dst || dstMax == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t d = 0;
    for (size_t s = 0; src[s] != '\0' && d + 6 < dstMax; s++) {
        unsigned char ch = (unsigned char)src[s];
        if (ch == '\"') { dst[d++] = '\\'; dst[d++] = '\"'; }
        else if (ch == '\\') { dst[d++] = '\\'; dst[d++] = '\\'; }
        else if (ch == '\n') { dst[d++] = '\\'; dst[d++] = 'n'; }
        else if (ch == '\r') { dst[d++] = '\\'; dst[d++] = 'r'; }
        else if (ch == '\t') { dst[d++] = '\\'; dst[d++] = 't'; }
        else if (ch < 0x20) {
            int written = sprintf_s(dst + d, dstMax - d, "\\u%04x", ch);
            if (written > 0) d += (size_t)written;
        } else {
            dst[d++] = (char)ch;
        }
    }
    dst[d] = '\0';
}

void EscapeJsonStringW(const WCHAR* src, char* dst, size_t dstMax) {
    std::string utf8 = WideToUtf8(src);
    EscapeJsonStringA(utf8.c_str(), dst, dstMax);
}

void FormatUtcIso8601Now(char* outBuf, size_t maxLen) {
    SYSTEMTIME st;
    GetSystemTime(&st);
    sprintf_s(outBuf, maxLen, "%04u-%02u-%02uT%02u:%02u:%02uZ",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}

ULONGLONG GetUtcUnixSecondsNow() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    const ULONGLONG EPOCH_DIFF_100NS = 116444736000000000ULL;
    if (uli.QuadPart < EPOCH_DIFF_100NS) return 0;
    return (uli.QuadPart - EPOCH_DIFF_100NS) / 10000000ULL;
}

void InitBatteryStatsTracker(BatteryStatsTracker* st) {
    if (!st) return;
    memset(st, 0, sizeof(BatteryStatsTracker));
    st->anchorBattery = -1;
    st->prevBattery = -1;
}

bool IsBatteryEstimateReady(const BatteryStatsTracker* st) {
    if (!st || st->ewmaWallSecPerPct <= 0.0f) return false;
    if (st->trackedSpanSec >= 7u * 86400u && st->observedPct >= 5u) return true;
    if (st->trackedSpanSec >= 86400u && st->observedPct >= 15u) return true;
    return false;
}

int ComputeEstimatedRemainingMinutes(const PeripheralDevice* dev) {
    if (!dev || !dev->isConnected || dev->isIgnored || dev->chargingState == CHARGING_CHARGING) {
        return -1;
    }
    int bat = (dev->currentBattery >= 0) ? dev->currentBattery : dev->lastBattery;
    if (bat > 100) bat = 100;
    if (bat < 0 || !IsBatteryEstimateReady(&dev->stats)) {
        return -1;
    }
    if (!isfinite(dev->stats.ewmaWallSecPerPct) || dev->stats.ewmaWallSecPerPct <= 0.0f || dev->stats.ewmaWallSecPerPct > 43200.0f) {
        return -1;
    }
    double remSec = (double)bat * (double)dev->stats.ewmaWallSecPerPct;
    int mins = (int)(remSec / 60.0 + 0.5);
    if (bat > 0 && mins < 1) mins = 1;
    if (mins > 525600) mins = 525600;
    return mins;
}

static bool ReadFileUtf8Shared(const WCHAR* path, std::string* outContent) {
    HANDLE hFile = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    DWORD fileSize = GetFileSize(hFile, NULL);
    if (fileSize == INVALID_FILE_SIZE || fileSize == 0 || fileSize > 1048576) {
        CloseHandle(hFile);
        return false;
    }

    outContent->resize(fileSize);
    DWORD readBytes = 0;
    BOOL ok = ReadFile(hFile, &(*outContent)[0], fileSize, &readBytes, NULL);
    CloseHandle(hFile);
    if (!ok) return false;
    outContent->resize(readBytes);
    return true;
}

bool WriteFileAtomicW(const WCHAR* targetPath, const char* data, DWORD byteLen) {
    WCHAR tmpPath[MAX_PATH];
    swprintf_s(tmpPath, MAX_PATH, L"%s.tmp.%lu.%lu", targetPath, GetCurrentProcessId(), GetTickCount());

    HANDLE hFile = CreateFileW(tmpPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    BOOL ok = WriteFile(hFile, data, byteLen, &written, NULL);
    FlushFileBuffers(hFile);
    CloseHandle(hFile);

    if (!ok || written != byteLen) {
        DeleteFileW(tmpPath);
        return false;
    }

    if (!MoveFileExW(tmpPath, targetPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath);
        return false;
    }
    return true;
}

static const char* FindJsonKey(const char* objStart, const char* objEnd, const char* key) {
    char searchKey[128];
    sprintf_s(searchKey, sizeof(searchKey), "\"%s\"", key);
    const char* cur = objStart;
    while (cur < objEnd) {
        const char* p = strstr(cur, searchKey);
        if (!p || p >= objEnd) return NULL;
        const char* after = p + strlen(searchKey);
        while (after < objEnd && (*after == ' ' || *after == '\t' || *after == '\r' || *after == '\n')) after++;
        if (after < objEnd && *after == ':') return after + 1;
        cur = p + 1;
    }
    return NULL;
}

static bool ExtractJsonStringA(const char* objStart, const char* objEnd, const char* key, char* outVal, size_t maxLen) {
    if (outVal && maxLen > 0) outVal[0] = '\0';
    const char* valStart = FindJsonKey(objStart, objEnd, key);
    if (!valStart) return false;
    while (valStart < objEnd && (*valStart == ' ' || *valStart == '\t' || *valStart == '\r' || *valStart == '\n')) valStart++;
    if (valStart >= objEnd || *valStart != '\"') return false;

    const char* p = valStart + 1;
    size_t t = 0;
    while (*p && p < objEnd && t + 1 < maxLen) {
        if (*p == '\\' && p + 1 < objEnd) {
            p++;
            if (*p == '\"') outVal[t++] = '\"';
            else if (*p == '\\') outVal[t++] = '\\';
            else if (*p == 'n') outVal[t++] = '\n';
            else if (*p == 'r') outVal[t++] = '\r';
            else if (*p == 't') outVal[t++] = '\t';
            else outVal[t++] = *p;
            p++;
        } else if (*p == '\"') {
            break;
        } else {
            outVal[t++] = *p++;
        }
    }
    outVal[t] = '\0';
    return true;
}

static bool ExtractJsonStringW(const char* objStart, const char* objEnd, const char* key, WCHAR* outVal, size_t maxLen) {
    char utf8[512] = {0};
    if (!ExtractJsonStringA(objStart, objEnd, key, utf8, sizeof(utf8))) {
        if (outVal && maxLen > 0) outVal[0] = L'\0';
        return false;
    }
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, outVal, (int)maxLen);
    return true;
}

static bool ExtractJsonInt(const char* objStart, const char* objEnd, const char* key, int* outVal) {
    const char* valStart = FindJsonKey(objStart, objEnd, key);
    if (!valStart) return false;
    while (valStart < objEnd && (*valStart == ' ' || *valStart == '\t' || *valStart == '\r' || *valStart == '\n' || *valStart == '\"')) valStart++;
    if (valStart >= objEnd) return false;
    if (_strnicmp(valStart, "null", 4) == 0) return false;
    *outVal = (int)strtol(valStart, NULL, 0);
    return true;
}

static bool ExtractJsonDouble(const char* objStart, const char* objEnd, const char* key, double* outVal) {
    const char* valStart = FindJsonKey(objStart, objEnd, key);
    if (!valStart) return false;
    while (valStart < objEnd && (*valStart == ' ' || *valStart == '\t' || *valStart == '\r' || *valStart == '\n' || *valStart == '\"')) valStart++;
    if (valStart >= objEnd) return false;
    if (_strnicmp(valStart, "null", 4) == 0) return false;
    *outVal = strtod(valStart, NULL);
    return true;
}

static bool ExtractJsonUInt64(const char* objStart, const char* objEnd, const char* key, ULONGLONG* outVal) {
    const char* valStart = FindJsonKey(objStart, objEnd, key);
    if (!valStart) return false;
    while (valStart < objEnd && (*valStart == ' ' || *valStart == '\t' || *valStart == '\r' || *valStart == '\n' || *valStart == '\"')) valStart++;
    if (valStart >= objEnd) return false;
    if (_strnicmp(valStart, "null", 4) == 0 || *valStart == '-') return false;
    *outVal = (ULONGLONG)_strtoui64(valStart, NULL, 10);
    return true;
}

static bool ExtractJsonBool(const char* objStart, const char* objEnd, const char* key, bool* outVal) {
    const char* valStart = FindJsonKey(objStart, objEnd, key);
    if (!valStart) return false;
    while (valStart < objEnd && (*valStart == ' ' || *valStart == '\t' || *valStart == '\r' || *valStart == '\n')) valStart++;
    if (_strnicmp(valStart, "true", 4) == 0) {
        *outVal = true;
        return true;
    }
    if (_strnicmp(valStart, "false", 5) == 0) {
        *outVal = false;
        return true;
    }
    return false;
}

static void ParseDevicesFromJson(const char* buf, size_t bufLen, PeripheralDevice* devs, int* devCount, int maxDevs, bool stateSchema) {
    const char* bufEnd = buf + bufLen;
    const char* devArr = FindJsonKey(buf, bufEnd, "devices");
    if (!devArr) return;

    const char* startBracket = strchr(devArr, '[');
    if (!startBracket || startBracket >= bufEnd) return;

    const char* endBracket = startBracket + 1;
    int bDepth = 1;
    bool inStr = false, esc = false;
    while (endBracket < bufEnd && bDepth > 0) {
        if (esc) esc = false;
        else if (*endBracket == '\\') esc = true;
        else if (*endBracket == '\"') inStr = !inStr;
        else if (!inStr) {
            if (*endBracket == '[') bDepth++;
            else if (*endBracket == ']') bDepth--;
        }
        if (bDepth > 0) endBracket++;
    }
    if (bDepth != 0) return;

    const char* cur = startBracket + 1;
    while (cur < endBracket && *devCount < maxDevs) {
        const char* objStart = strchr(cur, '{');
        if (!objStart || objStart >= endBracket) break;

        const char* p = objStart + 1;
        int depth = 1;
        inStr = false;
        esc = false;
        while (p < endBracket && depth > 0) {
            if (esc) esc = false;
            else if (*p == '\\') esc = true;
            else if (*p == '\"') inStr = !inStr;
            else if (!inStr) {
                if (*p == '{') depth++;
                else if (*p == '}') depth--;
            }
            p++;
        }
        if (depth != 0) break;
        const char* objEnd = p - 1;

        WCHAR id[128] = {0}, contId[64] = {0}, defName[128] = {0}, custName[128] = {0};
        char typeStr[32] = {0}, protoStr[32] = {0}, chargeStr[32] = {0};
        int vidVal = 0, pidVal = 0, lastBat = -1, curBat = -1;
        bool isIgnoredVal = false, isHiddenVal = false, isConnVal = false, isCachedVal = false;

        ExtractJsonStringW(objStart, objEnd, "id", id, 128);
        ExtractJsonStringW(objStart, objEnd, stateSchema ? "container_id" : "containerId", contId, 64);
        ExtractJsonStringA(objStart, objEnd, "protocol", protoStr, sizeof(protoStr));
        ExtractJsonStringW(objStart, objEnd, stateSchema ? "default_name" : "defaultName", defName, 128);
        ExtractJsonStringW(objStart, objEnd, stateSchema ? "custom_name" : "customName", custName, 128);
        ExtractJsonStringA(objStart, objEnd, "type", typeStr, sizeof(typeStr));
        ExtractJsonInt(objStart, objEnd, stateSchema ? "vendor_id" : "vendorId", &vidVal);
        ExtractJsonInt(objStart, objEnd, stateSchema ? "product_id" : "pid", &pidVal);
        bool hasLastBat = ExtractJsonInt(objStart, objEnd, stateSchema ? "last_battery" : "lastBattery", &lastBat);
        bool hasCurBat = stateSchema ? ExtractJsonInt(objStart, objEnd, "battery", &curBat) : false;
        ULONGLONG awakeSecVal = 0;
        int estRemMinVal = -1;
        bool hasAwakeSec = stateSchema ? ExtractJsonUInt64(objStart, objEnd, "awake_seconds", &awakeSecVal) : false;
        bool hasEstRem = stateSchema ? ExtractJsonInt(objStart, objEnd, "estimated_remaining_minutes", &estRemMinVal) : false;
        bool hasIgnored = ExtractJsonBool(objStart, objEnd, stateSchema ? "is_ignored" : "isIgnored", &isIgnoredVal);
        bool hasHidden = ExtractJsonBool(objStart, objEnd, stateSchema ? "is_hidden" : "isHidden", &isHiddenVal);
        bool hasConn = ExtractJsonBool(objStart, objEnd, stateSchema ? "is_connected" : "isConnected", &isConnVal);
        bool hasCached = stateSchema ? ExtractJsonBool(objStart, objEnd, "is_cached", &isCachedVal) : false;
        if (stateSchema) ExtractJsonStringA(objStart, objEnd, "charging", chargeStr, sizeof(chargeStr));

        if (id[0] != L'\0' || defName[0] != L'\0') {
            int foundIdx = -1;
            for (int k = 0; k < *devCount; k++) {
                if (wcscmp(devs[k].persistentId, id) == 0) {
                    foundIdx = k;
                    break;
                }
            }

            int idx = foundIdx;
            if (idx < 0) {
                idx = (*devCount)++;
                memset(&devs[idx], 0, sizeof(PeripheralDevice));
                devs[idx].currentBattery = -1;
                devs[idx].lastBattery = -1;
                devs[idx].chargingState = CHARGING_UNKNOWN;
                InitBatteryStatsTracker(&devs[idx].stats);
                devs[idx].awakeSeconds = 0;
                devs[idx].estimatedRemainingMinutes = -1;
            }

            wcsncpy_s(devs[idx].persistentId, 128, id, _TRUNCATE);
            if (contId[0] != L'\0') wcsncpy_s(devs[idx].containerId, 64, contId, _TRUNCATE);
            if (defName[0] != L'\0') wcsncpy_s(devs[idx].defaultName, 128, defName, _TRUNCATE);
            wcsncpy_s(devs[idx].customName, 128, custName, _TRUNCATE);
            if (hasIgnored) devs[idx].isIgnored = isIgnoredVal;
            if (hasHidden) devs[idx].isHidden = isHiddenVal;
            if (vidVal > 0) devs[idx].vendorId = (USHORT)vidVal;
            if (pidVal > 0) devs[idx].productId = (USHORT)pidVal;

            if (hasLastBat) devs[idx].lastBattery = lastBat;
            if (stateSchema) {
                devs[idx].currentBattery = hasCurBat ? curBat : -1;
                devs[idx].isConnected = hasConn ? isConnVal : false;
                devs[idx].isCached = hasCached ? isCachedVal : false;
                devs[idx].chargingState = ParseChargingString(chargeStr);
                devs[idx].awakeSeconds = hasAwakeSec ? ((awakeSecVal > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)awakeSecVal) : 0;
                if (hasEstRem && estRemMinVal >= 0) {
                    devs[idx].estimatedRemainingMinutes = (estRemMinVal > 525600) ? 525600 : estRemMinVal;
                } else {
                    devs[idx].estimatedRemainingMinutes = -1;
                }
            } else {
                devs[idx].currentBattery = lastBat;
                devs[idx].isCached = (lastBat > 0);
                devs[idx].isConnected = false;
                devs[idx].chargingState = CHARGING_UNKNOWN;
            }

            devs[idx].protocol = ParseProtocolString(protoStr);
            devs[idx].type = ParseDeviceTypeString(typeStr);
        }

        cur = objEnd + 1;
    }
}

bool LoadConfigOnly(AppConfig* cfg) {
    cfg->refreshIntervalMs = DEFAULT_REFRESH_INTERVAL_MS;
    cfg->lowAlertPct = DEFAULT_LOW_ALERT_PCT;
    cfg->themeMode = THEME_SYSTEM;

    WCHAR cfgPath[MAX_PATH];
    bool cfgExists = false;
    if (GetConfigFilePath(cfgPath, MAX_PATH, false)) {
        std::string content;
        if (ReadFileUtf8Shared(cfgPath, &content)) {
            cfgExists = true;
            const char* start = content.c_str();
            const char* end = start + content.size();
            int intervalVal = 0;
            if (ExtractJsonInt(start, end, "RefreshIntervalMs", &intervalVal) && IsValidRefreshIntervalMs((DWORD)intervalVal)) {
                cfg->refreshIntervalMs = (DWORD)intervalVal;
            }
            int lowPct = 0;
            if (ExtractJsonInt(start, end, "LowBatteryAlertPct", &lowPct) && lowPct >= MIN_LOW_ALERT_PCT && lowPct <= MAX_LOW_ALERT_PCT) {
                cfg->lowAlertPct = lowPct;
            }
            char themeStr[32] = {0};
            if (ExtractJsonStringA(start, end, "Theme", themeStr, sizeof(themeStr))) {
                cfg->themeMode = ParseThemeModeString(themeStr);
            }
        }
    }

    // Legacy registry fallback only when using default data dir and no config.json exists yet
    if (!cfgExists && g_dataDirOverride[0] == L'\0') {
        HKEY hKey;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\RazerCharge", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
            DWORD intervalVal = 0, size = sizeof(DWORD);
            if (RegQueryValueExW(hKey, L"RefreshIntervalMs", NULL, NULL, (LPBYTE)&intervalVal, &size) == ERROR_SUCCESS) {
                if (IsValidRefreshIntervalMs(intervalVal)) {
                    cfg->refreshIntervalMs = intervalVal;
                }
            }
            RegCloseKey(hKey);
        }
    }
    return cfgExists;
}

bool SaveConfigOnly(const AppConfig* cfg) {
    WCHAR cfgPath[MAX_PATH];
    if (!GetConfigFilePath(cfgPath, MAX_PATH, true)) return false;

    char cfgJson[512];
    int len = sprintf_s(cfgJson, sizeof(cfgJson),
        "{\n"
        "  \"RefreshIntervalMs\": %lu,\n"
        "  \"LowBatteryAlertPct\": %d,\n"
        "  \"Theme\": \"%s\",\n"
        "  \"StartWithWindows\": %s\n"
        "}\n",
        cfg->refreshIntervalMs,
        cfg->lowAlertPct,
        GetThemeModeString(cfg->themeMode),
        IsAutoStartEnabled() ? "true" : "false"
    );
    if (len <= 0) return false;
    return WriteFileAtomicW(cfgPath, cfgJson, (DWORD)len);
}

bool SaveDevicesOnly(const PeripheralDevice* devs, int devCount) {
    WCHAR devPath[MAX_PATH];
    if (!GetDevicesFilePath(devPath, MAX_PATH, true)) return false;

    std::string devJson;
    devJson.reserve(4096);
    devJson += "{\n  \"devices\": [\n";

    char line[2048];
    for (int i = 0; i < devCount; i++) {
        char escId[256], escCont[128], escDef[256], escCust[256];
        EscapeJsonStringW(devs[i].persistentId, escId, sizeof(escId));
        EscapeJsonStringW(devs[i].containerId, escCont, sizeof(escCont));
        EscapeJsonStringW(devs[i].defaultName, escDef, sizeof(escDef));
        EscapeJsonStringW(devs[i].customName, escCust, sizeof(escCust));

        sprintf_s(line, sizeof(line),
            "    {\n"
            "      \"id\": \"%s\",\n"
            "      \"containerId\": \"%s\",\n"
            "      \"protocol\": \"%s\",\n"
            "      \"pid\": \"0x%04X\",\n"
            "      \"type\": \"%s\",\n"
            "      \"defaultName\": \"%s\",\n"
            "      \"customName\": \"%s\",\n"
            "      \"isIgnored\": %s,\n"
            "      \"isHidden\": %s,\n"
            "      \"lastBattery\": %d,\n"
            "      \"isConnected\": %s\n"
            "    }%s\n",
            escId, escCont, GetProtocolString(devs[i].protocol), devs[i].productId,
            GetDeviceTypeString(devs[i].type), escDef, escCust,
            devs[i].isIgnored ? "true" : "false",
            devs[i].isHidden ? "true" : "false",
            devs[i].lastBattery,
            devs[i].isConnected ? "true" : "false",
            (i + 1 < devCount) ? "," : ""
        );
        devJson += line;
    }
    devJson += "  ]\n}\n";

    return WriteFileAtomicW(devPath, devJson.c_str(), (DWORD)devJson.size());
}

void LoadConfigAndDevices(AppConfig* cfg, PeripheralDevice* devs, int* devCount, int maxDevs) {
    *devCount = 0;
    LoadConfigOnly(cfg);

    // Back-compat: migrate any legacy devices[] embedded in config.json before overlaying devices.json
    WCHAR cfgPath[MAX_PATH];
    if (GetConfigFilePath(cfgPath, MAX_PATH, false)) {
        std::string content;
        if (ReadFileUtf8Shared(cfgPath, &content)) {
            ParseDevicesFromJson(content.c_str(), content.size(), devs, devCount, maxDevs, false);
        }
    }

    WCHAR devPath[MAX_PATH];
    if (GetDevicesFilePath(devPath, MAX_PATH, false)) {
        std::string content;
        if (ReadFileUtf8Shared(devPath, &content)) {
            ParseDevicesFromJson(content.c_str(), content.size(), devs, devCount, maxDevs, false);
        }
    }
}

bool SaveConfigAndDevices(const AppConfig* cfg, const PeripheralDevice* devs, int devCount) {
    bool ok1 = SaveDevicesOnly(devs, devCount);
    bool ok2 = SaveConfigOnly(cfg);
    return ok1 && ok2;
}

bool LoadBatteryStats(PeripheralDevice* devs, int devCount) {
    if (!devs || devCount <= 0) return true;

    for (int i = 0; i < devCount; i++) {
        if (!devs[i].stats.statsLoaded) {
            InitBatteryStatsTracker(&devs[i].stats);
        }
    }

    WCHAR statsPath[MAX_PATH];
    if (GetBatteryStatsFilePath(statsPath, MAX_PATH, false)) {
        std::string content;
        if (ReadFileUtf8Shared(statsPath, &content)) {
            const char* buf = content.c_str();
            const char* bufEnd = buf + content.size();
            const char* devArr = FindJsonKey(buf, bufEnd, "devices");
            if (devArr) {
                const char* startBracket = strchr(devArr, '[');
                if (startBracket && startBracket < bufEnd) {
                    const char* endBracket = startBracket + 1;
                    int bDepth = 1;
                    bool inStr = false, esc = false;
                    while (endBracket < bufEnd && bDepth > 0) {
                        if (esc) esc = false;
                        else if (*endBracket == '\\') esc = true;
                        else if (*endBracket == '\"') inStr = !inStr;
                        else if (!inStr) {
                            if (*endBracket == '[') bDepth++;
                            else if (*endBracket == ']') bDepth--;
                        }
                        if (bDepth > 0) endBracket++;
                    }
                    if (bDepth == 0) {
                        const char* cur = startBracket + 1;
                        while (cur < endBracket) {
                            const char* objStart = strchr(cur, '{');
                            if (!objStart || objStart >= endBracket) break;
                            const char* p = objStart + 1;
                            int depth = 1;
                            inStr = false;
                            esc = false;
                            while (p < endBracket && depth > 0) {
                                if (esc) esc = false;
                                else if (*p == '\\') esc = true;
                                else if (*p == '\"') inStr = !inStr;
                                else if (!inStr) {
                                    if (*p == '{') depth++;
                                    else if (*p == '}') depth--;
                                }
                                p++;
                            }
                            if (depth != 0) break;
                            const char* objEnd = p - 1;

                            WCHAR id[128] = {0};
                            if (ExtractJsonStringW(objStart, objEnd, "id", id, 128) && id[0] != L'\0') {
                                for (int i = 0; i < devCount; i++) {
                                    if (!devs[i].stats.statsLoaded && wcscmp(devs[i].persistentId, id) == 0) {
                                        double ewma = 0.0;
                                        ULONGLONG u64 = 0;
                                        int anchorBat = -1;
                                        if (ExtractJsonDouble(objStart, objEnd, "ewma_wall_sec_per_pct", &ewma) && isfinite(ewma) && ewma >= 30.0 && ewma <= 43200.0) {
                                            devs[i].stats.ewmaWallSecPerPct = (float)ewma;
                                        }
                                        if (ExtractJsonUInt64(objStart, objEnd, "observed_pct", &u64)) {
                                            devs[i].stats.observedPct = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                        }
                                        if (ExtractJsonUInt64(objStart, objEnd, "tracked_span_sec", &u64)) {
                                            devs[i].stats.trackedSpanSec = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                        }
                                        if (ExtractJsonUInt64(objStart, objEnd, "awake_sec_since_charge", &u64)) {
                                            devs[i].stats.awakeSecSinceCharge = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                        }
                                        if (ExtractJsonUInt64(objStart, objEnd, "sleep_sec_since_charge", &u64)) {
                                            devs[i].stats.sleepSecSinceCharge = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                        }
                                        if (ExtractJsonInt(objStart, objEnd, "anchor_battery", &anchorBat) && anchorBat >= 0 && anchorBat <= 100) {
                                            devs[i].stats.anchorBattery = (SHORT)anchorBat;
                                        } else {
                                            devs[i].stats.anchorBattery = -1;
                                        }
                                        if (ExtractJsonUInt64(objStart, objEnd, "segment_wall_sec", &u64)) {
                                            devs[i].stats.segmentWallSec = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                        }
                                        if (ExtractJsonUInt64(objStart, objEnd, "last_poll_unix", &u64)) {
                                            devs[i].stats.lastPollUnix = u64;
                                        }
                                        devs[i].stats.prevBattery = (SHORT)((devs[i].currentBattery >= 0) ? devs[i].currentBattery : devs[i].lastBattery);
                                        devs[i].stats.dirty = 0;
                                        break;
                                    }
                                }
                            }
                            cur = objEnd + 1;
                        }
                    }
                }
            }
        }
    }

    for (int i = 0; i < devCount; i++) {
        if (!devs[i].stats.statsLoaded) {
            devs[i].stats.prevBattery = (SHORT)((devs[i].currentBattery >= 0) ? devs[i].currentBattery : devs[i].lastBattery);
            devs[i].stats.statsLoaded = 1;
        }
        devs[i].awakeSeconds = devs[i].stats.awakeSecSinceCharge;
        devs[i].estimatedRemainingMinutes = ComputeEstimatedRemainingMinutes(&devs[i]);
    }
    return true;
}

bool SaveBatteryStats(const PeripheralDevice* devs, int devCount) {
    WCHAR statsPath[MAX_PATH];
    if (!GetBatteryStatsFilePath(statsPath, MAX_PATH, true)) return false;

    struct StatsEntry {
        WCHAR id[128];
        double ewma;
        DWORD observedPct;
        DWORD trackedSpanSec;
        DWORD awakeSec;
        DWORD sleepSec;
        int anchorBattery;
        DWORD segmentWallSec;
        ULONGLONG lastPollUnix;
        char firstSeenUtc[40];
        char lastUpdatedUtc[40];
    };

    StatsEntry entries[MAX_TRACKED_DEVICES * 2];
    int entryCount = 0;

    char nowUtc[40];
    FormatUtcIso8601Now(nowUtc, sizeof(nowUtc));

    // Read existing file transiently to preserve first_seen_utc and entries absent from devs (e.g. CLEAR_DEVICES)
    {
        std::string existing;
        if (ReadFileUtf8Shared(statsPath, &existing)) {
            const char* buf = existing.c_str();
            const char* bufEnd = buf + existing.size();
            const char* devArr = FindJsonKey(buf, bufEnd, "devices");
            if (devArr) {
                const char* startBracket = strchr(devArr, '[');
                if (startBracket && startBracket < bufEnd) {
                    const char* endBracket = startBracket + 1;
                    int bDepth = 1;
                    bool inStr = false, esc = false;
                    while (endBracket < bufEnd && bDepth > 0) {
                        if (esc) esc = false;
                        else if (*endBracket == '\\') esc = true;
                        else if (*endBracket == '\"') inStr = !inStr;
                        else if (!inStr) {
                            if (*endBracket == '[') bDepth++;
                            else if (*endBracket == ']') bDepth--;
                        }
                        if (bDepth > 0) endBracket++;
                    }
                    if (bDepth == 0) {
                        const char* cur = startBracket + 1;
                        while (cur < endBracket && entryCount < MAX_TRACKED_DEVICES * 2) {
                            const char* objStart = strchr(cur, '{');
                            if (!objStart || objStart >= endBracket) break;
                            const char* p = objStart + 1;
                            int depth = 1;
                            inStr = false;
                            esc = false;
                            while (p < endBracket && depth > 0) {
                                if (esc) esc = false;
                                else if (*p == '\\') esc = true;
                                else if (*p == '\"') inStr = !inStr;
                                else if (!inStr) {
                                    if (*p == '{') depth++;
                                    else if (*p == '}') depth--;
                                }
                                p++;
                            }
                            if (depth != 0) break;
                            const char* objEnd = p - 1;

                            StatsEntry* e = &entries[entryCount];
                            memset(e, 0, sizeof(StatsEntry));
                            e->anchorBattery = -1;
                            if (ExtractJsonStringW(objStart, objEnd, "id", e->id, 128) && e->id[0] != L'\0') {
                                ULONGLONG u64 = 0;
                                ExtractJsonDouble(objStart, objEnd, "ewma_wall_sec_per_pct", &e->ewma);
                                if (ExtractJsonUInt64(objStart, objEnd, "observed_pct", &u64)) e->observedPct = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                if (ExtractJsonUInt64(objStart, objEnd, "tracked_span_sec", &u64)) e->trackedSpanSec = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                if (ExtractJsonUInt64(objStart, objEnd, "awake_sec_since_charge", &u64)) e->awakeSec = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                if (ExtractJsonUInt64(objStart, objEnd, "sleep_sec_since_charge", &u64)) e->sleepSec = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                ExtractJsonInt(objStart, objEnd, "anchor_battery", &e->anchorBattery);
                                if (ExtractJsonUInt64(objStart, objEnd, "segment_wall_sec", &u64)) e->segmentWallSec = (u64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (DWORD)u64;
                                ExtractJsonUInt64(objStart, objEnd, "last_poll_unix", &e->lastPollUnix);
                                ExtractJsonStringA(objStart, objEnd, "first_seen_utc", e->firstSeenUtc, sizeof(e->firstSeenUtc));
                                ExtractJsonStringA(objStart, objEnd, "last_updated_utc", e->lastUpdatedUtc, sizeof(e->lastUpdatedUtc));
                                entryCount++;
                            }
                            cur = objEnd + 1;
                        }
                    }
                }
            }
        }
    }

    // Overlay current tracked devices
    for (int i = 0; i < devCount; i++) {
        if (devs[i].persistentId[0] == L'\0') continue;
        const BatteryStatsTracker* st = &devs[i].stats;
        bool hasState = (st->lastPollUnix > 0 || st->observedPct > 0 || st->trackedSpanSec > 0 ||
                         st->awakeSecSinceCharge > 0 || st->sleepSecSinceCharge > 0 || st->anchorBattery >= 0);
        if (!hasState) continue;

        int match = -1;
        for (int e = 0; e < entryCount; e++) {
            if (wcscmp(entries[e].id, devs[i].persistentId) == 0) {
                match = e;
                break;
            }
        }
        if (match < 0) {
            if (entryCount >= MAX_TRACKED_DEVICES * 2) continue;
            match = entryCount++;
            memset(&entries[match], 0, sizeof(StatsEntry));
            wcsncpy_s(entries[match].id, 128, devs[i].persistentId, _TRUNCATE);
            strcpy_s(entries[match].firstSeenUtc, sizeof(entries[match].firstSeenUtc), nowUtc);
        } else if (entries[match].firstSeenUtc[0] == '\0') {
            strcpy_s(entries[match].firstSeenUtc, sizeof(entries[match].firstSeenUtc), nowUtc);
        }

        entries[match].ewma = (isfinite((double)st->ewmaWallSecPerPct) && st->ewmaWallSecPerPct >= 0.0f && st->ewmaWallSecPerPct <= 43200.0f)
            ? (double)st->ewmaWallSecPerPct : 0.0;
        entries[match].observedPct = st->observedPct;
        entries[match].trackedSpanSec = st->trackedSpanSec;
        entries[match].awakeSec = st->awakeSecSinceCharge;
        entries[match].sleepSec = st->sleepSecSinceCharge;
        entries[match].anchorBattery = (int)st->anchorBattery;
        entries[match].segmentWallSec = st->segmentWallSec;
        entries[match].lastPollUnix = st->lastPollUnix;
        strcpy_s(entries[match].lastUpdatedUtc, sizeof(entries[match].lastUpdatedUtc), nowUtc);
    }

    if (entryCount == 0) return true;

    std::string json;
    json.reserve((size_t)entryCount * 320 + 64);
    json += "{\n  \"schema_version\": 1,\n  \"devices\": [\n";

    char line[1024];
    for (int e = 0; e < entryCount; e++) {
        char escId[256], escFirst[64], escLast[64];
        EscapeJsonStringW(entries[e].id, escId, sizeof(escId));
        EscapeJsonStringA(entries[e].firstSeenUtc, escFirst, sizeof(escFirst));
        EscapeJsonStringA(entries[e].lastUpdatedUtc, escLast, sizeof(escLast));

        if (!isfinite(entries[e].ewma) || entries[e].ewma < 0.0 || entries[e].ewma > 43200.0) {
            entries[e].ewma = 0.0;
        }
        sprintf_s(line, sizeof(line),
            "    {\n"
            "      \"id\": \"%s\",\n"
            "      \"ewma_wall_sec_per_pct\": %.2f,\n"
            "      \"observed_pct\": %lu,\n"
            "      \"tracked_span_sec\": %lu,\n"
            "      \"awake_sec_since_charge\": %lu,\n"
            "      \"sleep_sec_since_charge\": %lu,\n"
            "      \"anchor_battery\": %d,\n"
            "      \"segment_wall_sec\": %lu,\n"
            "      \"last_poll_unix\": %llu,\n"
            "      \"first_seen_utc\": \"%s\",\n"
            "      \"last_updated_utc\": \"%s\"\n"
            "    }%s\n",
            escId,
            entries[e].ewma,
            entries[e].observedPct,
            entries[e].trackedSpanSec,
            entries[e].awakeSec,
            entries[e].sleepSec,
            entries[e].anchorBattery,
            entries[e].segmentWallSec,
            entries[e].lastPollUnix,
            escFirst,
            escLast,
            (e + 1 < entryCount) ? "," : ""
        );
        json += line;
    }
    json += "  ]\n}\n";

    return WriteFileAtomicW(statsPath, json.c_str(), (DWORD)json.size());
}

std::string BuildStateJson(
    const AppConfig* cfg,
    const PeripheralDevice* devs,
    int devCount,
    DWORD daemonPid,
    const char* updatedAtUtc,
    bool includeOkEnvelope,
    const char* commandName,
    const char* sourceName,
    bool daemonRunning
) {
    char escUpdated[64];
    EscapeJsonStringA(updatedAtUtc ? updatedAtUtc : "", escUpdated, sizeof(escUpdated));

    std::string out;
    out.reserve(4096);
    char hdr[512];

    if (includeOkEnvelope) {
        sprintf_s(hdr, sizeof(hdr),
            "{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"%s\",\"source\":\"%s\","
            "\"schema_version\":1,\"daemon_running\":%s,\"daemon_pid\":%lu,"
            "\"updated_at\":\"%s\",\"refresh_interval_ms\":%lu,\"low_alert_pct\":%d,\"theme\":\"%s\","
            "\"device_count\":%d,\"devices\":[",
            commandName ? commandName : "status",
            sourceName ? sourceName : "ipc",
            daemonRunning ? "true" : "false",
            daemonPid,
            escUpdated,
            cfg->refreshIntervalMs,
            cfg->lowAlertPct,
            GetThemeModeString(cfg->themeMode),
            devCount
        );
    } else {
        sprintf_s(hdr, sizeof(hdr),
            "{\"schema_version\":1,\"updated_at\":\"%s\",\"daemon_pid\":%lu,"
            "\"refresh_interval_ms\":%lu,\"low_alert_pct\":%d,\"theme\":\"%s\",\"devices\":[",
            escUpdated,
            daemonPid,
            cfg->refreshIntervalMs,
            cfg->lowAlertPct,
            GetThemeModeString(cfg->themeMode)
        );
    }
    out += hdr;

    char item[2048];
    for (int i = 0; i < devCount; i++) {
        char escId[256], escCont[128], escDef[256], escCust[256], escDisp[256];
        EscapeJsonStringW(devs[i].persistentId, escId, sizeof(escId));
        EscapeJsonStringW(devs[i].containerId, escCont, sizeof(escCont));
        EscapeJsonStringW(devs[i].defaultName, escDef, sizeof(escDef));
        EscapeJsonStringW(devs[i].customName, escCust, sizeof(escCust));
        EscapeJsonStringW(GetDeviceDisplayName(&devs[i]), escDisp, sizeof(escDisp));

        char batStr[16];
        if (devs[i].currentBattery >= 0) sprintf_s(batStr, sizeof(batStr), "%d", devs[i].currentBattery);
        else strcpy_s(batStr, sizeof(batStr), "null");

        char lastBatStr[16];
        if (devs[i].lastBattery >= 0) sprintf_s(lastBatStr, sizeof(lastBatStr), "%d", devs[i].lastBattery);
        else strcpy_s(lastBatStr, sizeof(lastBatStr), "null");

        char estRemStr[16];
        if (devs[i].estimatedRemainingMinutes >= 0) sprintf_s(estRemStr, sizeof(estRemStr), "%d", devs[i].estimatedRemainingMinutes);
        else strcpy_s(estRemStr, sizeof(estRemStr), "null");

        sprintf_s(item, sizeof(item),
            "%s{\"id\":\"%s\",\"container_id\":\"%s\",\"protocol\":\"%s\","
            "\"vendor_id\":\"0x%04X\",\"product_id\":\"0x%04X\",\"type\":\"%s\","
            "\"default_name\":\"%s\",\"custom_name\":\"%s\",\"display_name\":\"%s\","
            "\"battery\":%s,\"last_battery\":%s,\"charging\":\"%s\",\"state\":\"%s\","
            "\"is_connected\":%s,\"is_cached\":%s,\"is_ignored\":%s,\"is_hidden\":%s,"
            "\"awake_seconds\":%lu,\"estimated_remaining_minutes\":%s}",
            (i > 0) ? "," : "",
            escId, escCont, GetProtocolString(devs[i].protocol),
            devs[i].vendorId, devs[i].productId,
            GetDeviceTypeString(devs[i].type),
            escDef, escCust, escDisp,
            batStr, lastBatStr,
            GetChargingString(devs[i].chargingState),
            GetDeviceStateString(&devs[i]),
            devs[i].isConnected ? "true" : "false",
            devs[i].isCached ? "true" : "false",
            devs[i].isIgnored ? "true" : "false",
            devs[i].isHidden ? "true" : "false",
            devs[i].awakeSeconds,
            estRemStr
        );
        out += item;
    }

    out += "]}";
    return out;
}

bool SaveStateSnapshot(
    const AppConfig* cfg,
    const PeripheralDevice* devs,
    int devCount,
    DWORD daemonPid,
    const char* updatedAtUtc
) {
    WCHAR statePath[MAX_PATH];
    if (!GetStateFilePath(statePath, MAX_PATH, true)) return false;

    std::string json = BuildStateJson(cfg, devs, devCount, daemonPid, updatedAtUtc, false, NULL, NULL, daemonPid != 0);
    json += "\n";
    return WriteFileAtomicW(statePath, json.c_str(), (DWORD)json.size());
}

bool ParseStateJson(
    const char* start,
    size_t len,
    AppConfig* cfg,
    PeripheralDevice* devs,
    int* devCount,
    int maxDevs,
    StateSnapshotMeta* meta
) {
    if (!start || len == 0) return false;
    const char* end = start + len;

    if (meta) {
        memset(meta, 0, sizeof(StateSnapshotMeta));
        ExtractJsonStringA(start, end, "updated_at", meta->updatedAtUtc, sizeof(meta->updatedAtUtc));
        int pid = 0;
        if (ExtractJsonInt(start, end, "daemon_pid", &pid) && pid >= 0) {
            meta->daemonPid = (DWORD)pid;
        }
        bool running = false;
        if (ExtractJsonBool(start, end, "daemon_running", &running)) {
            meta->daemonRunning = running;
        }
    }

    int intervalVal = 0;
    if (ExtractJsonInt(start, end, "refresh_interval_ms", &intervalVal) && IsValidRefreshIntervalMs((DWORD)intervalVal)) {
        cfg->refreshIntervalMs = (DWORD)intervalVal;
    }
    int lowPct = 0;
    if (ExtractJsonInt(start, end, "low_alert_pct", &lowPct) && lowPct >= MIN_LOW_ALERT_PCT && lowPct <= MAX_LOW_ALERT_PCT) {
        cfg->lowAlertPct = lowPct;
    }
    char themeStr[32] = {0};
    if (ExtractJsonStringA(start, end, "theme", themeStr, sizeof(themeStr))) {
        cfg->themeMode = ParseThemeModeString(themeStr);
    }

    *devCount = 0;
    ParseDevicesFromJson(start, len, devs, devCount, maxDevs, true);
    return true;
}

bool LoadStateSnapshot(
    AppConfig* cfg,
    PeripheralDevice* devs,
    int* devCount,
    int maxDevs,
    StateSnapshotMeta* meta
) {
    WCHAR statePath[MAX_PATH];
    if (!GetStateFilePath(statePath, MAX_PATH, false)) return false;

    std::string content;
    if (!ReadFileUtf8Shared(statePath, &content)) return false;

    return ParseStateJson(content.c_str(), content.size(), cfg, devs, devCount, maxDevs, meta);
}

#ifndef PERIPHERAL_CORE_H
#define PERIPHERAL_CORE_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <string>

#define APP_VERSION_A "0.6.2"
#define APP_VERSION_W L"0.6.2"

#define APP_TITLE L"KerkenezPeripheral"
#define WINDOW_CLASS L"KerkenezPeripheralNativeTrayClass"
#define RENAME_WINDOW_CLASS L"KerkenezPeripheralRenameClass"
#define MUTEX_NAME L"KerkenezPeripheral_Native_SingleInstance_Mutex_9876"

#define APP_REG_KEY L"Software\\Kerkenez\\Peripheral"
#define UNINSTALL_REG_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\KerkenezPeripheral"
#define APP_DISPLAY_NAME_W L"Kerkenez Peripheral"
#define APP_PUBLISHER_W L"KerkenezDev"
#define APP_URL_INFO_ABOUT_W L"https://github.com/KerkenezDev/KerkenezPeripheral"
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE_NAME L"KerkenezPeripheral"
#define LEGACY_RUN_VALUE_RAZER L"KerkenezRazer"
#define LEGACY_RUN_VALUE_CHARGE L"Razer Charge"

#define RAZER_VID 0x1532
#define KEYCHRON_VID 0x3434
#define KEYCHRON_M6_DONGLE_PID 0xD026

#define MAX_TRACKED_DEVICES 32
#define MAX_CANDIDATE_PATHS 8

#define DEFAULT_REFRESH_INTERVAL_MS 60000
#define DEFAULT_LOW_ALERT_PCT 15
#define MIN_LOW_ALERT_PCT 5
#define MAX_LOW_ALERT_PCT 50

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

enum ChargingState {
    CHARGING_UNKNOWN = -1,
    CHARGING_DISCHARGING = 0,
    CHARGING_CHARGING = 1
};

struct BatteryStatsTracker {
    float ewmaWallSecPerPct;       // 0.0f until first committed sample
    DWORD observedPct;             // cumulative valid discharge %
    DWORD trackedSpanSec;          // cumulative valid discharge/sleep wall-clock sec
    DWORD awakeSecSinceCharge;     // cumulative awake sec since last charge
    DWORD sleepSecSinceCharge;     // cumulative sleep sec since last charge
    DWORD segmentWallSec;          // active anchor segment wall-clock sec
    DWORD segmentAwakeSec;         // active anchor segment awake sec
    DWORD disconnectSec;           // consecutive disconnected sec (re-anchor > 1800s)
    ULONGLONG lastPollUnix;        // Unix epoch seconds of last processed poll
    ULONGLONG lastFlushUnix;       // Unix epoch seconds of last stats disk flush (RAM only)
    SHORT anchorBattery;           // -1 if unanchored, else 0..100
    SHORT prevBattery;             // -1 if unknown, else 0..100
    BYTE chargeJumpStreak;         // consecutive polls with +2% jump under CHARGING_UNKNOWN
    BYTE statsLoaded;              // 1 once seeded/initialized
    BYTE dirty;                    // 1 when a sample committed or reset needs disk flush
    BYTE pad;
};

struct PeripheralDevice {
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
    ChargingState chargingState;
    bool isCached;
    bool isConnected;
    bool lowAlertFired;
    bool isIgnored;
    bool isHidden;
    BatteryStatsTracker stats;
    DWORD awakeSeconds;
    int estimatedRemainingMinutes;
    WCHAR queryPath[512];
    WCHAR candidatePaths[MAX_CANDIDATE_PATHS][512];
    int candidatePathCount;
};

enum ThemeMode {
    THEME_SYSTEM = 0,
    THEME_DARK   = 1,
    THEME_LIGHT  = 2
};

struct AppConfig {
    DWORD refreshIntervalMs;
    int lowAlertPct;
    ThemeMode themeMode;
};

struct StateSnapshotMeta {
    char updatedAtUtc[40];
    DWORD daemonPid;
    bool daemonRunning;
};

// Shared string & JSON helpers (implemented in peripheral_state.cpp)
const WCHAR* GetDeviceIconPrefix(DeviceType type);
const char* GetDeviceTypeString(DeviceType type);
DeviceType ParseDeviceTypeString(const char* str);
const char* GetProtocolString(ProtocolType proto);
ProtocolType ParseProtocolString(const char* str);
const char* GetChargingString(ChargingState state);
ChargingState ParseChargingString(const char* str);
const char* GetDeviceStateString(const PeripheralDevice* dev);
const WCHAR* GetDeviceDisplayName(const PeripheralDevice* dev);
const char* GetIntervalLabel(DWORD intervalMs);
bool IsValidRefreshIntervalMs(DWORD intervalMs);
const char* GetThemeModeString(ThemeMode mode);
ThemeMode ParseThemeModeString(const char* str);

void EscapeJsonStringW(const WCHAR* src, char* dst, size_t dstMax);
void EscapeJsonStringA(const char* src, char* dst, size_t dstMax);
std::string WideToUtf8(const WCHAR* src);
std::wstring Utf8ToWide(const char* src);
void FormatUtcIso8601Now(char* outBuf, size_t maxLen);
ULONGLONG GetUtcUnixSecondsNow();
void InitBatteryStatsTracker(BatteryStatsTracker* st);
bool IsBatteryEstimateReady(const BatteryStatsTracker* st);
int ComputeEstimatedRemainingMinutes(const PeripheralDevice* dev);

// HID / BLE discovery & query (implemented in peripheral_hid.cpp)
void DiscoverAllPeripherals(PeripheralDevice* outDevs, int* outCount, int maxDevs);
void PollAllPeripherals(PeripheralDevice* tracked, int* trackedCount, int maxDevs);

// State, config, migration, and autostart persistence (implemented in peripheral_state.cpp)
void SetDataDirOverride(const WCHAR* dir);
bool GetConfigDirectory(WCHAR* outDir, DWORD maxLen, bool createIfMissing);
bool GetDevicesFilePath(WCHAR* outPath, DWORD maxLen, bool createDir);
bool GetConfigFilePath(WCHAR* outPath, DWORD maxLen, bool createDir);
bool GetStateFilePath(WCHAR* outPath, DWORD maxLen, bool createDir);
bool GetBatteryStatsFilePath(WCHAR* outPath, DWORD maxLen, bool createDir);

void TrimWorkingSetMemory();
bool GetSuiteCliBinDir(WCHAR* outDir, DWORD maxLen);
bool GetSuiteCliExePath(WCHAR* outPath, DWORD maxLen);
void WriteAppRegistryInfo(const WCHAR* exePath);
void WriteUninstallRegistryInfo(const WCHAR* exePath);
void RemoveAppAndUninstallRegistryInfo();
bool ReadRegisteredAppPath(WCHAR* outPath, DWORD maxLen);
bool ReadInstalledCliVersion(WCHAR* outVer, DWORD maxLen);
bool WriteInstalledCliVersion(const WCHAR* ver);

bool IsAutoStartEnabled();
void MigrateLegacyAutoStartIfNeeded(const WCHAR* currentExePath);
bool SetAutoStartEnabled(bool enable, const WCHAR* exePath);

bool WriteFileAtomicW(const WCHAR* targetPath, const char* data, DWORD byteLen);
bool LoadConfigOnly(AppConfig* cfg);
bool SaveConfigOnly(const AppConfig* cfg);
bool SaveDevicesOnly(const PeripheralDevice* devs, int devCount);
void LoadConfigAndDevices(AppConfig* cfg, PeripheralDevice* devs, int* devCount, int maxDevs);
bool SaveConfigAndDevices(const AppConfig* cfg, const PeripheralDevice* devs, int devCount);
bool LoadBatteryStats(PeripheralDevice* devs, int devCount);
bool SaveBatteryStats(const PeripheralDevice* devs, int devCount);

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
);

bool SaveStateSnapshot(
    const AppConfig* cfg,
    const PeripheralDevice* devs,
    int devCount,
    DWORD daemonPid,
    const char* updatedAtUtc
);

bool LoadStateSnapshot(
    AppConfig* cfg,
    PeripheralDevice* devs,
    int* devCount,
    int maxDevs,
    StateSnapshotMeta* meta
);

bool ParseStateJson(
    const char* json,
    size_t len,
    AppConfig* cfg,
    PeripheralDevice* devs,
    int* devCount,
    int maxDevs,
    StateSnapshotMeta* meta
);

#endif // PERIPHERAL_CORE_H
